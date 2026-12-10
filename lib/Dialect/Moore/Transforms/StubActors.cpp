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
#include "llvm/ADT/SetVector.h"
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

static Type nestedValueType(Type ty) {
  if (auto r = dyn_cast<RefType>(ty))
    return r.getNestedType();
  if (auto n = dyn_cast<NetType>(ty))
    return n.getNestedType();
  return {};
}

static bool isStateHolder(Operation *op) {
  return isa<VariableOp, NetOp, AssignedVariableOp>(op);
}

static void collectRootRefs(Value ref, SmallVectorImpl<Value> &roots,
                            SmallVectorImpl<Value> &extraOperands) {
  DenseSet<Value> visited;
  SmallVector<Value> work = {ref};
  while (!work.empty()) {
    Value cur = work.pop_back_val();
    if (!visited.insert(cur).second)
      continue;
    Operation *def = cur.getDefiningOp();
    if (!def || isStateHolder(def)) {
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

static bool isUnsupportedCombOp(Operation *op) {
  if (isa<FuncDPICallOp, InstanceOp, WaitEventOp, WaitDelayOp>(op))
    return true;
  return op->getName().getStringRef().starts_with("moore.builtin.");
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
    for (Block &b : region)
      if (reach[t].contains(&b) != reach[f].contains(&b))
        deps[&b].push_back(cbr.getCondition());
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

// Collects driver RHS values for every module-level variable/net.
static DenseMap<Value, SmallVector<Value>>
collectDrivers(Block *body, bool combOnly) {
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
      if (combOnly && !isCombProcedure(proc))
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
  return drivers;
}

static StringRef stateHolderName(Value v) {
  Operation *def = v.getDefiningOp();
  if (auto var = dyn_cast_or_null<VariableOp>(def))
    if (auto n = var.getName())
      return *n;
  if (auto net = dyn_cast_or_null<NetOp>(def))
    if (auto n = net.getName())
      return *n;
  if (auto avar = dyn_cast_or_null<AssignedVariableOp>(def))
    if (auto n = avar.getName())
      return *n;
  return "";
}

struct StubActorsPass
    : public circt::moore::impl::StubActorsBase<StubActorsPass> {
  using StubActorsBase::StubActorsBase;

  void runOnOperation() override;

private:
  DenseMap<SVModuleOp, SmallVector<SmallVector<unsigned>>> combCache;
  DenseSet<SVModuleOp> combInProgress;

  SmallVector<unsigned> traceInputs(
      ArrayRef<Value> roots, const DenseMap<Value, unsigned> &argIndex,
      const DenseMap<Value, SmallVector<Value>> &drivers,
      SymbolTable &syms, bool combOnly);
  ArrayRef<SmallVector<unsigned>> analyzeComb(SVModuleOp mod,
                                              SymbolTable &syms);
  LogicalResult stubModule(SVModuleOp mod, StringRef origDef,
                           SymbolTable &syms);
};

SmallVector<unsigned> StubActorsPass::traceInputs(
    ArrayRef<Value> roots, const DenseMap<Value, unsigned> &argIndex,
    const DenseMap<Value, SmallVector<Value>> &drivers, SymbolTable &syms,
    bool combOnly) {
  DenseSet<unsigned> found;
  DenseSet<Value> visited;
  SmallVector<Value> work(roots.begin(), roots.end());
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
    if (isStateHolder(def)) {
      if (auto dit = drivers.find(v); dit != drivers.end())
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
    if (combOnly) {
      if (auto inst = dyn_cast<InstanceOp>(def)) {
        auto callee =
            syms.lookup<SVModuleOp>(inst.getModuleNameAttr().getAttr());
        if (!callee)
          continue;
        auto calleeComb = analyzeComb(callee, syms);
        unsigned resIdx = cast<OpResult>(v).getResultNumber();
        if (resIdx < calleeComb.size())
          for (unsigned inIdx : calleeComb[resIdx])
            if (inIdx < inst.getNumOperands())
              work.push_back(inst.getOperand(inIdx));
        continue;
      }
    }
    // Conservatively follow all operands (including DPI calls) and nested
    // regions.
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
}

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

  auto drivers = collectDrivers(body, /*combOnly=*/true);
  SmallVector<SmallVector<unsigned>> result(numOutputs);
  if (output) {
    for (unsigned j = 0; j < numOutputs; ++j)
      result[j] =
          traceInputs({output.getOperand(j)}, argIndex, drivers, syms, true);
  }

  combInProgress.erase(mod);
  auto [insIt, _] = combCache.try_emplace(mod, std::move(result));
  return insIt->second;
}

static void populateStubBody(SVModuleOp mod, ArrayRef<Type> outputTypes) {
  if (mod.getBodyRegion().empty()) {
    Block *b = new Block();
    mod.getBodyRegion().push_back(b);
    for (const hw::ModulePort &p : mod.getModuleType().getPorts())
      if (p.dir != hw::ModulePort::Direction::Output)
        b->addArgument(p.type, mod.getLoc());
  }
  Block *body = mod.getBody();
  for (Operation &op : *body)
    op.dropAllReferences();
  while (!body->empty())
    body->back().erase();
  OpBuilder b = OpBuilder::atBlockEnd(body);
  SmallVector<Value> zeros;
  zeros.reserve(outputTypes.size());
  for (Type ty : outputTypes)
    zeros.push_back(buildZero(b, mod.getLoc(), ty));
  OutputOp::create(b, mod.getLoc(), zeros);
}

LogicalResult StubActorsPass::stubModule(SVModuleOp mod, StringRef origDef,
                                         SymbolTable &syms) {
  Block *body = mod.getBody();
  auto output = dyn_cast<OutputOp>(body->getTerminator());
  hw::ModuleType modType = mod.getModuleType();
  SmallVector<StringAttr> inputNames, outputNames;
  SmallVector<Type> inputTypes, outputTypes;
  for (const hw::ModulePort &p : modType.getPorts()) {
    if (p.dir == hw::ModulePort::Direction::Output) {
      outputNames.push_back(p.name);
      outputTypes.push_back(p.type);
    } else {
      inputNames.push_back(p.name);
      inputTypes.push_back(p.type);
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
  auto allDrivers = hasBody ? collectDrivers(body, /*combOnly=*/false)
                            : DenseMap<Value, SmallVector<Value>>();

  // 1. Detect clock inputs from WaitEventOp / DetectEventOp.
  DenseSet<unsigned> clockInputs;
  DenseMap<unsigned, unsigned> clockScore;
  for (auto proc : body->getOps<ProcedureOp>()) {
    SmallVector<Value> eventVals;
    bool hasStateOrDPI = false;
    proc.walk([&](Operation *inner) {
      if (auto det = dyn_cast<DetectEventOp>(inner))
        eventVals.push_back(det.getInput());
      if (isa<BlockingAssignOp, NonBlockingAssignOp, ContinuousAssignOp,
              FuncDPICallOp>(inner))
        hasStateOrDPI = true;
    });
    if (eventVals.empty())
      continue;
    for (unsigned idx :
         traceInputs(eventVals, argIndex, allDrivers, syms, false)) {
      clockInputs.insert(idx);
      clockScore[idx] += hasStateOrDPI ? 10 : 1;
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

  // Record explicit `rsim.port_comb` outputs; these stay opaque comb.
  DenseSet<unsigned> explicitCombOutputs;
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
      explicitCombOutputs.insert(j);
      StringRef spec = cast<StringAttr>(na.getValue()).getValue();
      DenseSet<unsigned> deps(combDeps[j].begin(), combDeps[j].end());
      if (spec.empty()) {
        if (deps.empty())
          for (unsigned i = 0; i < inputNames.size(); ++i)
            if (!clockInputs.contains(i))
              deps.insert(i);
      } else {
        SmallVector<StringRef> parts;
        spec.split(parts, ',', -1, /*KeepEmpty=*/false);
        for (StringRef p : parts)
          if (auto iit = inputByName.find(p.trim()); iit != inputByName.end())
            deps.insert(iit->second);
      }
      combDeps[j].assign(deps.begin(), deps.end());
      llvm::sort(combDeps[j]);
    }
  }

  // 3. Try transparent combinational shell preservation: peel outputs whose
  //    combinational cone uses only pure combinational ops, module inputs, and
  //    direct reads of sequential/core variables.
  llvm::SetVector<Operation *> keepOps;
  llvm::SetVector<Value> peeledCoreVars;
  SmallVector<unsigned> peeledOutputs;

  if (hasBody && output) {
    // Classify module-level variables/nets into pure-comb vs core.
    DenseSet<Value> seqDrivenVars;
    DenseMap<Value, SmallVector<Operation *>> combDriverOps;
    DenseMap<Operation *, SmallVector<Value>> procDrivenVars;
    for (Operation &op : body->without_terminator()) {
      if (auto net = dyn_cast<NetOp>(op)) {
        if (net.getAssignment())
          combDriverOps[net.getResult()].push_back(&op);
      } else if (auto avar = dyn_cast<AssignedVariableOp>(op)) {
        combDriverOps[avar.getResult()].push_back(&op);
      } else if (auto assign = dyn_cast<ContinuousAssignOp>(op)) {
        SmallVector<Value> roots, extras;
        collectRootRefs(assign.getDst(), roots, extras);
        for (Value r : roots)
          combDriverOps[r].push_back(&op);
      } else if (auto proc = dyn_cast<ProcedureOp>(op)) {
        bool comb = isCombProcedure(proc);
        proc.walk([&](Operation *inner) {
          Value dst;
          if (auto ba = dyn_cast<BlockingAssignOp>(inner))
            dst = ba.getDst();
          else if (auto nba = dyn_cast<NonBlockingAssignOp>(inner))
            dst = nba.getDst();
          else if (auto a = dyn_cast<ContinuousAssignOp>(inner))
            dst = a.getDst();
          else
            return;
          SmallVector<Value> roots, extras;
          collectRootRefs(dst, roots, extras);
          for (Value r : roots) {
            if (comb) {
              combDriverOps[r].push_back(&op);
              procDrivenVars[&op].push_back(r);
            } else {
              seqDrivenVars.insert(r);
            }
          }
        });
      }
    }
    auto isPureCombVar = [&](Value v) {
      return !seqDrivenVars.contains(v) && combDriverOps.count(v);
    };

    for (unsigned j = 0; j < outputNames.size(); ++j) {
      if (explicitCombOutputs.contains(j))
        continue;
      bool hasNonClkDep = llvm::any_of(combDeps[j], [&](unsigned idx) {
        return idx < inputNames.size() && !clockInputs.contains(idx);
      });
      if (!hasNonClkDep)
        continue;

      llvm::SetVector<Operation *> localOps;
      llvm::SetVector<Value> localCoreVars;
      DenseSet<Value> visitedVals;
      DenseSet<Operation *> visitedOps;
      SmallVector<Value> work = {output.getOperand(j)};
      bool ok = true;

      auto enqueueOp = [&](Operation *op) -> bool {
        if (!op || !visitedOps.insert(op).second)
          return true;
        if (op->getBlock() != body)
          return true;
        if (isUnsupportedCombOp(op))
          return false;
        if (auto proc = dyn_cast<ProcedureOp>(op)) {
          if (!isCombProcedure(proc))
            return false;
          for (Value driven : procDrivenVars.lookup(op))
            if (!isPureCombVar(driven))
              return false;
          bool bad = false;
          proc.walk([&](Operation *inner) {
            if (isUnsupportedCombOp(inner))
              bad = true;
            if (auto r = dyn_cast<ReadOp>(inner))
              work.push_back(r.getResult());
            for (Value opnd : inner->getOperands())
              if (opnd.getParentBlock() == body)
                work.push_back(opnd);
          });
          if (bad)
            return false;
          localOps.insert(op);
          return true;
        }
        localOps.insert(op);
        for (Value opnd : op->getOperands())
          work.push_back(opnd);
        for (Region &reg : op->getRegions()) {
          bool bad = false;
          reg.walk([&](Operation *nested) {
            if (isUnsupportedCombOp(nested))
              bad = true;
            for (Value opnd : nested->getOperands())
              if (opnd.getParentBlock() == body)
                work.push_back(opnd);
          });
          if (bad)
            return false;
        }
        return true;
      };

      while (!work.empty() && ok) {
        Value v = work.pop_back_val();
        if (!v || !visitedVals.insert(v).second)
          continue;
        if (argIndex.count(v))
          continue;
        Operation *def = v.getDefiningOp();
        if (!def) {
          ok = false;
          break;
        }
        if (isStateHolder(def)) {
          if (isPureCombVar(v)) {
            localOps.insert(def);
            for (Operation *drv : combDriverOps.lookup(v))
              if (!enqueueOp(drv)) {
                ok = false;
                break;
              }
          } else {
            Type valTy = nestedValueType(v.getType());
            if (!valTy) {
              ok = false;
              break;
            }
            localCoreVars.insert(v);
          }
          continue;
        }
        if (auto read = dyn_cast<ReadOp>(def)) {
          Value ref = read.getInput();
          Operation *refDef = ref.getDefiningOp();
          if (refDef && isStateHolder(refDef) && !isPureCombVar(ref)) {
            Type valTy = nestedValueType(ref.getType());
            if (!valTy) {
              ok = false;
              break;
            }
            localCoreVars.insert(ref);
            // Direct reads of core vars will be replaced by core instance
            // outputs, so do not mark the ReadOp itself as kept.
            continue;
          }
          if (!enqueueOp(def)) {
            ok = false;
            break;
          }
          continue;
        }
        if (!enqueueOp(def)) {
          ok = false;
          break;
        }
      }

      if (ok) {
        peeledOutputs.push_back(j);
        for (Operation *op : localOps)
          keepOps.insert(op);
        for (Value cv : localCoreVars)
          peeledCoreVars.insert(cv);
      }
    }
  }

  // Helper to build `rsim.actor_comb` dictionary for a subset of outputs.
  MLIRContext *ctx = mod.getContext();
  auto buildCombDict = [&](ArrayRef<unsigned> outIndices) -> DictionaryAttr {
    SmallVector<NamedAttribute> entries;
    for (unsigned j : outIndices) {
      SmallVector<StringRef> names;
      for (unsigned idx : combDeps[j])
        if (idx < inputNames.size() && !clockInputs.contains(idx))
          names.push_back(inputNames[idx].getValue());
      if (names.empty())
        continue;
      llvm::sort(names);
      names.erase(std::unique(names.begin(), names.end()), names.end());
      SmallVector<Attribute> attrs;
      for (StringRef n : names)
        attrs.push_back(StringAttr::get(ctx, n));
      entries.emplace_back(outputNames[j], ArrayAttr::get(ctx, attrs));
    }
    return entries.empty() ? DictionaryAttr()
                           : DictionaryAttr::get(ctx, entries);
  };

  // Case A: Transparent combinational shell preserved; extract inner core.
  if (!peeledOutputs.empty()) {
    DenseSet<unsigned> peeledSet(peeledOutputs.begin(), peeledOutputs.end());
    SmallVector<unsigned> coreDirectOutputs;
    SmallVector<hw::ModulePort> corePorts;
    for (auto [name, ty] : llvm::zip(inputNames, inputTypes))
      corePorts.push_back({name, ty, hw::ModulePort::Input});

    llvm::StringSet<> usedOutNames;
    SmallVector<Type> coreOutTypes;
    for (unsigned j = 0; j < outputNames.size(); ++j) {
      if (peeledSet.contains(j))
        continue;
      coreDirectOutputs.push_back(j);
      corePorts.push_back(
          {outputNames[j], outputTypes[j], hw::ModulePort::Output});
      coreOutTypes.push_back(outputTypes[j]);
      usedOutNames.insert(outputNames[j].getValue());
    }
    SmallVector<Value> coreVarList(peeledCoreVars.begin(),
                                   peeledCoreVars.end());
    for (auto [idx, cv] : llvm::enumerate(coreVarList)) {
      std::string base = stateHolderName(cv).str();
      if (base.empty())
        base = "core_state_" + std::to_string(idx);
      std::string uname = base;
      for (unsigned k = 0; !usedOutNames.insert(uname).second; ++k)
        uname = base + "_" + std::to_string(k);
      Type valTy = nestedValueType(cv.getType());
      corePorts.push_back(
          {StringAttr::get(ctx, uname), valTy, hw::ModulePort::Output});
      coreOutTypes.push_back(valTy);
    }

    // Verify all core output types can be stubbed with zero constants.
    OpBuilder checkB(mod);
    bool typesOk = true;
    for (Type ty : coreOutTypes) {
      if (!isa<IntType, PackedType, UnpackedArrayType, UnpackedStructType>(ty))
        typesOk = false;
    }
    if (typesOk) {
      // Create unique symbol name for inner core module.
      std::string baseSym = (mod.getSymName() + "__actor_core").str();
      std::string coreSym = baseSym;
      for (unsigned k = 0; syms.lookup(coreSym); ++k)
        coreSym = baseSym + "_" + std::to_string(k);

      OpBuilder modB(mod);
      auto coreMod = SVModuleOp::create(
          modB, mod.getLoc(), StringAttr::get(ctx, coreSym),
          hw::ModuleType::get(ctx, corePorts));
      SymbolTable::setSymbolVisibility(coreMod,
                                       SymbolTable::Visibility::Private);
      coreMod->setAttr("rsim.actor_core", StringAttr::get(ctx, origDef));
      if (auto params = mod->getAttr("sv.parameters"))
        coreMod->setAttr("sv.parameters", params);
      if (detectedClock)
        coreMod->setAttr("rsim.actor_clock", detectedClock);
      if (DictionaryAttr combDict = buildCombDict(coreDirectOutputs))
        coreMod->setAttr("rsim.actor_comb", combDict);
      populateStubBody(coreMod, coreOutTypes);
      syms.insert(coreMod);

      // Instantiate core at the start of `mod`, replace core var reads, and
      // erase all non-kept operations.
      OpBuilder b = OpBuilder::atBlockBegin(body);
      SmallVector<Value> instArgs(body->getArguments().begin(),
                                  body->getArguments().end());
      auto coreInst = InstanceOp::create(
          b, mod.getLoc(), coreOutTypes, StringAttr::get(ctx, "__rsim_core"),
          FlatSymbolRefAttr::get(ctx, coreSym), instArgs,
          ArrayAttr::get(ctx, llvm::to_vector_of<Attribute>(inputNames)),
          ArrayAttr::get(ctx, llvm::map_to_vector(
                                  coreMod.getModuleType().getOutputNames(),
                                  [](Attribute a) { return a; })));
      keepOps.insert(coreInst);

      DenseMap<Value, Value> coreVarReplacement;
      unsigned numDirect = coreDirectOutputs.size();
      for (auto [k, cv] : llvm::enumerate(coreVarList))
        coreVarReplacement[cv] = coreInst.getResult(numDirect + k);

      // Replace direct ReadOps of peeled core variables inside kept ops.
      SmallVector<ReadOp> readsToReplace;
      for (Operation *op : keepOps) {
        op->walk([&](ReadOp r) {
          if (coreVarReplacement.count(r.getInput()))
            readsToReplace.push_back(r);
        });
      }
      // Also check top-level ReadOps whose results feed kept ops.
      for (Operation &op : *body) {
        if (auto r = dyn_cast<ReadOp>(op))
          if (coreVarReplacement.count(r.getInput()))
            readsToReplace.push_back(r);
      }
      for (ReadOp r : readsToReplace)
        r.replaceAllUsesWith(coreVarReplacement.lookup(r.getInput()));

      // Update OutputOp operands for direct Moore outputs to point to coreInst.
      for (auto [k, j] : llvm::enumerate(coreDirectOutputs))
        output->setOperand(j, coreInst.getResult(k));
      keepOps.insert(output);

      // Drop and erase every op in `body` not in `keepOps`.
      SmallVector<Operation *> toErase;
      for (Operation &op : *body)
        if (!keepOps.contains(&op))
          toErase.push_back(&op);
      for (Operation *op : toErase)
        op->dropAllReferences();
      for (Operation *op : llvm::reverse(toErase))
        op->erase();

      mod->removeAttr("rsim.port_comb");
      mod->removeAttr("rsim.actor_comb");
      mod->removeAttr("rsim.actor_clock");
      return success();
    }
  }

  // Case B: Whole-module stub (empty module, explicit opaque comb, or
  //         non-peelable comb path).
  SmallVector<unsigned> allOutIdx;
  for (unsigned j = 0; j < outputNames.size(); ++j)
    allOutIdx.push_back(j);
  if (DictionaryAttr combDict = buildCombDict(allOutIdx))
    mod->setAttr("rsim.actor_comb", combDict);
  else
    mod->removeAttr("rsim.actor_comb");
  if (detectedClock)
    mod->setAttr("rsim.actor_clock", detectedClock);
  mod->removeAttr("rsim.port_comb");

  for (Type ty : outputTypes) {
    OpBuilder checkB(mod);
    if (!isa<IntType, PackedType, UnpackedArrayType, UnpackedStructType>(ty))
      return mod.emitError("unsupported output type ")
             << ty << " in actor module";
  }
  populateStubBody(mod, outputTypes);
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
  SmallVector<std::pair<SVModuleOp, std::string>> matched;
  for (auto mod : top.getOps<SVModuleOp>()) {
    StringRef def = mod.getSymName();
    if (auto attr = mod->getAttrOfType<StringAttr>("sv.definition"))
      def = attr.getValue();
    if (targets.contains(def) || targets.contains(mod.getSymName()))
      matched.push_back({mod, def.str()});
  }
  for (auto &[mod, origDef] : matched)
    if (failed(stubModule(mod, origDef, syms)))
      return signalPassFailure();
}

} // namespace
