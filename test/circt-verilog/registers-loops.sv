// RUN: circt-verilog %s | FileCheck %s
// REQUIRES: slang
// UNSUPPORTED: valgrind

// Loops of clocked always blocks are unrolled before registers are detected,
// also when they index an array at the indices of nested loops.

// CHECK-LABEL: hw.module @NestedLoops(
// CHECK-NOT: llhd.
// CHECK: seq.firreg
// CHECK-NOT: llhd.
// CHECK: hw.output
module NestedLoops(input logic clk, input logic rst, input logic [7:0] d,
                   output logic [7:0] q);
  logic [7:0] m [0:3];
  integer i, j;
  always @(posedge clk) begin
    if (rst) begin
      for (i = 0; i < 2; i = i + 1)
        for (j = 0; j < 2; j = j + 1)
          m[2*i+j] <= 0;
    end else begin
      m[0] <= d;
      for (i = 0; i < 2; i = i + 1)
        for (j = 0; j < 2; j = j + 1)
          if (2*i+j > 0) m[2*i+j] <= m[2*i+j-1];
    end
  end
  assign q = m[3];
endmodule

// CHECK-LABEL: hw.module @InnerIndex(
// CHECK-NOT: llhd.
// CHECK: seq.firreg
// CHECK-NOT: llhd.
// CHECK: hw.output
module InnerIndex(input logic clk, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] m [0:1][0:1];
  integer j;
  always @(posedge clk) begin
    m[0][0] <= d;
    for (j = 0; j < 2; j = j + 1) m[1][j] <= m[0][j];
    m[0][1] <= m[0][0];
  end
  assign q = m[1][1];
endmodule

// A combinational loop whose bound depends on an outer loop and whose body
// branches back to the header twice is unrolled.

// CHECK-LABEL: hw.module @InnerBound(
// CHECK-NOT: llhd.
// CHECK: hw.output
module InnerBound(input logic clk, input logic [2:0] k, input logic [31:0] d,
                  output logic [7:0] q);
  logic [7:0] o;
  integer i, j;
  always @(*) begin
    o = 0;
    for (i = 0; i < 4; i = i + 1)
      for (j = 0; j < 4 - i; j = j + 1)
        if (i + j == k) o = d[i*8 +: 8];
  end
  always @(posedge clk) q <= o;
endmodule
