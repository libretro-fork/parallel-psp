#pragma once

#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/MIPSC.h"

/* Runs a block. Returns the new PC. */
u32 IRInterpret(MIPSState *mips, const IRInst *inst);
