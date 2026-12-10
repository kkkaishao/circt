// RUN: circt-opt --llhd-sig2reg %s | FileCheck %s

func.func private @unknown_time() -> !llhd.time
func.func private @use_signal(%arg0: !llhd.ref<i42>)

// CHECK-LABEL: @RemoveUnprobed
hw.module @RemoveUnprobed(in %d: i42, in %e: i1) {
  %0 = hw.constant 0 : i42
  // CHECK-NOT: llhd.sig
  %a = llhd.sig %0 : <i42>
  %b = llhd.sig %0 : <i42>
  // CHECK-NOT: llhd.drv
  llhd.assign %a, %d : i42
  llhd.assign %b, %d if %e : i42
  // CHECK: hw.output
}

// CHECK-LABEL: hw.module @RemoveUnprobedMultiplyDriven
hw.module @RemoveUnprobedMultiplyDriven(in %a : i42, in %b : i42) {
  // CHECK-NOT: llhd.sig
  %x = llhd.sig %a : <i42>
  %t = llhd.constant_time <0ns, 1d>
  llhd.assign %x, %a : i42
  llhd.drv %x, %b after %t : i42
  // CHECK: hw.output
}

// CHECK-LABEL: hw.module @SkipDrivenFromDifferentBlock
hw.module @SkipDrivenFromDifferentBlock(in %a : i42, in %c : i1, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig
  %x = llhd.sig %a : <i42>
  scf.if %c {
    // CHECK: llhd.assign [[SIG]], %a
    llhd.assign %x, %a : i42
  }
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipUnsupportedUser
hw.module @SkipUnsupportedUser(in %a : i42, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig
  %x = llhd.sig %a : <i42>
  // CHECK: llhd.assign [[SIG]], %a
  llhd.assign %x, %a : i42
  // CHECK: func.call @use_signal([[SIG]])
  func.call @use_signal(%x) : (!llhd.ref<i42>) -> ()
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipMultipleDrivers
hw.module @SkipMultipleDrivers(in %a : i42, in %b : i42, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig
  %x = llhd.sig %a : <i42>
  %t = llhd.constant_time <0ns, 1d>
  // CHECK: llhd.assign [[SIG]], %a
  llhd.assign %x, %a : i42
  // CHECK: llhd.drv [[SIG]], %b
  llhd.drv %x, %b after %t : i42
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipConditionalDrive
hw.module @SkipConditionalDrive(in %a : i42, in %c : i1, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig
  %x = llhd.sig %a : <i42>
  // CHECK: llhd.assign [[SIG]], %a if %c
  llhd.assign %x, %a if %c : i42
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipDelayedDriveWithInit
hw.module @SkipDelayedDriveWithInit(in %a : i42, in %b : i42, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig
  %x = llhd.sig %a : <i42>
  %t = llhd.constant_time <1ns, 0d>
  // CHECK: llhd.drv [[SIG]], %b
  llhd.drv %x, %b after %t : i42
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteNonConstantDriveDelay
hw.module @PromoteNonConstantDriveDelay(in %b : i42, out o : i42) {
  %x = llhd.sig : <i42>
  // CHECK: [[T:%.+]] = func.call @unknown_time()
  %t = func.call @unknown_time() : () -> !llhd.time
  llhd.drv %x, %b after %t : i42
  %p = llhd.prb %x : i42
  // CHECK: [[DLY:%.+]] = llhd.delay %b by [[T]] : i42
  // CHECK: hw.output [[DLY]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteUndrivenWithoutInit
hw.module @PromoteUndrivenWithoutInit(out o : i42) {
  // CHECK-NOT: llhd.
  // CHECK: [[ZERO:%.+]] = hw.constant 0 : i42
  // CHECK-NOT: llhd.
  %x = llhd.sig : <i42>
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[ZERO]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteUndrivenArrayWithoutInit
hw.module @PromoteUndrivenArrayWithoutInit(out o : !hw.array<2xi8>) {
  // CHECK-NOT: llhd.
  // CHECK: [[ZERO:%.+]] = hw.constant 0 : i16
  // CHECK: [[ARRAY:%.+]] = hw.bitcast [[ZERO]] : (i16) -> !hw.array<2xi8>
  // CHECK-NOT: llhd.
  %x = llhd.sig : <!hw.array<2xi8>>
  %p = llhd.prb %x : !hw.array<2xi8>
  // CHECK: hw.output [[ARRAY]]
  hw.output %p : !hw.array<2xi8>
}

// CHECK-LABEL: hw.module @SkipUndrivenWithNonConstantInit
hw.module @SkipUndrivenWithNonConstantInit(in %a : i42, out o : i42) {
  // CHECK: [[SIG:%.+]] = llhd.sig %a
  %x = llhd.sig %a : <i42>
  // CHECK: [[PRB:%.+]] = llhd.prb [[SIG]]
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[PRB]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteUndrivenWithConstantInit
hw.module @PromoteUndrivenWithConstantInit(out o : i42) {
  // CHECK-NOT: llhd.sig
  // CHECK: [[C:%.+]] = hw.constant 9 : i42
  %c = hw.constant 9 : i42
  %x = llhd.sig %c : <i42>
  %p = llhd.prb %x : i42
  // CHECK: hw.output [[C]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteAssign
hw.module @PromoteAssign(in %a : i42, in %b : i42, out o1 : i42, out o2 : i42) {
  // CHECK-NOT: llhd.sig
  %x = llhd.sig %a : <i42>
  llhd.assign %x, %b : i42
  %p1 = llhd.prb %x : i42
  %p2 = llhd.prb %x : i42
  // CHECK: hw.output %b, %b
  hw.output %p1, %p2 : i42, i42
}

// CHECK-LABEL: hw.module @PromoteDelayedDrive
hw.module @PromoteDelayedDrive(in %b : i42, out o : i42) {
  // CHECK-NOT: llhd.sig
  // CHECK-NOT: llhd.drv
  %x = llhd.sig : <i42>
  %t = llhd.constant_time <1ns, 0d>
  llhd.drv %x, %b after %t : i42
  %p = llhd.prb %x : i42
  // CHECK: [[T:%.+]] = llhd.constant_time <1ns, 0d>
  // CHECK: [[DLY:%.+]] = llhd.delay %b by [[T]] : i42
  // CHECK: hw.output [[DLY]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteNet
hw.module @PromoteNet(in %a : i42, out o : i42) {
  // CHECK-NOT: llhd.net
  // CHECK-NOT: llhd.assign_net
  %x = llhd.net wire : <i42>
  llhd.assign_net %x, %a : i42
  %p = llhd.prb_net %x : i42
  // CHECK: hw.output %a
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @RemoveUnprobedNet
hw.module @RemoveUnprobedNet(in %a : i42) {
  // CHECK-NOT: llhd.net
  %x = llhd.net wire : <i42>
  llhd.assign_net %x, %a : i42
}

// CHECK-LABEL: hw.module @SkipNetMultipleDrives
hw.module @SkipNetMultipleDrives(in %a : i42, in %b : i42, out o : i42) {
  // CHECK: llhd.net
  %x = llhd.net wire : <i42>
  llhd.assign_net %x, %a : i42
  llhd.assign_net %x, %b : i42
  %p = llhd.prb_net %x : i42
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipNetConditionalDrive
hw.module @SkipNetConditionalDrive(in %a : i42, in %en : i1, out o : i42) {
  // CHECK: llhd.net
  %x = llhd.net wire : <i42>
  llhd.assign_net %x, %a if %en : i42
  %p = llhd.prb_net %x : i42
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @SkipNetPullKind
hw.module @SkipNetPullKind(in %a : i42, out o : i42) {
  // CHECK: llhd.net
  %x = llhd.net tri0 : <i42>
  llhd.assign_net %x, %a : i42
  %p = llhd.prb_net %x : i42
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteUndrivenNet
hw.module @PromoteUndrivenNet(out o : i42) {
  // CHECK-NOT: llhd.
  // CHECK: [[ZERO:%.+]] = hw.constant 0 : i42
  // CHECK-NOT: llhd.
  %x = llhd.net wire : <i42>
  %p = llhd.prb_net %x : i42
  // CHECK: hw.output [[ZERO]]
  hw.output %p : i42
}

// CHECK-LABEL: hw.module @PromoteSupplyNets
hw.module @PromoteSupplyNets(out lo : i4, out hi : i4) {
  // CHECK-NOT: llhd.
  // CHECK-DAG: [[ZERO:%.+]] = hw.constant 0 : i4
  // CHECK-DAG: [[ONES:%.+]] = hw.constant -1 : i4
  // CHECK-NOT: llhd.
  %gnd = llhd.net supply0 : <i4>
  %vdd = llhd.net supply1 : <i4>
  %p0 = llhd.prb_net %gnd : i4
  %p1 = llhd.prb_net %vdd : i4
  // CHECK: hw.output [[ZERO]], [[ONES]]
  hw.output %p0, %p1 : i4, i4
}
