// RUN: circt-verilog --import-only %s | FileCheck %s --check-prefixes=CHECK,CHECK-ALWAYS
// RUN: circt-verilog --import-only --always-level-sensitive-as-comb %s | FileCheck %s --check-prefixes=CHECK,CHECK-COMB
// REQUIRES: slang

// CHECK-LABEL: moore.module @Foo(
module Foo(input logic a, b, clk, output logic x, y, z, w);
  event e;

  // CHECK-ALWAYS: moore.procedure always {
  // CHECK-ALWAYS:   moore.wait_event {
  // CHECK-COMB:   moore.procedure always_comb {
  // CHECK-COMB-NOT: moore.wait_event
  // CHECK:          moore.blocking_assign %x
  always @(a or b) x = a & b;

  // CHECK-ALWAYS: moore.procedure always {
  // CHECK-COMB:   moore.procedure always_comb {
  // CHECK:          moore.blocking_assign %y
  always @(a) y = a;

  // CHECK:      moore.procedure always {
  // CHECK:        moore.wait_event {
  // CHECK:        moore.nonblocking_assign %z
  always @(posedge clk or b) z <= a;

  // CHECK:      moore.procedure always {
  // CHECK:        moore.wait_event {
  // CHECK:        moore.nonblocking_assign %w
  always @(a iff b) w <= a;

  // CHECK:      moore.procedure always {
  // CHECK:        moore.wait_event {
  always @(e) $display("e");
endmodule
