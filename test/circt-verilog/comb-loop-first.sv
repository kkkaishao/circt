// RUN: circt-verilog %s | FileCheck %s
// REQUIRES: slang
// UNSUPPORTED: valgrind

// The loop of an always_comb block that starts with it is unrolled.

// CHECK-LABEL: hw.module @Unpack(
// CHECK-NOT: llhd.
// CHECK: hw.array_create
// CHECK-NOT: llhd.
// CHECK: hw.output
module Unpack(input logic [63:0] a, output logic [1:0][31:0] q);
  always_comb begin
    for (int j = 0; j < 2; j++) q[j] = a[j*32+:32];
  end
endmodule
