// RUN: circt-opt --llhd-multiport-memories %s | FileCheck %s

// CHECK-LABEL: @TwoPorts(
hw.module @TwoPorts(in %clka : !seq.clock, in %clkb : !seq.clock, in %ea : i1, in %eb : i1, in %aa : i2, in %ab : i2, in %da : i8, in %db : i8, out qa : i8, out qb : i8) {
  // An array signal that two registers drive, each writing one element of the
  // probe of the signal, becomes a memory with a write port per register and a
  // read port per element read.
  // CHECK-NOT: llhd.sig
  // CHECK: %m = seq.firmem 0, 1, undefined, undefined : <4 x 8, mask 1>
  // CHECK: [[RA:%.+]] = seq.firmem.read_port %m[%aa], clock %clka
  // CHECK: [[RB:%.+]] = seq.firmem.read_port %m[%ab], clock %clka
  // CHECK: seq.firmem.write_port %m[%aa] = %da, clock %clka enable %ea
  // CHECK: seq.firmem.write_port %m[%ab] = %db, clock %clkb enable %eb
  // CHECK-NOT: llhd.assign
  // CHECK: hw.output [[RA]], [[RB]]
  %m = llhd.sig name "m" : <!hw.array<4xi8>>
  %p = llhd.prb %m : !hw.array<4xi8>
  %ra = hw.array_get %p[%aa] : !hw.array<4xi8>, i2
  %rb = hw.array_get %p[%ab] : !hw.array<4xi8>, i2
  %wa = hw.array_inject %p[%aa], %da : !hw.array<4xi8>, i2
  %na = comb.mux bin %ea, %wa, %ma : !hw.array<4xi8>
  %ma = seq.firreg %na clock %clka : !hw.array<4xi8>
  llhd.assign %m, %ma : !hw.array<4xi8>
  %wb = hw.array_inject %p[%ab], %db : !hw.array<4xi8>, i2
  %nb = comb.mux bin %eb, %wb, %mb : !hw.array<4xi8>
  %mb = seq.firreg %nb clock %clkb : !hw.array<4xi8>
  llhd.assign %m, %mb : !hw.array<4xi8>
  hw.output %ra, %rb : i8, i8
}

// CHECK-LABEL: @WholeRead(
hw.module @WholeRead(in %clk : !seq.clock, in %e : i1, in %a : i2, in %d : i8, out q : !hw.array<4xi8>) {
  // A signal whose probe is read other than by element is kept.
  // CHECK: llhd.sig
  %m = llhd.sig : <!hw.array<4xi8>>
  %p = llhd.prb %m : !hw.array<4xi8>
  %w0 = hw.array_inject %p[%a], %d : !hw.array<4xi8>, i2
  %n0 = comb.mux bin %e, %w0, %m0 : !hw.array<4xi8>
  %m0 = seq.firreg %n0 clock %clk : !hw.array<4xi8>
  llhd.assign %m, %m0 : !hw.array<4xi8>
  %w1 = hw.array_inject %p[%a], %d : !hw.array<4xi8>, i2
  %n1 = comb.mux bin %e, %w1, %m1 : !hw.array<4xi8>
  %m1 = seq.firreg %n1 clock %clk : !hw.array<4xi8>
  llhd.assign %m, %m1 : !hw.array<4xi8>
  hw.output %p : !hw.array<4xi8>
}

// CHECK-LABEL: @InitialValue(
hw.module @InitialValue(in %clka : !seq.clock, in %clkb : !seq.clock, in %ea : i1, in %eb : i1, in %aa : i2, in %ab : i2, in %da : i8, in %db : i8, out qa : i8) {
  // An array signal with an initial value other than zero stays a signal.
  // CHECK-NOT: seq.firmem
  // CHECK: %m = llhd.sig
  %init = hw.aggregate_constant [1 : i8, 2 : i8, 3 : i8, 4 : i8] : !hw.array<4xi8>
  %m = llhd.sig name "m" %init : <!hw.array<4xi8>>
  %p = llhd.prb %m : !hw.array<4xi8>
  %ra = hw.array_get %p[%aa] : !hw.array<4xi8>, i2
  %wa = hw.array_inject %p[%aa], %da : !hw.array<4xi8>, i2
  %na = comb.mux bin %ea, %wa, %ma : !hw.array<4xi8>
  %ma = seq.firreg %na clock %clka : !hw.array<4xi8>
  llhd.assign %m, %ma : !hw.array<4xi8>
  %wb = hw.array_inject %p[%ab], %db : !hw.array<4xi8>, i2
  %nb = comb.mux bin %eb, %wb, %mb : !hw.array<4xi8>
  %mb = seq.firreg %nb clock %clkb : !hw.array<4xi8>
  llhd.assign %m, %mb : !hw.array<4xi8>
  hw.output %ra : i8
}

// CHECK-LABEL: @ZeroInitialValue(
hw.module @ZeroInitialValue(in %clka : !seq.clock, in %clkb : !seq.clock, in %ea : i1, in %eb : i1, in %aa : i2, in %ab : i2, in %da : i8, in %db : i8, out qa : i8) {
  // An array signal with the initial value zero becomes a memory.
  // CHECK-NOT: llhd.sig
  // CHECK: %m = seq.firmem
  %c0 = hw.constant 0 : i32
  %init = hw.bitcast %c0 : (i32) -> !hw.array<4xi8>
  %m = llhd.sig name "m" %init : <!hw.array<4xi8>>
  %p = llhd.prb %m : !hw.array<4xi8>
  %ra = hw.array_get %p[%aa] : !hw.array<4xi8>, i2
  %wa = hw.array_inject %p[%aa], %da : !hw.array<4xi8>, i2
  %na = comb.mux bin %ea, %wa, %ma : !hw.array<4xi8>
  %ma = seq.firreg %na clock %clka : !hw.array<4xi8>
  llhd.assign %m, %ma : !hw.array<4xi8>
  %wb = hw.array_inject %p[%ab], %db : !hw.array<4xi8>, i2
  %nb = comb.mux bin %eb, %wb, %mb : !hw.array<4xi8>
  %mb = seq.firreg %nb clock %clkb : !hw.array<4xi8>
  llhd.assign %m, %mb : !hw.array<4xi8>
  hw.output %ra : i8
}
