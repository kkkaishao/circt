// RUN: circt-opt %s --convert-moore-to-core --verify-diagnostics | FileCheck %s

// A case item that concatenates and replicates constants, as
// `{{4{1'b?}}, 4'b0001}`, ignores its Z bits as a constant item does.
// CHECK-LABEL: hw.module @CaseZConcat
// CHECK: [[ITEM:%.+]] = comb.concat
// CHECK: [[MASK:%.+]] = hw.constant 15 : i8
// CHECK: [[A:%.+]] = comb.and %a, [[MASK]] : i8
// CHECK: [[B:%.+]] = comb.and [[ITEM]], [[MASK]] : i8
// CHECK: comb.icmp ceq [[A]], [[B]] : i8
moore.module @CaseZConcat(in %a : !moore.l8, out y : !moore.i1) {
  %z = moore.constant bZ : l1
  %low = moore.constant 1 : l4
  %0 = moore.replicate %z : l1 -> l4
  %1 = moore.concat %0, %low : (!moore.l4, !moore.l4) -> l8
  %2 = moore.casez_eq %a, %1 : l8
  moore.output %2 : !moore.i1
}

// CHECK-LABEL: hw.module @CaseXZConcat
// CHECK: [[ITEM:%.+]] = comb.concat
// CHECK: [[MASK:%.+]] = hw.constant -4 : i4
// CHECK: [[A:%.+]] = comb.and %a, [[MASK]] : i4
// CHECK: [[B:%.+]] = comb.and [[ITEM]], [[MASK]] : i4
// CHECK: comb.icmp ceq [[A]], [[B]] : i4
moore.module @CaseXZConcat(in %a : !moore.l4, out y : !moore.i1) {
  %x = moore.constant bX : l1
  %high = moore.constant 2 : l2
  %0 = moore.concat %high, %x, %x : (!moore.l2, !moore.l1, !moore.l1) -> l4
  %1 = moore.casexz_eq %a, %0 : l4
  moore.output %1 : !moore.i1
}
