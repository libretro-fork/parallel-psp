#pragma once

#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/MIPSC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs a block. Returns the new PC. */
u32 IRInterpret(MIPSState *mips, const IRInst *inst);

#ifdef __cplusplus
}
#endif
