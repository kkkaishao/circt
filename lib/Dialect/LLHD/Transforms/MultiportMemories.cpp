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
#include "llvm/Support/Debug.h"

#define DEBUG_TYPE "llhd-multiport-memories"

namespace circt {
namespace llhd {
#define GEN_PASS_DEF_MULTIPORTMEMORIESPASS
#include "circt/Dialect/LLHD/LLHDPasses.h.inc"
} // namespace llhd
} // namespace circt

using namespace mlir;
using namespace circt;
using namespace llhd;

namespace {
struct MultiportMemoriesPass
    : public llhd::impl::MultiportMemoriesPassBase<MultiportMemoriesPass> {
  void runOnOperation() override;
};

/// A register that writes one element of an array signal.
struct WritePort {
  DriveLikeOp drive;
  seq::FirRegOp reg;
  comb::MuxOp mux;
  hw::ArrayInjectOp inject;
};

/// An array signal written by several registers.
struct Memory {
  SignalOp signal;
  SmallVector<WritePort> writes;
  SmallVector<ProbeOp> probes;
  SmallVector<hw::ArrayGetOp> reads;
};
} // namespace

/// Returns whether `value` is a constant zero, an aggregate constant of zeros
/// or a bitcast of one.
static bool isZero(Value value) {
  if (auto bitcast = value.getDefiningOp<hw::BitcastOp>())
    return isZero(bitcast.getInput());
  if (auto constant = value.getDefiningOp<hw::ConstantOp>())
    return constant.getValue().isZero();
  if (auto constant = value.getDefiningOp<hw::AggregateConstantOp>()) {
    APInt bits;
    return succeeded(hw::aggregateAttrToAPInt(constant.getType(),
                                              constant.getFields(), bits)) &&
           bits.isZero();
  }
  return false;
}

static std::optional<WritePort> matchWritePort(DriveLikeOp drive) {
  if (drive.getEnable())
    return std::nullopt;
  auto reg = drive.getValue().getDefiningOp<seq::FirRegOp>();
  if (!reg || reg.hasReset() || reg.getPreset() ||
      reg->getBlock() != drive->getBlock())
    return std::nullopt;
  auto mux = reg.getNext().getDefiningOp<comb::MuxOp>();
  if (!mux || !mux->hasOneUse() || mux.getFalseValue() != reg.getResult())
    return std::nullopt;
  auto inject = mux.getTrueValue().getDefiningOp<hw::ArrayInjectOp>();
  if (!inject || !inject->hasOneUse())
    return std::nullopt;
  auto probe = inject.getInput().getDefiningOp<ProbeOp>();
  if (!probe || probe.getSignal() != drive.getDriven())
    return std::nullopt;
  for (auto *user : reg->getUsers())
    if (user != mux && user != drive)
      return std::nullopt;
  return WritePort{drive, reg, mux, inject};
}

static std::optional<Memory> matchMemory(SignalOp signal) {
  auto type = dyn_cast<hw::ArrayType>(signal.getType().getNestedType());
  if (!type || type.getNumElements() < 2 ||
      !isa<IntegerType>(type.getElementType()) ||
      (signal.getInit() && !isZero(signal.getInit())))
    return std::nullopt;
  Memory memory{signal, {}, {}, {}};
  for (auto *user : signal->getUsers()) {
    if (auto probe = dyn_cast<ProbeOp>(user)) {
      memory.probes.push_back(probe);
      continue;
    }
    auto drive = dyn_cast<DriveLikeOp>(user);
    if (!drive || drive.getDriven() != signal.getResult())
      return std::nullopt;
    auto write = matchWritePort(drive);
    if (!write)
      return std::nullopt;
    memory.writes.push_back(*write);
  }
  if (memory.writes.size() < 2)
    return std::nullopt;
  llvm::sort(memory.writes, [](auto &a, auto &b) {
    return a.reg->isBeforeInBlock(b.reg);
  });
  for (auto probe : memory.probes) {
    for (auto *user : probe->getUsers()) {
      if (auto read = dyn_cast<hw::ArrayGetOp>(user)) {
        memory.reads.push_back(read);
        continue;
      }
      if (llvm::none_of(memory.writes,
                        [&](auto &write) { return write.inject == user; }))
        return std::nullopt;
    }
  }
  return memory;
}

static void lowerMemory(Memory &memory) {
  auto signal = memory.signal;
  auto type = cast<hw::ArrayType>(signal.getType().getNestedType());
  OpBuilder builder(signal);
  auto memType = seq::FirMemType::get(
      builder.getContext(), type.getNumElements(),
      cast<IntegerType>(type.getElementType()).getWidth(), /*maskWidth=*/1);
  auto name = signal.getNameAttr();
  if (!name)
    name = builder.getStringAttr("");
  auto mem = seq::FirMemOp::create(
      builder, signal.getLoc(), memType, /*readLatency=*/0,
      /*writeLatency=*/1, seq::RUW::Undefined, seq::WUW::Undefined, name,
      hw::InnerSymAttr{}, seq::FirMemInitAttr{}, StringAttr{}, Attribute{});

  auto clock = memory.writes.front().reg.getClk();
  for (auto read : memory.reads) {
    builder.setInsertionPoint(read);
    auto enable =
        hw::ConstantOp::create(builder, read.getLoc(), builder.getI1Type(), 1);
    auto port = seq::FirMemReadOp::create(builder, read.getLoc(), mem,
                                          read.getIndex(), clock, enable);
    read.replaceAllUsesWith(port.getResult());
    read.erase();
  }
  for (auto &write : memory.writes) {
    builder.setInsertionPoint(write.reg);
    seq::FirMemWriteOp::create(builder, write.reg.getLoc(), mem,
                               write.inject.getIndex(), write.reg.getClk(),
                               write.mux.getCond(), write.inject.getElement(),
                               Value{});
    write.drive.erase();
    write.reg->dropAllUses();
    write.reg.erase();
    write.mux.erase();
    write.inject.erase();
  }
  for (auto probe : memory.probes)
    probe.erase();
  signal.erase();
}

void MultiportMemoriesPass::runOnOperation() {
  SmallVector<Memory> memories;
  for (auto signal : getOperation().getOps<SignalOp>())
    if (auto memory = matchMemory(signal))
      memories.push_back(std::move(*memory));
  for (auto &memory : memories) {
    LLVM_DEBUG(llvm::dbgs() << "Lowering " << memory.signal << " with "
                            << memory.writes.size() << " write ports\n");
    lowerMemory(memory);
  }
}
