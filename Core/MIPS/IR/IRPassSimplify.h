#pragma once

#include "Core/MIPS/IR/IRInst.h"

typedef void (*IRPassFunc)(const IRWriter &in, IRWriter &out, const IROptions &opts);
void IRApplyPasses(const IRPassFunc *passes, size_t c, const IRWriter &in, IRWriter &out, const IROptions &opts);

// Block optimizer passes of varying usefulness.
void RemoveLoadStoreLeftRight(const IRWriter &in, IRWriter &out, const IROptions &opts);
void PropagateConstants(const IRWriter &in, IRWriter &out, const IROptions &opts);
void PurgeTemps(const IRWriter &in, IRWriter &out, const IROptions &opts);
void OptimizeFPMoves(const IRWriter &in, IRWriter &out, const IROptions &opts);
void ApplyMemoryValidation(const IRWriter &in, IRWriter &out, const IROptions &opts);
void ReduceVec4Flush(const IRWriter &in, IRWriter &out, const IROptions &opts);

void OptimizeLoadsAfterStores(const IRWriter &in, IRWriter &out, const IROptions &opts);
void OptimizeForInterpreter(const IRWriter &in, IRWriter &out, const IROptions &opts);
