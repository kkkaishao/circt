// RUN: circt-opt --llhd-lower-processes %s | FileCheck %s
// RUN: circt-opt --llhd-lower-processes=wait-first %s | FileCheck %s --check-prefix=FIRST

func.func private @dummy()

// CHECK-LABEL: @Trivial(
hw.module @Trivial() {
  // CHECK:      llhd.combinational {
  // CHECK-NEXT:   cf.br ^bb1
  // CHECK-NEXT: ^bb1:
  // CHECK-NEXT:   llhd.yield
  // CHECK-NEXT: }
  llhd.process {
    cf.br ^bb1
  ^bb1:
    llhd.wait ^bb1
  }
}

// CHECK-LABEL: @BlockArgs(
hw.module @BlockArgs(in %a: i42, in %b: i42) {
  // CHECK:      llhd.combinational {
  // CHECK-NEXT:   cf.br ^bb1
  // CHECK-NEXT: ^bb1:
  // CHECK-NEXT:   cf.br ^bb2
  // CHECK-NEXT: ^bb2:
  // CHECK-NEXT:   llhd.yield
  // CHECK-NEXT: }
  llhd.process {
    cf.br ^bb1
  ^bb1:
    cf.br ^bb4(%a : i42)
  ^bb2:
    cf.br ^bb3
  ^bb3:
    cf.br ^bb4(%a : i42)
  ^bb4(%0: i42):
    llhd.wait (%a : i42), ^bb2
  }
}

// CHECK-LABEL: @SupportYieldOperands(
hw.module @SupportYieldOperands(in %a: i42) {
  // CHECK:      llhd.combinational -> i42 {
  // CHECK-NEXT:   cf.br ^bb1
  // CHECK-NEXT: ^bb1:
  // CHECK-NEXT:   llhd.yield %a : i42
  // CHECK-NEXT: }
  llhd.process -> i42 {
    cf.br ^bb1
  ^bb1:
    llhd.wait yield (%a : i42), (%a : i42), ^bb1
  }
}

// CHECK-LABEL: @SupportSeparateProbesOfSameValue(
hw.module @SupportSeparateProbesOfSameValue() {
  %c0_i42 = hw.constant 0 : i42
  %a = llhd.sig %c0_i42 : <i42>
  %0 = llhd.prb %a : i42
  %1 = llhd.prb %a : i42
  // CHECK: llhd.combinational
  llhd.process -> i42 {
    cf.br ^bb1
  ^bb1:
    llhd.wait yield (%0 : i42), (%1 : i42), ^bb1
  }
}

// CHECK-LABEL: @SupportObservedArrays(
hw.module @SupportObservedArrays(in %a: i42, in %b: i42) {
  // CHECK: llhd.combinational
  %0 = hw.array_create %a, %b : i42
  llhd.process {
    cf.br ^bb1
  ^bb1:
    comb.add %a, %b : i42
    llhd.wait (%0 : !hw.array<2xi42>), ^bb1
  }
}

// CHECK-LABEL: @SupportObservedStructs(
hw.module @SupportObservedStructs(in %a: i42, in %b: i42) {
  // CHECK: llhd.combinational
  %0 = hw.struct_create (%a, %b) : !hw.struct<a: i42, b: i42>
  llhd.process {
    cf.br ^bb1
  ^bb1:
    comb.add %a, %b : i42
    llhd.wait (%0 : !hw.struct<a: i42, b: i42>), ^bb1
  }
}

// CHECK-LABEL: @SupportObservedConcats(
hw.module @SupportObservedConcats(in %a: i42, in %b: i42) {
  // CHECK: llhd.combinational
  %0 = comb.concat %a, %b : i42, i42
  llhd.process {
    cf.br ^bb1
  ^bb1:
    comb.add %a, %b : i42
    llhd.wait (%0 : i84), ^bb1
  }
}

// CHECK-LABEL: @SupportObservedBitcasts(
hw.module @SupportObservedBitcasts(in %a: i42, in %b: i42) {
  // CHECK: llhd.combinational
  %0 = hw.bitcast %a : (i42) -> !hw.array<2xi21>
  %1 = hw.bitcast %b : (i42) -> !hw.array<3xi14>
  llhd.process {
    cf.br ^bb1
  ^bb1:
    comb.add %a, %b : i42
    llhd.wait (%0, %1 : !hw.array<2xi21>, !hw.array<3xi14>), ^bb1
  }
}

// CHECK-LABEL: @CommonPattern1(
hw.module @CommonPattern1(in %a: i42, in %b: i42, in %c: i1) {
  // CHECK:      llhd.combinational -> i42 {
  // CHECK-NEXT:   cf.br ^bb1
  // CHECK-NEXT: ^bb1:
  // CHECK-NEXT:   cf.cond_br %c, ^bb2(%a : i42), ^bb2(%b : i42)
  // CHECK-NEXT: ^bb2([[ARG:%.+]]: i42):
  // CHECK-NEXT:   llhd.yield [[ARG]] : i42
  // CHECK-NEXT: }
  %0 = llhd.process -> i42 {
    cf.br ^bb2(%a, %b : i42, i42)
  ^bb1:
    cf.br ^bb2(%a, %b : i42, i42)
  ^bb2(%1: i42, %2: i42):
    cf.cond_br %c, ^bb3(%1 : i42), ^bb3(%2 : i42)
  ^bb3(%3: i42):
    llhd.wait yield (%3 : i42), (%a, %b, %c, %0 : i42, i42, i1, i42), ^bb1
  }
}

// CHECK-LABEL: @SkipIfMultipleWaits(
hw.module @SkipIfMultipleWaits() {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    llhd.wait ^bb2
  ^bb2:
    llhd.wait ^bb1
  }
}

// CHECK-LABEL: @SkipIfNoWaits(
hw.module @SkipIfNoWaits() {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    llhd.halt
  }
}

// CHECK-LABEL: @SkipIfProcessCanHalt(
hw.module @SkipIfProcessCanHalt(in %a: i1) {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    cf.cond_br %a, ^bb2, ^bb3
  ^bb2:
    llhd.wait (%a : i1), ^bb1
  ^bb3:
    llhd.halt
  }
}

// CHECK-LABEL: @SkipIfWaitHasDestinationOperands(
hw.module @SkipIfWaitHasDestinationOperands(in %a: i42) {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    llhd.wait ^bb2(%a : i42)
  ^bb2(%0: i42):
    cf.br ^bb1
  }
}

// CHECK-LABEL: @SkipIfEntryAndWaitConvergeInWrongSpot(
hw.module @SkipIfEntryAndWaitConvergeInWrongSpot(in %a: i42) {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb2  // skip logic after wait
  ^bb1:
    %0 = comb.add %a, %a : i42
    cf.br ^bb2
  ^bb2:
    llhd.wait ^bb1
  }
}

// CHECK-LABEL: @SkipIfEntryAndWaitConvergeWithDifferentBlockArgs(
hw.module @SkipIfEntryAndWaitConvergeWithDifferentBlockArgs(in %a: i42, in %b: i42) {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb2(%a : i42)
  ^bb1:
    cf.br ^bb2(%b : i42)
  ^bb2(%0: i42):
    llhd.wait ^bb1
  }
}

// CHECK-LABEL: @SkipIfValueUnobserved(
hw.module @SkipIfValueUnobserved(in %a: i42) {
  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    %0 = comb.add %a, %a : i42
    llhd.wait ^bb1
  }
}

// CHECK-LABEL: @AllowEntryAndWaitToConvergeWithEquivalentBlockArgs(
hw.module @AllowEntryAndWaitToConvergeWithEquivalentBlockArgs(in %a : i42) {
  // CHECK:      llhd.combinational -> i42 {
  // CHECK-NEXT:   [[ADD:%.+]] = comb.add %a, %a : i42
  // CHECK-NEXT:   cf.br ^bb1
  // CHECK-NEXT: ^bb1:
  // CHECK-NEXT:   llhd.yield [[ADD]] : i42
  // CHECK-NEXT: }
  %0 = llhd.process -> i42 {
    %1 = comb.add %a, %a : i42
    cf.br ^bb2(%1 : i42)
  ^bb1:
    %2 = comb.add %a, %a : i42
    cf.br ^bb2(%2 : i42)
  ^bb2(%3: i42):
    llhd.wait yield (%3 : i42), (%a : i42), ^bb1
  }
}

// CHECK-LABEL: @SkipIfEntryAndWaitConvergeWithSideEffectingOps(
hw.module @SkipIfEntryAndWaitConvergeWithSideEffectingOps(in %a : i42) {
  // CHECK: llhd.process
  %0 = llhd.process -> i42 {
    func.call @dummy() : () -> ()
    cf.br ^bb2
  ^bb1:
    func.call @dummy() : () -> ()
    cf.br ^bb2
  ^bb2:
    llhd.wait yield (%a : i42), (%a : i42), ^bb1
  }
}

hw.module @DelayedWaitsAreNotCombinational(in %v0: i1, in %v1: i1, in %v2: i1) {
  %0 = llhd.constant_time <1ns, 0d>
  %false = hw.constant false
  %a = llhd.sig %false : <i1>

  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    // CHECK: llhd.drv
    llhd.drv %a, %false after %0 : i1
    // CHECK-NEXT: llhd.wait delay
    llhd.wait delay %0, ^bb1
  }

  // CHECK: llhd.process
  llhd.process {
    cf.br ^bb1
  ^bb1:
    // CHECK: call @dummy
    func.call @dummy() : () -> ()
    // CHECK-NEXT: llhd.wait delay
    llhd.wait delay %0, ^bb1
  }
}

// A process that waits before it first runs is not combinational, unless
// `wait-first` starts it at its body. Its values must all be observed.
// CHECK-LABEL: @WaitFirst(
// FIRST-LABEL: @WaitFirst(
hw.module @WaitFirst(in %a : i8, in %b : i8) {
  %c0_i8 = hw.constant 0 : i8
  %false = hw.constant false
  %true = hw.constant true
  // CHECK: llhd.process
  // FIRST-NOT: llhd.process
  // FIRST: llhd.combinational
  // FIRST: llhd.yield [[X:%.+]], %true
  // FIRST: [[X]] = comb.and %a, %b
  %0:2 = llhd.process -> i8, i1 {
    cf.br ^wait(%c0_i8, %false : i8, i1)
  ^wait(%x: i8, %e: i1):
    llhd.wait yield (%x, %e : i8, i1), (%a, %b : i8, i8), ^body
  ^body:
    %1 = comb.and %a, %b : i8
    cf.br ^wait(%1, %true : i8, i1)
  }
}

// CHECK-LABEL: @WaitFirstUnobserved(
// FIRST-LABEL: @WaitFirstUnobserved(
hw.module @WaitFirstUnobserved(in %a : i8, in %b : i8) {
  %c0_i8 = hw.constant 0 : i8
  %false = hw.constant false
  %true = hw.constant true
  // FIRST: llhd.process
  // FIRST: llhd.wait yield ({{.*}}), (%a : i8)
  %0:2 = llhd.process -> i8, i1 {
    cf.br ^wait(%c0_i8, %false : i8, i1)
  ^wait(%x: i8, %e: i1):
    llhd.wait yield (%x, %e : i8, i1), (%a : i8), ^body
  ^body:
    %1 = comb.and %a, %b : i8
    cf.br ^wait(%1, %true : i8, i1)
  }
}

// CHECK-LABEL: @WaitFirstKeepsState(
// FIRST-LABEL: @WaitFirstKeepsState(
hw.module @WaitFirstKeepsState(in %a : i8) {
  %c0_i8 = hw.constant 0 : i8
  // A value that crosses the wait is the state of the process.
  // FIRST: llhd.process
  %0 = llhd.process -> i8 {
    cf.br ^wait(%c0_i8 : i8)
  ^wait(%x: i8):
    llhd.wait yield (%x : i8), (%a : i8), ^body
  ^body:
    %1 = comb.add %x, %a : i8
    cf.br ^wait(%1 : i8)
  }
}

// CHECK-LABEL: @WaitFirstPrints(
// FIRST-LABEL: @WaitFirstPrints(
hw.module @WaitFirstPrints(in %a : i8) {
  %c0_i8 = hw.constant 0 : i8
  // A process with side effects stays.
  // FIRST: llhd.process
  %0 = llhd.process -> i8 {
    cf.br ^wait(%c0_i8 : i8)
  ^wait(%x: i8):
    llhd.wait yield (%x : i8), (%a : i8), ^body
  ^body:
    func.call @dummy() : () -> ()
    cf.br ^wait(%a : i8)
  }
}

// CHECK-LABEL: @ConstantLiveAcrossWait(
hw.module @ConstantLiveAcrossWait(in %a : i8, out y : i8) {
  // A constant defined in the entry block and reused after the wait is not
  // state across the wait.
  // CHECK-NOT: llhd.process
  // CHECK: llhd.combinational
  %0 = llhd.process -> i8 {
    %c1_i8 = hw.constant 1 : i8
    cf.br ^body(%c1_i8 : i8)
  ^resume:
    cf.br ^body(%c1_i8 : i8)
  ^body(%k: i8):
    %1 = comb.add %a, %k : i8
    llhd.wait yield (%1 : i8), (%a : i8), ^resume
  }
  hw.output %0 : i8
}

// CHECK-LABEL: @ObserveNetThroughProbe(
hw.module @ObserveNetThroughProbe(out y : i8) {
  %w = llhd.net wire : <i8>
  %p0 = llhd.prb_net %w {sv.namehint = "w"} : i8
  %p1 = llhd.prb_net %w : i8
  // CHECK-NOT: llhd.process
  // CHECK: llhd.combinational
  %0 = llhd.process -> i8 {
    cf.br ^body
  ^body:
    llhd.wait yield (%p1 : i8), (%p0 : i8), ^body
  }
  hw.output %0 : i8
}
