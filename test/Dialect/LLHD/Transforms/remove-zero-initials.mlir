// RUN: circt-opt --llhd-remove-zero-initials %s | FileCheck %s

// CHECK-LABEL: @ZeroLoop(
hw.module @ZeroLoop(in %d : !hw.array<4xi8>, out q : !hw.array<4xi8>) {
  %c0_i2 = hw.constant 0 : i2
  %c1_i2 = hw.constant 1 : i2
  %c3_i2 = hw.constant 3 : i2
  %c0_i8 = hw.constant 0 : i8
  %false = hw.constant false
  %true = hw.constant true
  // A process without wait that injects zeros into the probe of the signal it
  // drives is removed with its drives, and the signal gets the initial value
  // zero. The drive of the unread loop variable goes as well.
  // CHECK: [[ZERO:%.+]] = hw.bitcast %c0_i32 : (i32) -> !hw.array<4xi8>
  // CHECK: %m = llhd.sig [[ZERO]]
  // CHECK-NOT: llhd.process
  // CHECK-NOT: llhd.assign %i
  // CHECK: llhd.assign %m, %d
  %m = llhd.sig : <!hw.array<4xi8>>
  %i = llhd.sig : <i2>
  %p = llhd.prb %m : !hw.array<4xi8>
  %0:3 = llhd.process -> i2, !hw.array<4xi8>, i1 {
    cf.br ^header(%c0_i2, %p, %false : i2, !hw.array<4xi8>, i1)
  ^header(%k: i2, %a: !hw.array<4xi8>, %e: i1):
    %1 = comb.icmp ult %k, %c3_i2 : i2
    cf.cond_br %1, ^body, ^exit
  ^body:
    %2 = hw.array_inject %a[%k], %c0_i8 : !hw.array<4xi8>, i2
    %3 = comb.add %k, %c1_i2 : i2
    cf.br ^header(%3, %2, %true : i2, !hw.array<4xi8>, i1)
  ^exit:
    llhd.halt %k, %a, %e : i2, !hw.array<4xi8>, i1
  }
  llhd.assign %i, %0#0 : i2
  llhd.assign %m, %0#1 if %0#2 : !hw.array<4xi8>
  llhd.assign %m, %d : !hw.array<4xi8>
  hw.output %p : !hw.array<4xi8>
}

// CHECK-LABEL: @NonzeroLoop(
hw.module @NonzeroLoop(out q : !hw.array<2xi8>) {
  %c0_i1 = hw.constant 0 : i1
  %c5_i8 = hw.constant 5 : i8
  // A process that drives a value other than zero is kept.
  // CHECK: llhd.process
  %m = llhd.sig : <!hw.array<2xi8>>
  %p = llhd.prb %m : !hw.array<2xi8>
  %0 = llhd.process -> !hw.array<2xi8> {
    %1 = hw.array_inject %p[%c0_i1], %c5_i8 : !hw.array<2xi8>, i1
    llhd.halt %1 : !hw.array<2xi8>
  }
  llhd.assign %m, %0 : !hw.array<2xi8>
  hw.output %p : !hw.array<2xi8>
}

// CHECK-LABEL: @ZeroDriveAndRegister(
hw.module @ZeroDriveAndRegister(in %clk : !seq.clock, in %d : i8, out q : i8) {
  %c0_i8 = hw.constant 0 : i8
  // A drive of zero without enable to a signal that a register drives as well
  // is removed, and the signal gets the initial value zero.
  // CHECK: %r = llhd.sig %c0_i8
  // CHECK-NEXT: llhd.prb
  // CHECK-NEXT: seq.firreg
  // CHECK-NEXT: llhd.assign %r, %reg
  // CHECK-NEXT: hw.output
  %r = llhd.sig : <i8>
  %p = llhd.prb %r : i8
  %reg = seq.firreg %d clock %clk : i8
  llhd.assign %r, %c0_i8 : i8
  llhd.assign %r, %reg : i8
  hw.output %p : i8
}

// CHECK-LABEL: @ZeroDriveOnly(
hw.module @ZeroDriveOnly(out q : i8) {
  %c0_i8 = hw.constant 0 : i8
  // A drive of zero to a signal without register drives is kept.
  // CHECK: llhd.assign %r, %c0_i8
  %r = llhd.sig : <i8>
  %p = llhd.prb %r : i8
  llhd.assign %r, %c0_i8 : i8
  hw.output %p : i8
}

// CHECK-LABEL: @ZeroDriveAndProjectionRegister(
hw.module @ZeroDriveAndProjectionRegister(in %clk : !seq.clock, in %d : i8, out q : !hw.array<2xi8>) {
  %false = hw.constant false
  %zero = hw.aggregate_constant [0 : i8, 0 : i8] : !hw.array<2xi8>
  // A drive of zero without enable to a signal with an element that a register
  // drives is removed as well.
  // CHECK: %m = llhd.sig
  // CHECK-NOT: llhd.assign %m,
  // CHECK: llhd.assign {{%.+}}, %reg
  %m = llhd.sig : <!hw.array<2xi8>>
  %e = llhd.sig.array_get %m[%false] : <!hw.array<2xi8>>
  %p = llhd.prb %m : !hw.array<2xi8>
  %reg = seq.firreg %d clock %clk : i8
  llhd.assign %m, %zero : !hw.array<2xi8>
  llhd.assign %e, %reg : i8
  hw.output %p : !hw.array<2xi8>
}
