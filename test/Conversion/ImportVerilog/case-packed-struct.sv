// RUN: circt-translate --import-verilog %s | FileCheck %s
// REQUIRES: slang

// The case expression of a packed struct and its items compare as simple bit
// vectors.
// CHECK-LABEL: moore.module @CasePackedStruct
// CHECK: [[S:%.+]] = moore.read %s
// CHECK: [[V:%.+]] = moore.packed_to_sbv [[S]] : struct<{hi: l4, lo: l4}>
// CHECK: moore.casez_eq [[V]], {{%.+}} : l8
// CHECK: moore.case_eq {{%.+}}, {{%.+}} : l8
module CasePackedStruct(input logic [7:0] a, output logic [1:0] y, output logic z);
  typedef struct packed { logic [3:0] hi; logic [3:0] lo; } s_t;
  s_t s;
  assign s = a;
  always_comb begin
    casez (s)
      8'b1???_0001: y = 1;
      default: y = 3;
    endcase
  end
  always_comb begin
    case (s)
      8'h12: z = 1;
      default: z = 0;
    endcase
  end
endmodule
