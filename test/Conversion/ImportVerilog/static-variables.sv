// RUN: circt-translate --import-verilog %s | FileCheck %s
// REQUIRES: slang

// A static variable of a procedure is a variable of the module, in front of
// the procedure, with its initializer.
// CHECK-LABEL: moore.module @Static(
// CHECK: [[INIT:%.+]] = moore.constant 5 : l8
// CHECK: %n = moore.variable [[INIT]] : <l8>
// CHECK: moore.procedure always_ff {
// CHECK-NOT: moore.variable
// CHECK: moore.blocking_assign %n
module Static(input logic clk);
  always_ff @(posedge clk) begin
    static logic [7:0] n = 8'd5;
    n = n + 1;
  end
endmodule

// A variable of a named block in a procedure is static.
// CHECK-LABEL: moore.module @NamedBlock(
// CHECK: %t = moore.variable : <l8>
// CHECK: moore.procedure always {
// CHECK-NOT: moore.variable
module NamedBlock(input logic clk);
  always @(posedge clk) begin : b
    reg [7:0] t;
    t = t + 1;
  end
endmodule

// An automatic variable stays in the procedure.
// CHECK-LABEL: moore.module @Automatic(
// CHECK: moore.procedure always_ff {
// CHECK: %n = moore.variable
module Automatic(input logic clk);
  always_ff @(posedge clk) begin
    automatic logic [7:0] n = 8'd5;
    n = n + 1;
  end
endmodule
