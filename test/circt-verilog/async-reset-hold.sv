// RUN: circt-verilog %s | FileCheck %s
// REQUIRES: slang
// UNSUPPORTED: valgrind

// A memory that an always block with an asynchronous reset writes only while
// the reset is inactive holds its value during the reset.

// CHECK-LABEL: hw.module @Fifo(
// CHECK-NOT: llhd.
// CHECK: seq.firreg {{.+}} reset async
// CHECK: seq.firmem
// CHECK-NOT: llhd.
// CHECK: hw.output
module Fifo(input logic clk, input logic rst_n, input logic push,
            input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem [4];
  logic [1:0] wp;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) wp <= 0;
    else if (push) begin
      mem[wp] <= d;
      wp <= wp + 1;
    end
  end
  assign q = mem[0];
endmodule
