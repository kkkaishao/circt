// RUN: circt-verilog --top=Initials %s | FileCheck %s
// RUN: circt-verilog --sroa --top=Initials %s | FileCheck %s --check-prefix=SROA
// RUN: circt-verilog --top=Structs %s | FileCheck %s --check-prefix=STRUCTS
// RUN: circt-verilog --sroa --top=Structs %s | FileCheck %s --check-prefix=STRUCTS-SROA
// RUN: circt-verilog --top=WholeStructs %s | FileCheck %s --check-prefix=WHOLE
// RUN: circt-verilog --top=Parts %s | FileCheck %s --check-prefix=PARTS
// RUN: circt-verilog -Wno-multiple-always-assigns %s --top=TwoPorts | FileCheck %s --check-prefix=PORTS
// REQUIRES: slang

// The initializers of an output variable port, of an array and of a memory
// become register presets, with the first element of an unpacked array in the
// highest bits, and the memory stays a register.

// CHECK-LABEL: hw.module @Initials(
// CHECK-NOT: seq.firmem
// CHECK-DAG: %p = seq.firreg {{.*}} preset 7 : i8
// CHECK-DAG: %b = seq.firreg {{.*}} preset 258 : !hw.array<2xi8>
// CHECK-DAG: %mem = seq.firreg {{.*}} preset 16909060 : !hw.array<4xi8>

// The elements of an array after SROA take their element of the initializer.

// SROA-LABEL: hw.module @Initials(
// SROA-DAG: %p = seq.firreg {{.*}} preset 7 : i8
// SROA-DAG: %b = seq.firreg {{.*}} preset 1 : i8
// SROA-DAG: %b_0 = seq.firreg {{.*}} preset 2 {name = "b"} : i8
module Initials(input clk, input we, input [1:0] ra, input [7:0] d,
                output logic [7:0] p = 8'd7, output [7:0] q, output [7:0] m);
  logic [7:0] b [2] = '{8'd1, 8'd2};
  logic [7:0] mem [4] = '{8'd1, 8'd2, 8'd3, 8'd4};
  always_ff @(posedge clk)
    if (we) begin
      p <= d;
      b[0] <= d;
      b[1] <= b[0];
      mem[ra] <= d;
    end
  assign q = b[1];
  assign m = mem[ra];
endmodule

// The initializer of a struct is a register preset with the first field in the
// highest bits, and the registers of its fields take their field of it.

// STRUCTS-LABEL: hw.module @Structs(
// STRUCTS-DAG: %s = seq.firreg {{.*}} preset 3 : i8
// STRUCTS-DAG: %u = seq.firreg {{.*}} preset 6 : i8

// STRUCTS-SROA-LABEL: hw.module @Structs(
// STRUCTS-SROA-DAG: %s = seq.firreg {{.*}} preset 3 : i8
// STRUCTS-SROA-DAG: %u = seq.firreg {{.*}} preset 6 : i8
module Structs(input clk, input [7:0] d, output [7:0] q, output [7:0] r);
  typedef struct packed { logic [7:0] a; logic [7:0] b; } packed_t;
  typedef struct { logic [7:0] a; logic [7:0] b; } unpacked_t;
  packed_t s = '{a: 8'd3, b: 8'd4};
  unpacked_t u = '{a: 8'd5, b: 8'd6};
  always_ff @(posedge clk) begin
    s.a <= d;
    u.b <= d;
  end
  assign q = s.b;
  assign r = u.a;
endmodule

// WHOLE-LABEL: hw.module @WholeStructs(
// WHOLE-DAG: %s = seq.firreg {{.*}} preset 772 : !hw.struct<a: i8, b: i8>
// WHOLE-DAG: %u = seq.firreg {{.*}} preset 1286 : !hw.struct<a: i8, b: i8>
module WholeStructs(input clk, input [7:0] d, output [7:0] q, output [7:0] r);
  typedef struct packed { logic [7:0] a; logic [7:0] b; } packed_t;
  typedef struct { logic [7:0] a; logic [7:0] b; } unpacked_t;
  packed_t s = '{a: 8'd3, b: 8'd4};
  unpacked_t u = '{a: 8'd5, b: 8'd6};
  always_ff @(posedge clk) begin
    s <= '{a: d, b: s.b};
    u <= '{a: u.a, b: d};
  end
  assign q = s.b;
  assign r = u.a;
endmodule

// A register that drives a part of a signal takes its part of the initializer,
// or of the constant that an initial block drives to the whole signal.

// PARTS-LABEL: hw.module @Parts(
// PARTS-NOT: llhd.
// PARTS-DAG: %f = seq.firreg {{.*}} preset 3 : i8
// PARTS-DAG: %n = seq.firreg {{.*}} preset 4 : i8
// PARTS-DAG: %e = seq.firreg {{.*}} preset 2 : i8
// PARTS-DAG: %v = seq.firreg {{.*}} preset 5 : i4
// PARTS-DAG: %i = seq.firreg {{.*}} preset 6 : i4
// PARTS-NOT: llhd.
// PARTS: hw.output
module Parts(input clk, input [7:0] d, input [3:0] h,
             output [7:0] qf, qn, qe, output [3:0] qv, output [7:0] qi);
  typedef struct packed { logic [7:0] a; logic [7:0] b; } field_t;
  typedef struct packed { field_t lo; field_t hi; } nested_t;
  field_t f = '{a: 8'd3, b: 8'd4};
  nested_t n = '{lo: '{a: 8'd1, b: 8'd2}, hi: '{a: 8'd3, b: 8'd4}};
  logic [7:0] e [2] = '{8'd1, 8'd2};
  logic [7:0] v = 8'hA5;
  logic [7:0] i;
  initial i = 8'h96;
  always @(posedge clk) begin
    f.a <= d;
    n.hi.b <= d;
    e[1] <= d;
    v[3:0] <= h;
    i[3:0] <= h;
  end
  assign qf = f.a;
  assign qn = n.hi.b;
  assign qe = e[1];
  assign qv = v[3:0];
  assign qi = i;
endmodule

// A memory of two always blocks with an initializer is not lowered to a
// memory.

// PORTS-LABEL: hw.module @TwoPorts(
// PORTS-NOT: seq.firmem
// PORTS: llhd.sig
module TwoPorts(input clk, input [1:0] a0, a1, input [7:0] d0, d1, output [7:0] q);
  logic [7:0] mem [4] = '{8'd1, 8'd2, 8'd3, 8'd4};
  always_ff @(posedge clk) mem[a0] <= d0;
  always_ff @(posedge clk) mem[a1] <= d1;
  assign q = mem[a0];
endmodule
