// RUN: circt-verilog -Wno-multiple-always-assigns %s | FileCheck %s
// REQUIRES: slang
// UNSUPPORTED: valgrind

// A memory that two always blocks write becomes a memory of two write ports,
// and the initial block that sets it to zero is removed, whether its loop is
// unrolled or not.

// CHECK-LABEL: hw.module @DualPort(
// CHECK-NOT: llhd.
// CHECK: seq.firmem 0, 1, undefined, undefined : <16 x 8, mask 1>
// CHECK-COUNT-2: seq.firmem.write_port
// CHECK-NOT: llhd.
// CHECK: hw.output
module DualPort(input logic clk, input logic a_we, b_we,
                input logic [3:0] a_addr, b_addr, input logic [7:0] a_din, b_din,
                output logic [7:0] a_dout, b_dout);
  logic [7:0] mem [0:15];
  integer i;
  initial for (i = 0; i < 16; i = i + 1) mem[i] = 0;
  always_ff @(posedge clk) begin
    if (a_we) mem[a_addr] <= a_din;
    a_dout <= mem[a_addr];
  end
  always_ff @(posedge clk) begin
    if (b_we) mem[b_addr] <= b_din;
    b_dout <= mem[b_addr];
  end
endmodule

// CHECK-LABEL: hw.module @LargeDualPort(
// CHECK-NOT: llhd.
// CHECK: seq.firmem 0, 1, undefined, undefined : <4096 x 8, mask 1>
// CHECK-COUNT-2: seq.firmem.write_port
// CHECK-NOT: llhd.
// CHECK: hw.output
module LargeDualPort(input logic clk, input logic a_we, b_we,
                     input logic [11:0] a_addr, b_addr, input logic [7:0] a_din, b_din,
                     output logic [7:0] a_dout, b_dout);
  logic [7:0] mem [0:4095];
  integer i;
  initial for (i = 0; i < 4096; i = i + 1) mem[i] = 0;
  always_ff @(posedge clk) begin
    if (a_we) mem[a_addr] <= a_din;
    a_dout <= mem[a_addr];
  end
  always_ff @(posedge clk) begin
    if (b_we) mem[b_addr] <= b_din;
    b_dout <= mem[b_addr];
  end
endmodule
