// RUN: circt-verilog --ir-hw --rsim-actor-modules=peeled_actor,opaque_actor %s | FileCheck %s

module peeled_actor #(parameter int W = 8) (
  input logic clk_i,
  input logic rst_i,
  input logic v_i,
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
endmodule

module opaque_actor (
  input logic clk_i,
  input logic a_i,
  output logic m_o,
  (* rsim_comb = "a_i" *) output logic c_o
);
endmodule

module top (
  input logic clk_i,
  input logic rst_i,
  input logic v_i,
  output logic [7:0] moore_o,
  output logic yumi_o,
  output logic m_o,
  output logic c_o
);
  peeled_actor #(.W(8)) u_peel (
    .clk_i(clk_i), .rst_i(rst_i), .v_i(v_i),
    .moore_o(moore_o), .yumi_o(yumi_o)
  );
  opaque_actor u_opaque (
    .clk_i(clk_i), .a_i(v_i), .m_o(m_o), .c_o(c_o)
  );
endmodule

// CHECK: hw.module private @peeled_actor__actor_core
// CHECK-SAME: out moore_o : i8, out ready_r : i1
// CHECK-SAME: rsim.actor_clock = "clk_i"
// CHECK-SAME: rsim.actor_core = "peeled_actor"
// CHECK-SAME: sv.parameters = {W = 8 : i64}
// CHECK: hw.module private @peeled_actor
// CHECK: hw.instance "__rsim_core" @peeled_actor__actor_core
// CHECK: comb.and
// CHECK: hw.module private @opaque_actor
// CHECK-SAME: rsim.actor_comb = {c_o = ["a_i"]}
// CHECK: hw.module @top
