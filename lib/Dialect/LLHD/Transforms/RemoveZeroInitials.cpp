//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "circt/Dialect/Comb/CombOps.h"
#include "circt/Dialect/HW/HWOps.h"
#include "circt/Dialect/LLHD/LLHDOps.h"
#include "circt/Dialect/LLHD/LLHDPasses.h"
#include "circt/Dialect/Seq/SeqOps.h"
#include "mlir/Interfaces/ControlFlowInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/Support/Debug.h"

#define DEBUG_TYPE "llhd-remove-zero-initials"

namespace circt {
namespace llhd {
#define GEN_PASS_DEF_REMOVEZEROINITIALSPASS
#include "circt/Dialect/LLHD/LLHDPasses.h.inc"
} // namespace llhd
} // namespace circt

using namespace mlir;
using namespace circt;
using namespace llhd;

namespace {
struct RemoveZeroInitialsPass
    : public llhd::impl::RemoveZeroInitialsPassBase<RemoveZeroInitialsPass> {
  void runOnOperation() override;
};

/// Decides whether values of a process are zero. Values under consideration
/// count as zero, such that the values of loops are zero if they are zero on
/// every iteration.
struct ZeroValues {
  ZeroValues(ProcessOp process, Value signal)
      : process(process), signal(signal) {}
  bool isZero(Value value);

  ProcessOp process;
  Value signal;
  DenseMap<Value, bool> known;
};
} // namespace

static bool isZeroAttr(Attribute attr) {
  if (auto intAttr = dyn_cast<IntegerAttr>(attr))
    return intAttr.getValue().isZero();
  if (auto arrayAttr = dyn_cast<ArrayAttr>(attr))
    return llvm::all_of(arrayAttr, isZeroAttr);
  return false;
}

bool ZeroValues::isZero(Value value) {
  auto [it, inserted] = known.try_emplace(value, true);
  if (!inserted)
    return it->second;
  auto result = [&]() {
    if (auto arg = dyn_cast<BlockArgument>(value)) {
      auto *block = arg.getOwner();
      if (block->getParentOp() != process || block->isEntryBlock())
        return false;
      for (auto it = block->pred_begin(); it != block->pred_end(); ++it) {
        auto branch = dyn_cast<BranchOpInterface>((*it)->getTerminator());
        if (!branch)
          return false;
        auto succ = it.getSuccessorIndex();
        auto operand =
            branch.getSuccessorOperands(succ)[arg.getArgNumber()];
        if (!operand || !isZero(operand))
          return false;
      }
      return true;
    }
    auto *op = value.getDefiningOp();
    if (auto probe = dyn_cast<ProbeOp>(op))
      return probe.getSignal() == signal;
    if (auto constant = dyn_cast<hw::ConstantOp>(op))
      return constant.getValue().isZero();
    if (auto constant = dyn_cast<hw::AggregateConstantOp>(op))
      return isZeroAttr(constant.getFields());
    if (auto create = dyn_cast<hw::ArrayCreateOp>(op))
      return llvm::all_of(create.getInputs(),
                          [&](auto input) { return isZero(input); });
    if (auto inject = dyn_cast<hw::ArrayInjectOp>(op))
      return isZero(inject.getInput()) && isZero(inject.getElement());
    if (auto bitcast = dyn_cast<hw::BitcastOp>(op))
      return isZero(bitcast.getInput());
    if (auto mux = dyn_cast<comb::MuxOp>(op))
      return isZero(mux.getTrueValue()) && isZero(mux.getFalseValue());
    return false;
  }();
  known[value] = result;
  return result;
}

/// Returns whether `signal` is only driven.
static bool isUnread(SignalOp signal) {
  return llvm::all_of(signal->getUsers(),
                      [](auto *user) { return isa<DriveLikeOp>(user); });
}

/// Returns the drives of the results of `process` if it has no wait, its
/// results are only used by drives, and every driven value is zero.
static std::optional<SmallVector<DriveLikeOp>>
matchZeroInitial(ProcessOp process) {
  SmallVector<HaltOp> halts;
  for (auto &block : process.getBody()) {
    auto *terminator = block.getTerminator();
    if (isa<WaitOp>(terminator))
      return std::nullopt;
    if (auto halt = dyn_cast<HaltOp>(terminator))
      halts.push_back(halt);
    for (auto &op : block.without_terminator())
      if (!isa<ProbeOp>(op) && !isMemoryEffectFree(&op))
        return std::nullopt;
  }
  if (halts.empty())
    return std::nullopt;

  SmallVector<DriveLikeOp> drives;
  for (auto *user : process->getUsers()) {
    auto drive = dyn_cast<DriveLikeOp>(user);
    if (!drive || drive->getBlock() != process->getBlock())
      return std::nullopt;
    if (!llvm::is_contained(drives, drive))
      drives.push_back(drive);
  }
  if (drives.empty())
    return std::nullopt;
  for (auto drive : drives) {
    auto result = dyn_cast<OpResult>(drive.getValue());
    if (!result || result.getOwner() != process)
      return std::nullopt;
    auto signal = drive.getDriven().getDefiningOp<SignalOp>();
    if (!signal)
      return std::nullopt;
    if (isUnread(signal))
      continue;
    if (signal.getInit() &&
        !ZeroValues(process, {}).isZero(signal.getInit()))
      return std::nullopt;
    ZeroValues zeros(process, signal);
    for (auto halt : halts)
      if (!zeros.isZero(halt.getYieldOperands()[result.getResultNumber()]))
        return std::nullopt;
  }
  return drives;
}

/// Sets the initial value of `signal` to zero if it has none.
static void setZeroInit(SignalOp signal) {
  if (signal.getInit())
    return;
  OpBuilder builder(signal);
  auto type = signal.getType().getNestedType();
  Value zero = hw::ConstantOp::create(
      builder, signal.getLoc(),
      builder.getIntegerType(hw::getBitWidth(type)), 0);
  if (zero.getType() != type)
    zero = hw::BitcastOp::create(builder, signal.getLoc(), type, zero);
  signal.getInitMutable().assign(zero);
}

/// Returns whether a `seq.firreg` drives `signal` or a projection of it.
static bool isDrivenByRegister(Value signal) {
  for (auto *user : signal.getUsers()) {
    if (isa<SigExtractOp, SigArraySliceOp, SigArrayGetOp, SigStructExtractOp>(
            user)) {
      if (isDrivenByRegister(user->getResult(0)))
        return true;
      continue;
    }
    auto drive = dyn_cast<DriveLikeOp>(user);
    if (drive && drive.getDriven() == signal &&
        drive.getValue().getDefiningOp<seq::FirRegOp>())
      return true;
  }
  return false;
}

void RemoveZeroInitialsPass::runOnOperation() {
  // Drives of zero without enable to a signal that registers drive as well.
  for (auto signal : getOperation().getOps<SignalOp>()) {
    SmallVector<DriveLikeOp> zeroDrives;
    ZeroValues zeros({}, signal);
    for (auto *user : signal->getUsers()) {
      auto drive = dyn_cast<DriveLikeOp>(user);
      if (!drive || drive.getDriven() != signal.getResult())
        continue;
      if (!drive.getValue().getDefiningOp<seq::FirRegOp>() &&
          !drive.getEnable() && zeros.isZero(drive.getValue()))
        zeroDrives.push_back(drive);
    }
    if (zeroDrives.empty() || !isDrivenByRegister(signal) ||
        (signal.getInit() && !zeros.isZero(signal.getInit())))
      continue;
    setZeroInit(signal);
    for (auto drive : zeroDrives)
      drive.erase();
  }

  for (auto process :
       llvm::make_early_inc_range(getOperation().getOps<ProcessOp>())) {
    auto drives = matchZeroInitial(process);
    if (!drives)
      continue;
    LLVM_DEBUG(llvm::dbgs() << "Removing " << process.getLoc() << "\n");
    for (auto drive : *drives) {
      auto signal = drive.getDriven().getDefiningOp<SignalOp>();
      if (!isUnread(signal))
        setZeroInit(signal);
      drive.erase();
    }
    process.erase();
  }
}
