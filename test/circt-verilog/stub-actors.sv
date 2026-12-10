// RUN: circt-verilog --ir-hw --rsim-actor-modules=mealy_actor,empty_actor %s | FileCheck %s

module mealy_actor #(parameter int W = 8) (
  input logic clk_i,
  input logic rst_i,
  input logic v_i,
  input logic dbg_i,
  output logic [W-1:0] moore_o,
  output logic yumi_o
);
  logic ready_r;
  always_ff @(posedge clk_i) begin
    if (rst_i) begin
      ready_r <= 0;
      moore_o <= 0;
    end else begin
      ready_r <= v_i;
      moore_o <= moore_o + 1;
    end
  end
  assign yumi_o = ready_r & v_i;
  always_ff @(posedge clk_i) begin
    if (dbg_i) $display("dbg=%0d", dbg_i);
  end
endmodule

module empty_actor (
  input logic clk_i,
  input logic a_i,
  (* rsim_observer *) input logic obs_i,
  output logic m_o,
  (* rsim_comb = "a_i" *) output logic c_o
);
endmodule

module top (
  input logic clk_i,
  input logic rst_i,
  input logic v_i,
  input logic dbg_i,
  output logic [7:0] moore_o,
  output logic yumi_o,
  output logic m_o,
  output logic c_o
);
  mealy_actor #(.W(8)) u_mealy (
    .clk_i(clk_i), .rst_i(rst_i), .v_i(v_i), .dbg_i(dbg_i),
    .moore_o(moore_o), .yumi_o(yumi_o)
  );
  empty_actor u_empty (
    .clk_i(clk_i), .a_i(v_i), .obs_i(dbg_i), .m_o(m_o), .c_o(c_o)
  );
endmodule

// CHECK: hw.module private @mealy_actor
// CHECK-SAME: rsim.actor_clock = "clk_i"
// CHECK-SAME: rsim.actor_comb = {yumi_o = ["v_i"]}
// CHECK-SAME: rsim.actor_observer = ["dbg_i"]
// CHECK-SAME: sv.parameters = {W = 8 : i64}
// CHECK: hw.module private @empty_actor
// CHECK-SAME: rsim.actor_comb = {c_o = ["a_i"]}
// CHECK-SAME: rsim.actor_observer = ["obs_i"]
// CHECK: hw.module @top
