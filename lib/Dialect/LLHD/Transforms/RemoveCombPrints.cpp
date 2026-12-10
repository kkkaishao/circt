//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "circt/Dialect/HW/HWOps.h"
#include "circt/Dialect/LLHD/LLHDOps.h"
#include "circt/Dialect/LLHD/LLHDPasses.h"
#include "circt/Dialect/Sim/SimOps.h"

namespace circt {
namespace llhd {
#define GEN_PASS_DEF_REMOVECOMBPRINTSPASS
#include "circt/Dialect/LLHD/LLHDPasses.h.inc"
} // namespace llhd
} // namespace circt

using namespace mlir;
using namespace circt;
using namespace llhd;

namespace {
struct RemoveCombPrintsPass
    : public llhd::impl::RemoveCombPrintsPassBase<RemoveCombPrintsPass> {
  void runOnOperation() override;
};
} // namespace

void RemoveCombPrintsPass::runOnOperation() {
  unsigned blocks = 0;
  for (auto comb : getOperation().getOps<CombinationalOp>()) {
    SmallVector<Operation *> prints;
    comb.walk([&](Operation *op) {
      if (isa<sim::PrintFormattedProcOp, sim::TerminateOp, sim::PauseOp>(op))
        prints.push_back(op);
    });
    if (prints.empty())
      continue;
    for (auto *op : prints)
      op->erase();
    ++blocks;
  }
  if (blocks == 0) {
    markAllAnalysesPreserved();
    return;
  }
  auto module = getOperation();
  mlir::emitWarning(module.getLoc())
      << "module " << module.getModuleName() << ": the prints and stops of "
      << blocks << " combinational always block" << (blocks == 1 ? "" : "s")
      << " are left out";
}
