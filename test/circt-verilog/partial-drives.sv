// RUN: circt-verilog %s | FileCheck %s
// RUN: circt-verilog --sroa --top=SplitFields %s | FileCheck %s --check-prefix=SROA
// REQUIRES: slang
// UNSUPPORTED: valgrind

// A register that drives a part of a signal leaves no signal behind, whether
// the part is nested or not and whether other parts stay undriven or not. The
// register takes the name of the signal.

// CHECK-LABEL: hw.module @Bits(
// CHECK-NOT: llhd.
// CHECK: %v = seq.firreg %d clock %clk : i4
// CHECK-NOT: llhd.
// CHECK: hw.output
module Bits(input clk, input [3:0] d, output [7:0] w);
  logic [7:0] v;
  always_ff @(posedge clk) v[3:0] <= d;
  assign w = v;
endmodule

// CHECK-LABEL: hw.module @Field(
// CHECK-NOT: llhd.
// CHECK: %s = seq.firreg %d clock %clk : i8
// CHECK-NOT: llhd.
// CHECK: hw.output
module Field(input clk, input [7:0] d, output [15:0] w);
  typedef struct packed { logic [7:0] a; logic [7:0] b; } t;
  t s;
  always_ff @(posedge clk) s.a <= d;
  assign w = s;
endmodule

// CHECK-LABEL: hw.module @NestedField(
// CHECK-NOT: llhd.
// CHECK: %s = seq.firreg %d clock %clk : i8
// CHECK-NOT: llhd.
// CHECK: hw.output
module NestedField(input clk, input [7:0] d, output [31:0] w);
  typedef struct packed { logic [7:0] x; logic [7:0] y; } inner_t;
  typedef struct packed { inner_t lo; inner_t hi; } outer_t;
  outer_t s;
  always_ff @(posedge clk) s.hi.y <= d;
  assign w = s;
endmodule

// CHECK-LABEL: hw.module @PackedArray(
// CHECK-NOT: llhd.
// CHECK: %a = seq.firreg %d clock %clk : i4
// CHECK-NOT: llhd.
// CHECK: hw.output
module PackedArray(input clk, input [3:0] d, output [31:0] w);
  logic [3:0][7:0] a;
  always_ff @(posedge clk) a[1][3:0] <= d;
  assign w = a;
endmodule

// CHECK-LABEL: hw.module @ArrayOfStructs(
// CHECK-NOT: llhd.
// CHECK: %t = seq.firreg %d clock %clk : i8
// CHECK-NOT: llhd.
// CHECK: hw.output
module ArrayOfStructs(input clk, input [7:0] d, output [7:0] q);
  typedef struct packed { logic [7:0] x; logic [7:0] y; } t_t;
  t_t t [2];
  always_ff @(posedge clk) t[1].y <= d;
  assign q = t[1].y;
endmodule

// CHECK-LABEL: hw.module @TwoFields(
// CHECK-NOT: llhd.
// CHECK-COUNT-2: seq.firreg
// CHECK-NOT: llhd.
// CHECK: hw.output
module TwoFields(input clk, input en, input [7:0] d, output [15:0] w);
  typedef struct packed { logic [7:0] a; logic [7:0] b; } t;
  t s;
  always_ff @(posedge clk) begin
    s.a <= d;
    if (en) s.b <= d;
  end
  assign w = s;
endmodule

// A loop of an initial block that sets a memory to zero is removed with a
// register that drives one element.

// CHECK-LABEL: hw.module @ZeroInitial(
// CHECK-NOT: llhd.
// CHECK: %m = seq.firreg %d clock %clk : i8
// CHECK-NOT: llhd.
// CHECK: hw.output
module ZeroInitial(input clk, input [7:0] d, output [7:0] q);
  logic [7:0] m [4];
  initial for (int i = 0; i < 4; i++) m[i] = 0;
  always @(posedge clk) m[1] <= d;
  assign q = m[1];
endmodule

// A signal without drive and initial value reads as zero.

// CHECK-LABEL: hw.module @Undriven(
// CHECK-NOT: llhd.
// CHECK: hw.output %a
module Undriven(input [7:0] a, output [7:0] q);
  logic [7:0] x;
  assign q = a + x;
endmodule

// So do the undriven fields of a signal that SROA splits.

// SROA-LABEL: hw.module @SplitFields(
// SROA-NOT: llhd.
// SROA-COUNT-2: seq.firreg
// SROA-NOT: llhd.
// SROA: hw.output
module SplitFields(input clk, input [7:0] a, b, output [31:0] w);
  typedef struct packed { logic [7:0] x; logic [7:0] y; } t_t;
  t_t t [2];
  always @(posedge clk) t[0].x <= a;
  always @(posedge clk) t[1].y <= b;
  assign w = {t[0], t[1]};
endmodule

// Partially driven, slice-driven, undriven and supply nets are resolved.

// CHECK-LABEL: hw.module @Nets(
// CHECK-NOT: llhd.
// CHECK: hw.output
module Nets(input [3:0] a, b, output [7:0] w_full, w_part, w_undriven, output [3:0] w_sup);
  wire [7:0] full;
  assign full[3:0] = a;
  assign full[7:4] = b;
  assign w_full = full;

  wire [7:0] part;
  assign part[3:0] = a;
  assign w_part = part;

  wire [7:0] undriven;
  assign w_undriven = undriven;

  supply0 [1:0] gnd;
  supply1 [1:0] vdd;
  assign w_sup = {vdd, gnd};
endmodule
