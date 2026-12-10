//===- StubActors.cpp - Analyze and stub actor modules in Moore IR --------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "circt/Dialect/Moore/MooreOps.h"
#include "circt/Dialect/Moore/MoorePasses.h"
#include "mlir/Dialect/ControlFlow/IR/ControlFlowOps.h"
#include "mlir/Dialect/SCF/IR/SCF.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringSet.h"

namespace circt {
namespace moore {
#define GEN_PASS_DEF_STUBACTORS
#include "circt/Dialect/Moore/MoorePasses.h.inc"
} // namespace moore
} // namespace circt

using namespace circt;
using namespace moore;
using namespace mlir;

namespace {

static bool isRefOrNetType(Type ty) { return isa<RefType, NetType>(ty); }

static void collectRootRefs(Value ref, SmallVectorImpl<Value> &roots,
                            SmallVectorImpl<Value> &extraOperands) {
  DenseSet<Value> visited;
  SmallVector<Value> work = {ref};
  while (!work.empty()) {
    Value cur = work.pop_back_val();
    if (!visited.insert(cur).second)
      continue;
    Operation *def = cur.getDefiningOp();
    if (!def || isa<VariableOp, NetOp, AssignedVariableOp>(def)) {
      roots.push_back(cur);
      continue;
    }
    bool foundRefOperand = false;
    for (Value operand : def->getOperands()) {
      if (isRefOrNetType(operand.getType())) {
        work.push_back(operand);
        foundRefOperand = true;
      } else {
        extraOperands.push_back(operand);
      }
    }
    if (!foundRefOperand)
      roots.push_back(cur);
  }
}

static bool hasWaitEvent(ProcedureOp proc) {
  bool found = false;
  proc.walk([&](WaitEventOp) { found = true; });
  return found;
}

static bool isCombProcedure(ProcedureOp proc) {
  ProcedureKind kind = proc.getKind();
  if (kind == ProcedureKind::AlwaysComb || kind == ProcedureKind::AlwaysLatch)
    return true;
  if (kind == ProcedureKind::Always)
    return !hasWaitEvent(proc);
  return false;
}

static bool isObserverSink(Operation *op) {
  if (auto dpi = dyn_cast<FuncDPICallOp>(op))
    return dpi.getNumResults() == 0;
  StringRef name = op->getName().getStringRef();
  return name.starts_with("moore.builtin.display") ||
         name.starts_with("moore.builtin.fdisplay") ||
         name.starts_with("moore.builtin.write") ||
         name.starts_with("moore.builtin.fwrite") ||
         name.starts_with("moore.builtin.finish") ||
         name.starts_with("moore.builtin.stop") ||
         name.starts_with("moore.builtin.severity");
}

static DenseMap<Block *, SmallVector<Value>>
computeControlDeps(Region &region) {
  DenseMap<Block *, SmallVector<Value>> deps;
  if (region.getBlocks().size() <= 1)
    return deps;
  DenseMap<Block *, DenseSet<Block *>> reach;
  for (Block &b : region) {
    DenseSet<Block *> &vis = reach[&b];
    SmallVector<Block *> work = {&b};
    while (!work.empty()) {
      Block *cur = work.pop_back_val();
      if (!vis.insert(cur).second)
        continue;
      for (Block *succ : cur->getSuccessors())
        work.push_back(succ);
    }
  }
  for (Block &p : region) {
    auto cbr = dyn_cast<cf::CondBranchOp>(p.getTerminator());
    if (!cbr)
      continue;
    Block *t = cbr.getTrueDest();
    Block *f = cbr.getFalseDest();
    for (Block &b : region) {
      if (reach[t].contains(&b) != reach[f].contains(&b))
        deps[&b].push_back(cbr.getCondition());
    }
  }
  return deps;
}

static void collectEnclosingConditions(Operation *op, Operation *stopAt,
                                       SmallVectorImpl<Value> &conds) {
  for (Operation *p = op->getParentOp(); p && p != stopAt;
       p = p->getParentOp()) {
    if (auto ifOp = dyn_cast<scf::IfOp>(p))
      conds.push_back(ifOp.getCondition());
    else if (auto condOp = dyn_cast<ConditionalOp>(p))
      conds.push_back(condOp.getCondition());
  }
}

static Value buildZero(OpBuilder &b, Location loc, Type ty) {
  if (auto intTy = dyn_cast<IntType>(ty))
    return ConstantOp::create(b, loc, intTy, 0);
  if (auto packed = dyn_cast<PackedType>(ty)) {
    if (IntType sbv = packed.getSimpleBitVector()) {
      Value z = ConstantOp::create(b, loc, sbv, 0);
      return SBVToPackedOp::create(b, loc, packed, z);
    }
  }
  if (auto uarr = dyn_cast<UnpackedArrayType>(ty)) {
    Value elem = buildZero(b, loc, uarr.getElementType());
    if (!elem)
      return {};
    SmallVector<Value> elems(uarr.getSize(), elem);
    return ArrayCreateOp::create(b, loc, uarr, elems);
  }
  if (auto ust = dyn_cast<UnpackedStructType>(ty)) {
    SmallVector<Value> fields;
    for (const auto &member : ust.getMembers()) {
      Value f = buildZero(b, loc, member.type);
      if (!f)
        return {};
      fields.push_back(f);
    }
    return StructCreateOp::create(b, loc, ust, fields);
  }
  return {};
}

struct StubActorsPass
    : public circt::moore::impl::StubActorsBase<StubActorsPass> {
  using StubActorsBase::StubActorsBase;

  void runOnOperation() override;

private:
  // Cached combinational output -> input index dependencies per module.
  DenseMap<SVModuleOp, SmallVector<SmallVector<unsigned>>> combCache;
  DenseSet<SVModuleOp> combInProgress;

  ArrayRef<SmallVector<unsigned>> analyzeComb(SVModuleOp mod,
                                              SymbolTable &syms);
  LogicalResult stubModule(SVModuleOp mod, SymbolTable &syms);
};

ArrayRef<SmallVector<unsigned>> StubActorsPass::analyzeComb(SVModuleOp mod,
                                                            SymbolTable &syms) {
  auto it = combCache.find(mod);
  if (it != combCache.end())
    return it->second;

  auto output = dyn_cast<OutputOp>(mod.getBody()->getTerminator());
  unsigned numOutputs = output ? output.getNumOperands() : 0;
  if (!combInProgress.insert(mod).second) {
    auto &res = combCache[mod];
    res.resize(numOutputs);
    return res;
  }

  Block *body = mod.getBody();
  DenseMap<Value, unsigned> argIndex;
  for (auto [i, arg] : llvm::enumerate(body->getArguments()))
    argIndex[arg] = i;

  // Combinational drivers of every module-level variable/net.
  DenseMap<Value, SmallVector<Value>> drivers;
  auto addDriver = [&](Value dstRef, Value src, ArrayRef<Value> conds) {
    SmallVector<Value> roots, extras;
    collectRootRefs(dstRef, roots, extras);
    for (Value root : roots) {
      auto &list = drivers[root];
      list.push_back(src);
      list.append(extras.begin(), extras.end());
      list.append(conds.begin(), conds.end());
    }
  };

  for (Operation &op : body->without_terminator()) {
    if (auto net = dyn_cast<NetOp>(op)) {
      if (Value v = net.getAssignment())
        drivers[net.getResult()].push_back(v);
    } else if (auto avar = dyn_cast<AssignedVariableOp>(op)) {
      drivers[avar.getResult()].push_back(avar.getInput());
    } else if (auto assign = dyn_cast<ContinuousAssignOp>(op)) {
      addDriver(assign.getDst(), assign.getSrc(), {});
    } else if (auto proc = dyn_cast<ProcedureOp>(op)) {
      if (!isCombProcedure(proc))
        continue;
      auto ctrl = computeControlDeps(proc.getBody());
      proc.walk([&](Operation *inner) {
        Value dst, src;
        if (auto ba = dyn_cast<BlockingAssignOp>(inner)) {
          dst = ba.getDst();
          src = ba.getSrc();
        } else if (auto nba = dyn_cast<NonBlockingAssignOp>(inner)) {
          dst = nba.getDst();
          src = nba.getSrc();
        } else if (auto a = dyn_cast<ContinuousAssignOp>(inner)) {
          dst = a.getDst();
          src = a.getSrc();
        } else {
          return;
        }
        SmallVector<Value> conds;
        if (auto cit = ctrl.find(inner->getBlock()); cit != ctrl.end())
          conds.append(cit->second.begin(), cit->second.end());
        collectEnclosingConditions(inner, proc, conds);
        addDriver(dst, src, conds);
      });
    }
  }

  auto traceInputs = [&](Value rootVal) {
    DenseSet<unsigned> found;
    DenseSet<Value> visited;
    SmallVector<Value> work = {rootVal};
    while (!work.empty()) {
      Value v = work.pop_back_val();
      if (!v || !visited.insert(v).second)
        continue;
      if (auto ait = argIndex.find(v); ait != argIndex.end()) {
        found.insert(ait->second);
        continue;
      }
      if (auto barg = dyn_cast<BlockArgument>(v)) {
        Block *blk = barg.getOwner();
        unsigned idx = barg.getArgNumber();
        for (Block *pred : blk->getPredecessors()) {
          if (auto br = dyn_cast<BranchOpInterface>(pred->getTerminator())) {
            for (unsigned s = 0, e = pred->getNumSuccessors(); s < e; ++s) {
              if (pred->getSuccessor(s) == blk) {
                auto ops = br.getSuccessorOperands(s);
                if (idx < ops.size())
                  work.push_back(ops[idx]);
              }
            }
          }
        }
        continue;
      }
      Operation *def = v.getDefiningOp();
      if (!def)
        continue;
      if (isa<VariableOp, NetOp, AssignedVariableOp>(def)) {
        if (auto dit = drivers.find(v); dit != drivers.end())
          work.append(dit->second.begin(), dit->second.end());
        continue;
      }
      if (auto read = dyn_cast<ReadOp>(def)) {
        SmallVector<Value> roots, extras;
        collectRootRefs(read.getInput(), roots, extras);
        for (Value r : roots)
          work.push_back(r);
        for (Value e : extras)
          work.push_back(e);
        continue;
      }
      if (auto inst = dyn_cast<InstanceOp>(def)) {
        auto callee =
            syms.lookup<SVModuleOp>(inst.getModuleNameAttr().getAttr());
        if (!callee)
          continue;
        auto calleeComb = analyzeComb(callee, syms);
        unsigned resIdx = cast<OpResult>(v).getResultNumber();
        if (resIdx < calleeComb.size()) {
          for (unsigned inIdx : calleeComb[resIdx])
            if (inIdx < inst.getNumOperands())
              work.push_back(inst.getOperand(inIdx));
        }
        continue;
      }
      if (isa<FuncDPICallOp>(def) ||
          def->getName().getStringRef().starts_with("moore.builtin."))
        continue;
      for (Value opnd : def->getOperands())
        work.push_back(opnd);
      for (Region &reg : def->getRegions()) {
        reg.walk([&](Operation *nested) {
          if (isa<ReadOp>(nested)) {
            work.push_back(nested->getResult(0));
            return;
          }
          for (Value opnd : nested->getOperands())
            work.push_back(opnd);
        });
      }
    }
    SmallVector<unsigned> sorted(found.begin(), found.end());
    llvm::sort(sorted);
    return sorted;
  };

  SmallVector<SmallVector<unsigned>> result(numOutputs);
  if (output) {
    for (unsigned j = 0; j < numOutputs; ++j)
      result[j] = traceInputs(output.getOperand(j));
  }

  combInProgress.erase(mod);
  auto [insIt, _] = combCache.try_emplace(mod, std::move(result));
  return insIt->second;
}

LogicalResult StubActorsPass::stubModule(SVModuleOp mod, SymbolTable &syms) {
  Block *body = mod.getBody();
  auto output = dyn_cast<OutputOp>(body->getTerminator());
  hw::ModuleType modType = mod.getModuleType();
  SmallVector<StringAttr> inputNames, outputNames;
  SmallVector<Type> outputTypes;
  for (const hw::ModulePort &p : modType.getPorts()) {
    if (p.dir == hw::ModulePort::Direction::Output) {
      outputNames.push_back(p.name);
      outputTypes.push_back(p.type);
    } else {
      inputNames.push_back(p.name);
    }
  }
  DenseMap<Value, unsigned> argIndex;
  llvm::StringMap<unsigned> inputByName;
  for (auto [i, arg] : llvm::enumerate(body->getArguments())) {
    argIndex[arg] = i;
    if (i < inputNames.size())
      inputByName[inputNames[i].getValue()] = i;
  }

  bool hasBody = !body->without_terminator().empty();

  // Collect ALL drivers (combinational + sequential) for backward demand and
  // clock tracing.
  DenseMap<Value, SmallVector<Value>> allDrivers;
  auto addAllDriver = [&](Value dstRef, Value src, ArrayRef<Value> conds) {
    SmallVector<Value> roots, extras;
    collectRootRefs(dstRef, roots, extras);
    for (Value root : roots) {
      auto &list = allDrivers[root];
      list.push_back(src);
      list.append(extras.begin(), extras.end());
      list.append(conds.begin(), conds.end());
    }
  };

  for (Operation &op : body->without_terminator()) {
    if (auto net = dyn_cast<NetOp>(op)) {
      if (Value v = net.getAssignment())
        allDrivers[net.getResult()].push_back(v);
    } else if (auto avar = dyn_cast<AssignedVariableOp>(op)) {
      allDrivers[avar.getResult()].push_back(avar.getInput());
    } else if (auto assign = dyn_cast<ContinuousAssignOp>(op)) {
      addAllDriver(assign.getDst(), assign.getSrc(), {});
    } else if (auto proc = dyn_cast<ProcedureOp>(op)) {
      auto ctrl = computeControlDeps(proc.getBody());
      proc.walk([&](Operation *inner) {
        Value dst, src;
        if (auto ba = dyn_cast<BlockingAssignOp>(inner)) {
          dst = ba.getDst();
          src = ba.getSrc();
        } else if (auto nba = dyn_cast<NonBlockingAssignOp>(inner)) {
          dst = nba.getDst();
          src = nba.getSrc();
        } else if (auto a = dyn_cast<ContinuousAssignOp>(inner)) {
          dst = a.getDst();
          src = a.getSrc();
        } else {
          return;
        }
        SmallVector<Value> conds;
        if (auto cit = ctrl.find(inner->getBlock()); cit != ctrl.end())
          conds.append(cit->second.begin(), cit->second.end());
        collectEnclosingConditions(inner, proc, conds);
        addAllDriver(dst, src, conds);
      });
    }
  }

  // Backward traversal over allDrivers + SSA to find all inputs reaching a set
  // of root values.
  auto traceBackwardAll = [&](ArrayRef<Value> roots) {
    DenseSet<unsigned> foundInputs;
    DenseSet<Value> visited;
    SmallVector<Value> work(roots.begin(), roots.end());
    while (!work.empty()) {
      Value v = work.pop_back_val();
      if (!v || !visited.insert(v).second)
        continue;
      if (auto ait = argIndex.find(v); ait != argIndex.end()) {
        foundInputs.insert(ait->second);
        continue;
      }
      if (auto barg = dyn_cast<BlockArgument>(v)) {
        Block *blk = barg.getOwner();
        unsigned idx = barg.getArgNumber();
        for (Block *pred : blk->getPredecessors()) {
          if (auto br = dyn_cast<BranchOpInterface>(pred->getTerminator())) {
            for (unsigned s = 0, e = pred->getNumSuccessors(); s < e; ++s) {
              if (pred->getSuccessor(s) == blk) {
                auto ops = br.getSuccessorOperands(s);
                if (idx < ops.size())
                  work.push_back(ops[idx]);
              }
            }
          }
        }
        continue;
      }
      Operation *def = v.getDefiningOp();
      if (!def)
        continue;
      if (isa<VariableOp, NetOp, AssignedVariableOp>(def)) {
        if (auto dit = allDrivers.find(v); dit != allDrivers.end())
          work.append(dit->second.begin(), dit->second.end());
        continue;
      }
      if (auto read = dyn_cast<ReadOp>(def)) {
        SmallVector<Value> rts, extras;
        collectRootRefs(read.getInput(), rts, extras);
        work.append(rts.begin(), rts.end());
        work.append(extras.begin(), extras.end());
        continue;
      }
      for (Value opnd : def->getOperands())
        work.push_back(opnd);
      for (Region &reg : def->getRegions()) {
        reg.walk([&](Operation *nested) {
          if (isa<ReadOp>(nested)) {
            work.push_back(nested->getResult(0));
            return;
          }
          for (Value opnd : nested->getOperands())
            work.push_back(opnd);
        });
      }
    }
    return foundInputs;
  };

  // 1. Detect clock inputs from WaitEventOp / DetectEventOp.
  DenseSet<unsigned> clockInputs;
  DenseMap<unsigned, unsigned> clockScore;
  for (auto proc : body->getOps<ProcedureOp>()) {
    SmallVector<Value> eventVals;
    bool hasNonObserverWrite = false;
    proc.walk([&](Operation *inner) {
      if (auto det = dyn_cast<DetectEventOp>(inner))
        eventVals.push_back(det.getInput());
      if (isa<BlockingAssignOp, NonBlockingAssignOp, ContinuousAssignOp>(inner))
        hasNonObserverWrite = true;
      if (auto dpi = dyn_cast<FuncDPICallOp>(inner))
        if (dpi.getNumResults() > 0)
          hasNonObserverWrite = true;
    });
    if (eventVals.empty())
      continue;
    DenseSet<unsigned> clks = traceBackwardAll(eventVals);
    for (unsigned idx : clks) {
      clockInputs.insert(idx);
      clockScore[idx] += hasNonObserverWrite ? 10 : 1;
    }
  }
  StringAttr detectedClock;
  unsigned bestScore = 0;
  for (auto [idx, score] : clockScore) {
    if (idx < inputNames.size() && score > bestScore) {
      bestScore = score;
      detectedClock = inputNames[idx];
    }
  }

  // 2. Analyze combinational output -> input dependencies.
  SmallVector<SmallVector<unsigned>> combDeps;
  if (hasBody) {
    ArrayRef<SmallVector<unsigned>> cached = analyzeComb(mod, syms);
    combDeps.assign(cached.begin(), cached.end());
  } else {
    combDeps.resize(outputNames.size());
  }

  // 3. Infer observer inputs: inputs not reaching outputs, instances, or
  // non-void DPI calls, and reaching at least one observer sink.
  DenseSet<unsigned> observerInputs;
  if (auto explicitObs = mod->getAttrOfType<ArrayAttr>("rsim.port_observer")) {
    for (Attribute a : explicitObs)
      if (auto it = inputByName.find(cast<StringAttr>(a).getValue());
          it != inputByName.end())
        observerInputs.insert(it->second);
  }
  if (hasBody) {
    SmallVector<Value> nonObsRoots;
    if (output)
      nonObsRoots.append(output.operand_begin(), output.operand_end());
    mod.walk([&](Operation *op) {
      if (auto inst = dyn_cast<InstanceOp>(op)) {
        nonObsRoots.append(inst.operand_begin(), inst.operand_end());
      } else if (auto dpi = dyn_cast<FuncDPICallOp>(op)) {
        if (dpi.getNumResults() > 0) {
          nonObsRoots.append(dpi.operand_begin(), dpi.operand_end());
          if (auto proc = op->getParentOfType<ProcedureOp>()) {
            auto ctrl = computeControlDeps(proc.getBody());
            if (auto cit = ctrl.find(op->getBlock()); cit != ctrl.end())
              nonObsRoots.append(cit->second.begin(), cit->second.end());
            collectEnclosingConditions(op, proc, nonObsRoots);
          }
        }
      }
    });
    DenseSet<unsigned> nonObsInputs = traceBackwardAll(nonObsRoots);

    SmallVector<Value> obsRoots;
    mod.walk([&](Operation *op) {
      if (!isObserverSink(op))
        return;
      obsRoots.append(op->operand_begin(), op->operand_end());
      if (auto proc = op->getParentOfType<ProcedureOp>()) {
        auto ctrl = computeControlDeps(proc.getBody());
        if (auto cit = ctrl.find(op->getBlock()); cit != ctrl.end())
          obsRoots.append(cit->second.begin(), cit->second.end());
        collectEnclosingConditions(op, proc, obsRoots);
      }
    });
    DenseSet<unsigned> obsReachable = traceBackwardAll(obsRoots);

    for (unsigned idx : obsReachable) {
      if (!clockInputs.contains(idx) && !nonObsInputs.contains(idx))
        observerInputs.insert(idx);
    }
  }

  // Merge explicit `rsim.port_comb` attributes.
  if (auto explicitComb =
          mod->getAttrOfType<DictionaryAttr>("rsim.port_comb")) {
    llvm::StringMap<unsigned> outputByName;
    for (auto [j, name] : llvm::enumerate(outputNames))
      outputByName[name.getValue()] = j;
    for (NamedAttribute na : explicitComb) {
      auto oit = outputByName.find(na.getName().getValue());
      if (oit == outputByName.end())
        continue;
      unsigned j = oit->second;
      StringRef spec = cast<StringAttr>(na.getValue()).getValue();
      DenseSet<unsigned> deps(combDeps[j].begin(), combDeps[j].end());
      if (spec.empty()) {
        if (deps.empty()) {
          for (unsigned i = 0; i < inputNames.size(); ++i)
            if (!clockInputs.contains(i) && !observerInputs.contains(i))
              deps.insert(i);
        }
      } else {
        SmallVector<StringRef> parts;
        spec.split(parts, ',', -1, /*KeepEmpty=*/false);
        for (StringRef p : parts) {
          p = p.trim();
          if (auto iit = inputByName.find(p); iit != inputByName.end())
            deps.insert(iit->second);
        }
      }
      combDeps[j].assign(deps.begin(), deps.end());
      llvm::sort(combDeps[j]);
    }
  }

  // Filter clock & observer inputs out of combDeps, and emit `rsim.actor_comb`.
  MLIRContext *ctx = mod.getContext();
  SmallVector<NamedAttribute> combEntries;
  for (unsigned j = 0; j < outputNames.size(); ++j) {
    SmallVector<StringRef> names;
    for (unsigned idx : combDeps[j]) {
      if (idx < inputNames.size() && !clockInputs.contains(idx) &&
          !observerInputs.contains(idx))
        names.push_back(inputNames[idx].getValue());
    }
    if (names.empty())
      continue;
    llvm::sort(names);
    names.erase(std::unique(names.begin(), names.end()), names.end());
    SmallVector<Attribute> attrs;
    for (StringRef n : names)
      attrs.push_back(StringAttr::get(ctx, n));
    combEntries.emplace_back(outputNames[j], ArrayAttr::get(ctx, attrs));
  }
  if (!combEntries.empty())
    mod->setAttr("rsim.actor_comb", DictionaryAttr::get(ctx, combEntries));
  else
    mod->removeAttr("rsim.actor_comb");

  SmallVector<StringRef> obsNames;
  for (unsigned idx : observerInputs)
    if (idx < inputNames.size())
      obsNames.push_back(inputNames[idx].getValue());
  llvm::sort(obsNames);
  obsNames.erase(std::unique(obsNames.begin(), obsNames.end()), obsNames.end());
  if (!obsNames.empty()) {
    SmallVector<Attribute> attrs;
    for (StringRef n : obsNames)
      attrs.push_back(StringAttr::get(ctx, n));
    mod->setAttr("rsim.actor_observer", ArrayAttr::get(ctx, attrs));
  } else {
    mod->removeAttr("rsim.actor_observer");
  }

  if (detectedClock)
    mod->setAttr("rsim.actor_clock", detectedClock);

  mod->removeAttr("rsim.port_comb");
  mod->removeAttr("rsim.port_observer");

  // 4. Stub the module body: drive every output with a zero constant.
  for (Operation &op : *body)
    op.dropAllReferences();
  while (!body->empty())
    body->back().erase();
  OpBuilder b = OpBuilder::atBlockEnd(body);
  SmallVector<Value> zeros;
  zeros.reserve(outputTypes.size());
  for (Type ty : outputTypes) {
    Value z = buildZero(b, mod.getLoc(), ty);
    if (!z)
      return mod.emitError("unsupported output type ")
             << ty << " in actor module";
    zeros.push_back(z);
  }
  OutputOp::create(b, mod.getLoc(), zeros);
  return success();
}

void StubActorsPass::runOnOperation() {
  if (modules.empty())
    return;
  llvm::StringSet<> targets;
  for (const std::string &name : modules)
    targets.insert(name);

  ModuleOp top = getOperation();
  SymbolTable syms(top);
  SmallVector<SVModuleOp> matched;
  for (auto mod : top.getOps<SVModuleOp>()) {
    StringRef def = mod.getSymName();
    if (auto attr = mod->getAttrOfType<StringAttr>("sv.definition"))
      def = attr.getValue();
    if (targets.contains(def) || targets.contains(mod.getSymName()))
      matched.push_back(mod);
  }
  for (SVModuleOp mod : matched)
    if (failed(stubModule(mod, syms)))
      return signalPassFailure();
}

} // namespace
