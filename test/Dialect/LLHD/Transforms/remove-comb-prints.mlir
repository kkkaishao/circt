// RUN: circt-opt %s --llhd-remove-comb-prints --verify-diagnostics | FileCheck %s

// The prints and stops of a combinational block are removed, and the block
// keeps its logic.
// CHECK-LABEL: hw.module @Assert
// CHECK: llhd.combinational
// CHECK-NOT: sim.proc.print
// CHECK-NOT: sim.terminate
// CHECK: llhd.yield
// expected-warning @below {{module Assert: the prints and stops of 1 combinational always block are left out}}
hw.module @Assert(in %a : i1, in %b : i1, out y : i1) {
  %0 = llhd.combinational -> i1 {
    cf.cond_br %a, ^bb1, ^bb2
  ^bb1:
    %msg = sim.fmt.literal "bad"
    sim.proc.print %msg
    sim.terminate failure, quiet
    cf.br ^bb2
  ^bb2:
    llhd.yield %b : i1
  }
  hw.output %0 : i1
}

// A module without prints in combinational blocks is unchanged, and the prints
// of a process stay.
// CHECK-LABEL: hw.module @Process
// CHECK: llhd.process
// CHECK: sim.proc.print
hw.module @Process() {
  llhd.process {
    %msg = sim.fmt.literal "hi"
    sim.proc.print %msg
    llhd.halt
  }
}
