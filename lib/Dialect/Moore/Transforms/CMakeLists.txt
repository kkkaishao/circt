add_circt_dialect_library(CIRCTMooreTransforms
SimplifyRefs.cpp
SimplifyProcedures.cpp
CreateVTables.cpp
StubActors.cpp

  DEPENDS
  CIRCTMooreTransformsIncGen

  LINK_LIBS PUBLIC
  CIRCTMoore
  CIRCTSupport
  MLIRControlFlowDialect
  MLIRIR
  MLIRPass
  MLIRSCFDialect
  MLIRTransformUtils
)
