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
#include "mlir/Dialect/Arith/IR/Arith.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/IR/IRMapping.h"
#include "mlir/IR/Matchers.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/Support/Debug.h"

#include <numeric>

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

struct ProcessDrive {
  DriveOp drive;
  SigArrayGetOp arrayGet;
  unsigned low;
  unsigned width;
};

struct WriteProcess {
  ProcessOp process;
  Value clkBit;
  Block *waitBlock;
  Block *bodyBlock;
  SmallVector<Block *> topo;
  DenseMap<DriveOp, ProcessDrive> drives;
};

struct ProcessMemory {
  SignalOp signal;
  unsigned granule;
  SmallVector<WriteProcess> processes;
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
  llvm::sort(memory.writes,
             [](auto &a, auto &b) { return a.reg->isBeforeInBlock(b.reg); });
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

static std::optional<APInt> evalConstInt(Value value, unsigned depth = 8) {
  APInt c;
  if (matchPattern(value, m_ConstantInt(&c)))
    return c;
  if (depth == 0)
    return std::nullopt;
  Operation *op = value.getDefiningOp();
  if (!op)
    return std::nullopt;
  if (auto ext = dyn_cast<comb::ExtractOp>(op)) {
    auto in = evalConstInt(ext.getInput(), depth - 1);
    if (!in)
      return std::nullopt;
    return in->extractBits(cast<IntegerType>(ext.getType()).getWidth(),
                           ext.getLowBit());
  }
  if (auto cat = dyn_cast<comb::ConcatOp>(op)) {
    APInt res(cast<IntegerType>(cat.getType()).getWidth(), 0);
    unsigned pos = res.getBitWidth();
    for (Value v : cat.getOperands()) {
      auto part = evalConstInt(v, depth - 1);
      if (!part)
        return std::nullopt;
      pos -= part->getBitWidth();
      res.insertBits(*part, pos);
    }
    return res;
  }
  if (auto mul = dyn_cast<comb::MulOp>(op)) {
    APInt res(cast<IntegerType>(mul.getType()).getWidth(), 1);
    for (Value v : mul.getOperands()) {
      auto part = evalConstInt(v, depth - 1);
      if (!part)
        return std::nullopt;
      res *= *part;
    }
    return res;
  }
  if (auto add = dyn_cast<comb::AddOp>(op)) {
    APInt res(cast<IntegerType>(add.getType()).getWidth(), 0);
    for (Value v : add.getOperands()) {
      auto part = evalConstInt(v, depth - 1);
      if (!part)
        return std::nullopt;
      res += *part;
    }
    return res;
  }
  if (auto mul = dyn_cast<arith::MulIOp>(op)) {
    auto a = evalConstInt(mul.getLhs(), depth - 1);
    auto b = evalConstInt(mul.getRhs(), depth - 1);
    return (a && b) ? std::optional<APInt>(*a * *b) : std::nullopt;
  }
  if (auto add = dyn_cast<arith::AddIOp>(op)) {
    auto a = evalConstInt(add.getLhs(), depth - 1);
    auto b = evalConstInt(add.getRhs(), depth - 1);
    return (a && b) ? std::optional<APInt>(*a + *b) : std::nullopt;
  }
  return std::nullopt;
}

static bool isBitNotOf(Value value, Value target) {
  auto x = value.getDefiningOp<comb::XorOp>();
  if (!x || x.getNumOperands() != 2)
    return false;
  APInt c;
  if (x.getOperand(0) == target &&
      matchPattern(x.getOperand(1), m_ConstantInt(&c)))
    return c.isOne();
  if (x.getOperand(1) == target &&
      matchPattern(x.getOperand(0), m_ConstantInt(&c)))
    return c.isOne();
  return false;
}

static bool isPosedge(Value cond, Value prev, Value clk) {
  auto a = cond.getDefiningOp<comb::AndOp>();
  if (!a || a.getNumOperands() != 2)
    return false;
  return (a.getOperand(0) == clk && isBitNotOf(a.getOperand(1), prev)) ||
         (a.getOperand(1) == clk && isBitNotOf(a.getOperand(0), prev));
}

static std::optional<WriteProcess>
matchWriteProcess(ProcessOp proc, SignalOp signal, unsigned wordWidth) {
  if (proc.getNumResults() != 0 || proc.getBody().empty())
    return std::nullopt;
  Block *entry = &proc.getBody().front();
  if (entry->getNumArguments() != 0 || entry->getOperations().size() != 1)
    return std::nullopt;
  auto entryBr = dyn_cast<cf::BranchOp>(entry->getTerminator());
  if (!entryBr || !entryBr.getDestOperands().empty())
    return std::nullopt;
  Block *waitBlock = entryBr.getDest();
  if (waitBlock == entry || waitBlock->getNumArguments() != 0 ||
      waitBlock->getOperations().size() != 1)
    return std::nullopt;
  auto wait = dyn_cast<WaitOp>(waitBlock->getTerminator());
  if (!wait || wait.getDelay() || wait.getObserved().size() != 1 ||
      wait.getDestOperands().size() != 1 ||
      wait.getObserved()[0] != wait.getDestOperands()[0])
    return std::nullopt;
  Value clk = wait.getObserved()[0];
  if (!clk.getType().isInteger(1) ||
      proc.getBody().isAncestor(clk.getParentRegion()))
    return std::nullopt;
  Block *checkBlock = wait.getDest();
  if (checkBlock == waitBlock || checkBlock == entry ||
      checkBlock->getNumArguments() != 1)
    return std::nullopt;
  for (Operation &op : checkBlock->without_terminator())
    if (!isMemoryEffectFree(&op))
      return std::nullopt;
  auto condBr = dyn_cast<cf::CondBranchOp>(checkBlock->getTerminator());
  if (!condBr || !condBr.getTrueDestOperands().empty() ||
      !condBr.getFalseDestOperands().empty() ||
      condBr.getFalseDest() != waitBlock)
    return std::nullopt;
  if (!isPosedge(condBr.getCondition(), checkBlock->getArgument(0), clk))
    return std::nullopt;
  Block *bodyBlock = condBr.getTrueDest();
  if (bodyBlock == waitBlock || bodyBlock == checkBlock || bodyBlock == entry)
    return std::nullopt;

  DenseMap<Block *, uint8_t> state;
  SmallVector<Block *> postOrder;
  std::function<bool(Block *)> dfs = [&](Block *bb) -> bool {
    if (bb == waitBlock)
      return true;
    uint8_t &st = state[bb];
    if (st == 1)
      return false;
    if (st == 2)
      return true;
    if (bb == entry || bb == checkBlock || bb->getNumArguments() != 0)
      return false;
    st = 1;
    Operation *term = bb->getTerminator();
    if (auto br = dyn_cast<cf::BranchOp>(term)) {
      if (!br.getDestOperands().empty() || !dfs(br.getDest()))
        return false;
    } else if (auto cbr = dyn_cast<cf::CondBranchOp>(term)) {
      if (!cbr.getTrueDestOperands().empty() ||
          !cbr.getFalseDestOperands().empty() || !dfs(cbr.getTrueDest()) ||
          !dfs(cbr.getFalseDest()))
        return false;
    } else {
      return false;
    }
    st = 2;
    postOrder.push_back(bb);
    return true;
  };
  if (!dfs(bodyBlock))
    return std::nullopt;
  SmallVector<Block *> topo(postOrder.rbegin(), postOrder.rend());

  DenseSet<Block *> bodySet(topo.begin(), topo.end());
  for (Block &bb : proc.getBody()) {
    if (bodySet.contains(&bb))
      continue;
    for (Operation &op : bb)
      if (isa<DriveLikeOp>(op))
        return std::nullopt;
  }

  DenseMap<DriveOp, ProcessDrive> drives;
  for (Block *bb : topo) {
    for (Operation &op : bb->without_terminator()) {
      for (Value operand : op.getOperands())
        if (operand.getParentBlock() == checkBlock)
          return std::nullopt;
      if (auto get = dyn_cast<SigArrayGetOp>(op)) {
        if (get.getInput() != signal.getResult())
          return std::nullopt;
        continue;
      }
      if (auto ext = dyn_cast<SigExtractOp>(op)) {
        auto get = ext.getInput().getDefiningOp<SigArrayGetOp>();
        auto low = evalConstInt(ext.getLowBit());
        if (!get || get.getInput() != signal.getResult() || !low)
          return std::nullopt;
        unsigned sliceW =
            cast<IntegerType>(ext.getType().getNestedType()).getWidth();
        if (low->getZExtValue() + sliceW > wordWidth)
          return std::nullopt;
        continue;
      }
      if (auto drv = dyn_cast<DriveOp>(op)) {
        Value target = drv.getSignal();
        SigArrayGetOp get;
        unsigned low = 0, width = wordWidth;
        if (auto direct = target.getDefiningOp<SigArrayGetOp>()) {
          get = direct;
        } else if (auto ext = target.getDefiningOp<SigExtractOp>()) {
          get = ext.getInput().getDefiningOp<SigArrayGetOp>();
          auto c = evalConstInt(ext.getLowBit());
          if (!c)
            return std::nullopt;
          low = c->getZExtValue();
          width = cast<IntegerType>(ext.getType().getNestedType()).getWidth();
        }
        if (!get || get.getInput() != signal.getResult())
          return std::nullopt;
        drives[drv] = {drv, get, low, width};
        continue;
      }
      if (!isMemoryEffectFree(&op))
        return std::nullopt;
    }
    for (Value operand : bb->getTerminator()->getOperands())
      if (operand.getParentBlock() == checkBlock)
        return std::nullopt;
  }
  if (drives.empty())
    return std::nullopt;
  return WriteProcess{
      proc, clk, waitBlock, bodyBlock, std::move(topo), std::move(drives)};
}

static std::optional<ProcessMemory> matchProcessMemory(SignalOp signal) {
  auto type = dyn_cast<hw::ArrayType>(signal.getType().getNestedType());
  if (!type || type.getNumElements() < 2 ||
      !isa<IntegerType>(type.getElementType()) ||
      (signal.getInit() && !isZero(signal.getInit())))
    return std::nullopt;
  unsigned wordWidth = cast<IntegerType>(type.getElementType()).getWidth();
  SmallVector<ProbeOp> probes;
  SmallVector<hw::ArrayGetOp> reads;
  llvm::SetVector<ProcessOp> procSet;
  for (Operation *user : signal->getUsers()) {
    if (auto probe = dyn_cast<ProbeOp>(user)) {
      if (probe->getBlock() != signal->getBlock() &&
          !probe->getParentOfType<ProcessOp>())
        return std::nullopt;
      probes.push_back(probe);
      continue;
    }
    if (auto get = dyn_cast<SigArrayGetOp>(user)) {
      auto proc = get->getParentOfType<ProcessOp>();
      if (!proc || proc->getBlock() != signal->getBlock())
        return std::nullopt;
      procSet.insert(proc);
      continue;
    }
    return std::nullopt;
  }
  if (procSet.empty())
    return std::nullopt;
  for (ProbeOp probe : probes) {
    for (Operation *user : probe->getUsers()) {
      auto read = dyn_cast<hw::ArrayGetOp>(user);
      if (!read || read.getIndex().getParentBlock() != signal->getBlock())
        return std::nullopt;
      reads.push_back(read);
    }
  }
  SmallVector<ProcessOp> procList(procSet.begin(), procSet.end());
  llvm::sort(procList,
             [](ProcessOp a, ProcessOp b) { return a->isBeforeInBlock(b); });
  unsigned granule = wordWidth;
  SmallVector<WriteProcess> processes;
  for (ProcessOp proc : procList) {
    auto matched = matchWriteProcess(proc, signal, wordWidth);
    if (!matched)
      return std::nullopt;
    for (auto &[_, pd] : matched->drives) {
      granule = std::gcd(granule, pd.low);
      granule = std::gcd(granule, pd.width);
    }
    processes.push_back(std::move(*matched));
  }
  if (granule == 0 || wordWidth % granule != 0)
    return std::nullopt;
  return ProcessMemory{signal, granule, std::move(processes), std::move(probes),
                       std::move(reads)};
}

static Value clockOf(OpBuilder &builder, Location loc, Value clkBit) {
  if (auto from = clkBit.getDefiningOp<seq::FromClockOp>())
    return from.getInput();
  return seq::ToClockOp::create(builder, loc, clkBit);
}

static void lowerProcessMemory(ProcessMemory &memory) {
  SignalOp signal = memory.signal;
  auto type = cast<hw::ArrayType>(signal.getType().getNestedType());
  unsigned wordWidth = cast<IntegerType>(type.getElementType()).getWidth();
  unsigned maskWidth = wordWidth / memory.granule;
  size_t totalDrives = 0;
  for (WriteProcess &wp : memory.processes)
    totalDrives += wp.drives.size();

  OpBuilder builder(signal);
  auto memType = seq::FirMemType::get(
      builder.getContext(), type.getNumElements(), wordWidth, maskWidth);
  auto name = signal.getNameAttr();
  if (!name)
    name = builder.getStringAttr("");
  auto mem = seq::FirMemOp::create(
      builder, signal.getLoc(), memType, /*readLatency=*/0,
      /*writeLatency=*/1, seq::RUW::Undefined,
      totalDrives > 1 ? seq::WUW::PortOrder : seq::WUW::Undefined, name,
      hw::InnerSymAttr{}, seq::FirMemInitAttr{}, StringAttr{}, Attribute{});

  Value firstClk =
      clockOf(builder, signal.getLoc(), memory.processes.front().clkBit);
  for (WriteProcess &wp : memory.processes) {
    builder.setInsertionPoint(wp.process);
    Location loc = wp.process.getLoc();
    Value clk = clockOf(builder, loc, wp.clkBit);
    Value one = hw::ConstantOp::create(builder, loc, builder.getI1Type(), 1);
    IRMapping mapping;
    DenseMap<Block *, Value> blockCond;
    blockCond[wp.bodyBlock] = one;
    auto addEdge = [&](Block *dest, Value edgeCond) {
      if (dest == wp.waitBlock)
        return;
      Value &cur = blockCond[dest];
      cur = cur ? comb::OrOp::create(builder, loc, cur, edgeCond) : edgeCond;
    };
    auto andCond = [&](Value a, Value b) -> Value {
      if (a == one)
        return b;
      if (b == one)
        return a;
      return comb::AndOp::create(builder, loc, a, b);
    };
    for (Block *bb : wp.topo) {
      Value cond = blockCond.lookup(bb);
      for (Operation &op : bb->without_terminator()) {
        if (isa<SigArrayGetOp, SigExtractOp>(op))
          continue;
        if (auto drv = dyn_cast<DriveOp>(op)) {
          ProcessDrive pd = wp.drives.lookup(drv);
          Value en = cond;
          if (Value drvEn = drv.getEnable())
            en = andCond(en, mapping.lookupOrDefault(drvEn));
          Value addr = mapping.lookupOrDefault(pd.arrayGet.getIndex());
          Value val = mapping.lookupOrDefault(drv.getValue());
          Value data = val;
          Value mask;
          if (maskWidth > 1) {
            SmallVector<Value> parts;
            unsigned hi = wordWidth - (pd.low + pd.width);
            if (hi > 0)
              parts.push_back(hw::ConstantOp::create(
                  builder, drv.getLoc(), builder.getIntegerType(hi), 0));
            parts.push_back(val);
            if (pd.low > 0)
              parts.push_back(hw::ConstantOp::create(
                  builder, drv.getLoc(), builder.getIntegerType(pd.low), 0));
            data = parts.size() == 1
                       ? parts.front()
                       : comb::ConcatOp::create(builder, drv.getLoc(), parts)
                             .getResult();
            APInt maskVal(maskWidth, 0);
            maskVal.setBits(pd.low / memory.granule,
                            (pd.low + pd.width) / memory.granule);
            mask = hw::ConstantOp::create(builder, drv.getLoc(), maskVal);
          }
          seq::FirMemWriteOp::create(builder, drv.getLoc(), mem, addr, clk, en,
                                     data, mask);
          continue;
        }
        builder.clone(op, mapping);
      }
      if (auto br = dyn_cast<cf::BranchOp>(bb->getTerminator())) {
        addEdge(br.getDest(), cond);
      } else if (auto cbr = dyn_cast<cf::CondBranchOp>(bb->getTerminator())) {
        Value c = mapping.lookupOrDefault(cbr.getCondition());
        addEdge(cbr.getTrueDest(), andCond(cond, c));
        Value notC = comb::XorOp::create(builder, loc, c, one);
        addEdge(cbr.getFalseDest(), andCond(cond, notC));
      }
    }
    wp.process.erase();
  }

  for (auto read : memory.reads) {
    if (read->getBlock() == signal->getBlock())
      builder.setInsertionPoint(read);
    else
      builder.setInsertionPointAfter(mem);
    auto enable =
        hw::ConstantOp::create(builder, read.getLoc(), builder.getI1Type(), 1);
    auto port = seq::FirMemReadOp::create(builder, read.getLoc(), mem,
                                          read.getIndex(), firstClk, enable);
    read.replaceAllUsesWith(port.getResult());
    read.erase();
  }
  for (auto probe : memory.probes)
    probe.erase();
  signal.erase();
}

void MultiportMemoriesPass::runOnOperation() {
  SmallVector<Memory> memories;
  SmallVector<ProcessMemory, 0> procMemories;
  for (auto signal : getOperation().getOps<SignalOp>()) {
    if (auto memory = matchMemory(signal))
      memories.push_back(std::move(*memory));
    else if (auto procMem = matchProcessMemory(signal))
      procMemories.push_back(std::move(*procMem));
  }
  for (auto &memory : memories) {
    LLVM_DEBUG(llvm::dbgs() << "Lowering " << memory.signal << " with "
                            << memory.writes.size() << " write ports\n");
    lowerMemory(memory);
  }
  for (auto &memory : procMemories) {
    LLVM_DEBUG(llvm::dbgs()
               << "Lowering process memory " << memory.signal << "\n");
    lowerProcessMemory(memory);
  }
}
