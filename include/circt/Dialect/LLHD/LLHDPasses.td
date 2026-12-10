//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CIRCT_DIALECT_LLHD_LLHDPASSES_TD
#define CIRCT_DIALECT_LLHD_LLHDPASSES_TD

include "mlir/Pass/PassBase.td"

def InlineCallsPass : Pass<"llhd-inline-calls", "ModuleOp"> {
  let summary = "Inline all function calls in HW modules";
  let description = [{
    Inlines `func.call` operations nested within `llhd.combinational`,
    `llhd.process`, and `llhd.final` ops within `hw.module`s. The `func.func`
    definitions are left untouched. After the inlining, MLIR's symbol DCE pass
    may be used to eliminate the function definitions where possible. Recursive
    calls are left unchanged.

    This pass expects the `llhd-wrap-procedural-ops` pass to have already run.
    Otherwise call ops immediately in the module body, a graph region, cannot be
    inlined at all since the graph region cannot accommodate the function's
    control flow.
  }];
  let statistics = [
    Statistic<
      "numInlined", "calls-inlined", "Number of call ops that were inlined"
    >,
  ];
}

def Sig2RegPass : Pass<"llhd-sig2reg", "hw::HWModuleOp"> {
  let summary = "Promote LLHD signals and nets to SSA values.";
  let description = [{
    Replace probes of singly-driven signals and nets (with appropriate net
    kinds) with the driven value, and remove unprobed signals and nets. Probes
    of a signal without drive and initial value, or of an undriven net, read
    zero (or all ones for supply1).

    This pass assumes that CombineDrives has already done the heavy lifting of
    combining multiple partial drives into single whole-signal drives.
  }];
  let dependentDialects = ["circt::hw::HWDialect"];
  let statistics = [
    Statistic<"numPromoted", "promoted",
      "Number of signals promoted to values">,
    Statistic<"numUnused", "unused-removed",
      "Number of removed signals because they were unprobed">,
    Statistic<"numSkipped", "unpromotable",
      "Number of signals that could not be promoted">,
  ];
}

def Mem2RegPass : Pass<"llhd-mem2reg"> {
  let summary = "Promotes memory and signal slots into values.";
  let dependentDialects = [
    "comb::CombDialect",
    "hw::HWDialect",
    "mlir::cf::ControlFlowDialect",
  ];
}

def HoistSignalsPass : Pass<"llhd-hoist-signals"> {
  let summary = "Hoist probes and promote drives to process results";
  let dependentDialects = ["mlir::arith::ArithDialect"];
}

def HoistNetsPass : Pass<"llhd-hoist-nets", "hw::HWModuleOp"> {
  let summary = "Hoist probes of nets";
}

def LowerProcessesPass : Pass<"llhd-lower-processes", "hw::HWModuleOp"> {
  let summary = "Convert process ops to combinational ops where possible";
  let options = [
    Option<"waitFirst", "wait-first", "bool", "false",
           "Also convert processes that wait before they first run">
  ];
}

def DeseqPass : Pass<"llhd-deseq", "hw::HWModuleOp"> {
  let summary = "Convert sequential processes to registers";
  let dependentDialects = [
    "comb::CombDialect",
    "hw::HWDialect",
    "seq::SeqDialect",
  ];
}

def CombineDrivesPass : Pass<"llhd-combine-drives", "hw::HWModuleOp"> {
  let summary = "Combine scalar drives into aggregate drives";
  let description = [{
    If individual drives cover all of an aggregate signal's fields, merge them
    into a single drive of the whole aggregate value.
  }];
  let dependentDialects = [
    "comb::CombDialect",
    "hw::HWDialect",
  ];
}

def WrapProceduralOpsPass : Pass<"llhd-wrap-procedural-ops", "hw::HWModuleOp"> {
  let summary = "Wrap procedural ops in modules to make them inlinable";
  let description = [{
    Operations such as `func.call` or `scf.if` may appear in an `hw.module` body
    directly. They cannot be inlined into the module though, since the inlined
    function or result of converting the SCF ops to the CF dialect may create
    control-flow operations with multiple blocks. This pass wraps such
    operations in `llhd.combinational` ops to give them an SSACFG region to
    inline into.
  }];
  let dependentDialects = [
    "llhd::LLHDDialect",
  ];
  let statistics = [
    Statistic<
      "numOpsWrapped", "ops-wrapped", "Number of procedural ops wrapped"
    >,
  ];
}

def RemoveControlFlowPass : Pass<"llhd-remove-control-flow", "hw::HWModuleOp"> {
  let summary = "Remove acyclic control flow and replace block args with muxes";
  let description = [{
    Remove the control flow in `llhd.combinational` operations by merging all
    blocks into the entry block and replacing block arguments with multiplexers.
    This requires the control flow to be acyclic, for example by unrolling all
    loops beforehand. Additionally, since this moves operations from
    conditionally executed blocks into the unconditionally executed entry block,
    all operations must be side-effect free.
  }];
  let dependentDialects = [
    "comb::CombDialect",
    "hw::HWDialect",
    "mlir::cf::ControlFlowDialect",
  ];
}

def RemoveCombPrintsPass : Pass<"llhd-remove-comb-prints", "hw::HWModuleOp"> {
  let summary = "Remove the prints and stops of combinational blocks";
  let description = [{
    Remove the `sim.proc.print`, `sim.terminate` and `sim.pause` ops of the
    `llhd.combinational` operations, as the `$display`, `$error` and `$fatal`
    of an `always_comb` block or of an assertion in it. A warning on every
    module gives the number of combinational blocks whose ops were removed.
  }];
}

def UnrollLoopsPass : Pass<"llhd-unroll-loops", "hw::HWModuleOp"> {
  let summary = "Unroll control flow loops with static bounds";
  let description = [{
    Unroll loops in `llhd.combinational` and `llhd.process` operations by
    replicating the loop body and replacing induction variables with constants.
    The loop bounds must be known at compile time. A loop whose body branches
    back to its header from several blocks first gets a single latch block. A
    process whose loops were unrolled is canonicalized. Without `processes`,
    only `llhd.combinational` operations are unrolled.
  }];
  let options = [
    Option<"processes", "processes", "bool", "true",
           "Unroll the loops of `llhd.process` operations">
  ];
}

def RemoveZeroInitialsPass : Pass<"llhd-remove-zero-initials",
                                  "hw::HWModuleOp"> {
  let summary = "Remove processes that only set signals to zero once";
  let description = [{
    Remove `llhd.process` ops without `llhd.wait` whose results are only
    driven to signals, and whose values driven to signals that are read are
    zero. A value is zero if it is a zero constant, an array of zeros, an array
    with a zero injected into zero, a mux of zeros, a block argument whose
    incoming values are zero, or a probe of the driven signal. Such a process
    is the `initial` block of a loop that sets a memory to zero. Also remove
    the drives of zero without enable to a signal that a `seq.firreg` drives
    as well, which such a loop becomes once it is unrolled. The drives are
    removed, and the read signals without initial value get the initial value
    zero.
  }];
  let dependentDialects = ["hw::HWDialect"];
}

def MultiportMemoriesPass : Pass<"llhd-multiport-memories",
                                 "hw::HWModuleOp"> {
  let summary = "Lower array signals written by several registers to memories";
  let description = [{
    Lower an `llhd.sig` of an array of integers without an initial value
    other than zero to a `seq.firmem` with a write port per drive, if it has
    several drives, each an unconditional drive of a
    `seq.firreg` without reset, whose next value is
    `comb.mux %en, (hw.array_inject %p[%addr], %data), %reg` with `%p` a probe
    of the signal. These are the always blocks that write one element of a
    memory each. The write port writes `%data` at `%addr` on the clock of the
    register while `%en` is set. The probes of the signal must otherwise be
    read by `hw.array_get` only, each of which becomes a read port without
    latency.
  }];
  let dependentDialects = ["seq::SeqDialect"];
}

#endif // CIRCT_DIALECT_LLHD_LLHDPASSES_TD
