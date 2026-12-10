// RUN: circt-verilog --llhd-pipeline='hw.module(llhd-wrap-procedural-ops),llhd-inline-calls,hw.module(llhd-mem2reg,llhd-hoist-signals,llhd-hoist-nets,cse,llhd-deseq,canonicalize)' %s | FileCheck %s
// RUN: not circt-verilog --llhd-pipeline='hw.module(nope)' %s 2>&1 | FileCheck %s --check-prefix=ERR
// RUN: not circt-verilog --sroa --llhd-pipeline='hw.module(cse)' %s 2>&1 | FileCheck %s --check-prefix=FLAG
// REQUIRES: slang

// The pass pipeline of `--llhd-pipeline` replaces the LLHD to core pipeline:
// without `llhd-sig2reg`, the register drives its signal.

// CHECK-LABEL: hw.module @Register(
// CHECK: %q = llhd.sig
// CHECK: [[REG:%.+]] = seq.firreg
// CHECK: llhd.assign %q, [[REG]]

// ERR: 'nope' does not refer to a registered pass or pass pipeline
// FLAG: --detect-memories, --infer-clock-ports and --sroa do not apply with --llhd-pipeline
module Register(input clk, input [7:0] d, output logic [7:0] q);
  always_ff @(posedge clk) q <= d;
endmodule
