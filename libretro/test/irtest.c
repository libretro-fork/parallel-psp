/* The IR: its passes, what the guest's instructions become against the interpreter, and the blocks. */

#include <retro_posix_source.h>

#include "cpustub.h"

#include "Core/MIPS/IR/IRAnalysis.h"
#include "Core/MIPS/IR/IRFrontend.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/IR/IRPassSimplify.h"
#include "Core/MIPS/JitCommon/BlockPages.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSAnalyst.h"

bool config_fast_memory(void) { return true; }
void coretiming_force_check(void) {}
const HLEFunction *GetSyscallFunctionData(u32 op, u32 pc)
{
   static const HLEFunction stop = { 0 };

   (void)op;
   (void)pc;
   return &stop;
}
void CallSyscall(u32 op) { (void)op; SET_CORE_STATE(CORE_POWERDOWN); }
void CallSyscallUnresolvedAtPC(u32 pc) { (void)pc; SET_CORE_STATE(CORE_POWERDOWN); }

enum { PASS_VALIDATE, PASS_HALVES, PASS_CONSTANTS, PASS_TEMPS, PASS_LOADS, PASS_INTERPRETER };

#define END { IROP_Bad, 0, 0, 0, 0 }

static const struct
{
   const char *name;
   int pass;
   IRInst input[24];
   IRInst expected[24];
} tests[] = {
   {
      "SimplePurgeTemps", PASS_TEMPS,
      {
         { IROP_Add, IRTEMP_0, MIPS_REG_A0, MIPS_REG_A1, 0 },
         { IROP_Mov, MIPS_REG_V0, IRTEMP_0, 0, 0 },
         { IROP_Add, IRTEMP_0, MIPS_REG_A2, MIPS_REG_A3, 0 },
         { IROP_Mov, MIPS_REG_V1, IRTEMP_0, 0, 0 },
         END
      },
      {
         { IROP_Add, MIPS_REG_V0, MIPS_REG_A0, MIPS_REG_A1, 0 },
         { IROP_Add, MIPS_REG_V1, MIPS_REG_A2, MIPS_REG_A3, 0 },
         END
      }
   },
   {
      "Load32LeftPurgeTemps", PASS_TEMPS,
      {
         { IROP_Mov, IRTEMP_LR_ADDR, MIPS_REG_A0, 0, 0 },
         { IROP_AndConst, IRTEMP_LR_ADDR, IRTEMP_LR_ADDR, 0, 0xFFFFFFFC },
         { IROP_Load32, MIPS_REG_V0, IRTEMP_LR_ADDR, 0, 0 },
         END
      },
      {
         { IROP_AndConst, IRTEMP_LR_ADDR, MIPS_REG_A0, 0, 0xFFFFFFFC },
         { IROP_Load32, MIPS_REG_V0, IRTEMP_LR_ADDR, 0, 0 },
         END
      }
   },
   {
      "SwapClobberTemp", PASS_TEMPS,
      {
         { IROP_Sub, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Mov, MIPS_REG_S0, MIPS_REG_A0, 0, 0 },
         { IROP_Slt, MIPS_REG_A0, MIPS_REG_V0, MIPS_REG_V1, 0 },
         END
      },
      {
         { IROP_Sub, MIPS_REG_S0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Slt, MIPS_REG_A0, MIPS_REG_V0, MIPS_REG_V1, 0 },
         END
      }
   },
   {
      "DoubleClobberTemp", PASS_TEMPS,
      {
         { IROP_Add, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Mov, MIPS_REG_S0, MIPS_REG_A0, 0, 0 },
         { IROP_Mov, MIPS_REG_S0, MIPS_REG_A1, 0, 0 },
         END
      },
      {
         { IROP_Add, MIPS_REG_S0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Mov, MIPS_REG_A0, MIPS_REG_S0, 0, 0 },
         { IROP_Mov, MIPS_REG_S0, MIPS_REG_A1, 0, 0 },
         END
      }
   },
   {
      "SimplePropagateConstants", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0x12340000 },
         { IROP_OrConst, MIPS_REG_A0, MIPS_REG_A0, 0, 0x00005678 },
         { IROP_AddConst, MIPS_REG_A1, MIPS_REG_A0, 0, 0 },
         { IROP_AddConst, MIPS_REG_A2, MIPS_REG_A0, 0, 0x00001111 },
         END
      },
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0x12345678 },
         { IROP_SetConst, MIPS_REG_A1, 0, 0, 0x12345678 },
         { IROP_SetConst, MIPS_REG_A2, 0, 0, 0x12346789 },
         END
      }
   },
   /* Needed for PurgeTemps optimizations to work. */
   {
      "OrToMov", PASS_CONSTANTS,
      {
         { IROP_Sub, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Or, MIPS_REG_S0, MIPS_REG_A0, MIPS_REG_ZERO, 0 },
         { IROP_Add, MIPS_REG_S1, MIPS_REG_A0, MIPS_REG_ZERO, 0 },
         { IROP_OrConst, MIPS_REG_S2, MIPS_REG_A0, 0, 0 },
         { IROP_AddConst, MIPS_REG_S3, MIPS_REG_A0, 0, 0 },
         END
      },
      {
         { IROP_Sub, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_Mov, MIPS_REG_S0, MIPS_REG_A0, 0, 0 },
         { IROP_Mov, MIPS_REG_S1, MIPS_REG_A0, 0, 0 },
         { IROP_Mov, MIPS_REG_S2, MIPS_REG_A0, 0, 0 },
         { IROP_Mov, MIPS_REG_S3, MIPS_REG_A0, 0, 0 },
         END
      }
   },
   /* The FNeg reads the temp and overwrites it, so the FAdd must see the negation. */
   {
      "PurgeTempsFPRRewrittenInPlace", PASS_TEMPS,
      {
         { IROP_FMov, IRVTEMP_PFX_S, 5, 0, 0 },
         { IROP_FNeg, IRVTEMP_PFX_S, IRVTEMP_PFX_S, 0, 0 },
         { IROP_FAdd, 0, IRVTEMP_PFX_S, 1, 0 },
         END
      },
      {
         { IROP_FNeg, IRVTEMP_PFX_S, 5, 0, 0 },
         { IROP_FAdd, 0, IRVTEMP_PFX_S, 1, 0 },
         END
      }
   },
   {
      "PurgeTempsFPRReadTwice", PASS_TEMPS,
      {
         { IROP_FMov, IRVTEMP_PFX_S, 5, 0, 0 },
         { IROP_FMul, 0, IRVTEMP_PFX_S, IRVTEMP_PFX_S, 0 },
         END
      },
      {
         { IROP_FMul, 0, 5, 5, 0 },
         END
      }
   },
   /* The FPR temp has the same number as IRTEMP_0, which is the address here. */
   {
      "PurgeTempsFPRStoreSrc3", PASS_TEMPS,
      {
         { IROP_FMov, IRVTEMP_PFX_S, 5, 0, 0 },
         { IROP_StoreFloat, IRVTEMP_PFX_S, IRTEMP_0, 0, 0x10 },
         END
      },
      {
         { IROP_StoreFloat, 5, IRTEMP_0, 0, 0x10 },
         END
      }
   },
   /* The FMov writes lane 1 of the temp between its write and the Vec4Mov. */
   {
      "PurgeTempsVec4LaneWrite", PASS_TEMPS,
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_FMov, IRVTEMP_0 + 1, 20, 0, 0 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      },
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_FMov, IRVTEMP_0 + 1, 20, 0, 0 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      }
   },
   /* The Vec4Scale reads 48 before the Vec4Mov writes it. */
   {
      "PurgeTempsVec4ScaleRead", PASS_TEMPS,
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_Vec4Scale, 40, 48, 1, 0 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      },
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_Vec4Scale, 40, 48, 1, 0 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      }
   },
   /* Writing 48 before the exit would change it on the path that exits. */
   {
      "PurgeTempsSwapAcrossExit", PASS_TEMPS,
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_ExitToConstIfEq, 0, MIPS_REG_A0, MIPS_REG_A1, 0x08804000 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      },
      {
         { IROP_Vec4Add, IRVTEMP_0, 32, 36, 0 },
         { IROP_ExitToConstIfEq, 0, MIPS_REG_A0, MIPS_REG_A1, 0x08804000 },
         { IROP_Vec4Mov, 48, IRVTEMP_0, 0, 0 },
         END
      }
   },
   /* sc stores and ll sets LLBIT, so neither goes away when the reg is overwritten. */
   {
      "PurgeTempsKeepsLLSC", PASS_TEMPS,
      {
         { IROP_Load32Linked, MIPS_REG_V1, MIPS_REG_A0, 0, 0 },
         { IROP_SetConst, MIPS_REG_V1, 0, 0, 1 },
         { IROP_Store32Conditional, MIPS_REG_V0, MIPS_REG_A0, 0, 0 },
         { IROP_SetConst, MIPS_REG_V0, 0, 0, 1 },
         END
      },
      {
         { IROP_Load32Linked, MIPS_REG_V1, MIPS_REG_A0, 0, 0 },
         { IROP_SetConst, MIPS_REG_V1, 0, 0, 1 },
         { IROP_Store32Conditional, MIPS_REG_V0, MIPS_REG_A0, 0, 0 },
         { IROP_SetConst, MIPS_REG_V0, 0, 0, 1 },
         END
      }
   },
   {
      "CombineLoadLeftRight", PASS_HALVES,
      {
         { IROP_Load32Left, MIPS_REG_A0, MIPS_REG_A1, 0, 3 },
         { IROP_Load32Right, MIPS_REG_A0, MIPS_REG_A1, 0, 0 },
         END
      },
      {
         { IROP_Load32, MIPS_REG_A0, MIPS_REG_A1, 0, 0 },
         END
      }
   },
   /* The lwl changes a0, so the lwr reads from a different address. */
   {
      "NoCombineLoadLeftRightIntoBase", PASS_HALVES,
      {
         { IROP_Load32Left, MIPS_REG_A0, MIPS_REG_A0, 0, 3 },
         { IROP_Load32Right, MIPS_REG_A0, MIPS_REG_A0, 0, 0 },
         END
      },
      {
         { IROP_Load32Left, MIPS_REG_A0, MIPS_REG_A0, 0, 3 },
         { IROP_Load32Right, MIPS_REG_A0, MIPS_REG_A0, 0, 0 },
         END
      }
   },
   /* The sp accesses share one validation, but not across something that may change sp. */
   {
      "ValidateSPAcrossInterpret", PASS_VALIDATE,
      {
         { IROP_Load32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_Interpret, 0, 0, 0, 0 },
         { IROP_Load32, MIPS_REG_A1, MIPS_REG_SP, 0, 8 },
         END
      },
      {
         { IROP_ValidateAddress32, 0, MIPS_REG_SP, 0, 0 },
         { IROP_Load32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_Interpret, 0, 0, 0, 0 },
         { IROP_ValidateAddress32, 0, MIPS_REG_SP, 0, 8 },
         { IROP_Load32, MIPS_REG_A1, MIPS_REG_SP, 0, 8 },
         END
      }
   },
   {
      "PropagateConstantsPastFSat", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0x100 },
         { IROP_FSat0_1, 1, 1, 0, 0 },
         { IROP_Add, MIPS_REG_A1, MIPS_REG_A0, MIPS_REG_A0, 0 },
         END
      },
      {
         { IROP_FSat0_1, 1, 1, 0, 0 },
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0x100 },
         { IROP_SetConst, MIPS_REG_A1, 0, 0, 0x200 },
         END
      }
   },
   /* lui v0, hi; lw v0, lo(v0) */
   {
      "PropagateConstantsLoadIntoBase", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_V0, 0, 0, 0x08810000 },
         { IROP_Load32, MIPS_REG_V0, MIPS_REG_V0, 0, 0x20 },
         END
      },
      {
         { IROP_Load32, MIPS_REG_V0, MIPS_REG_ZERO, 0, 0x08810020 },
         END
      }
   },
   /* The store writes a0 out, and it stays known. */
   {
      "PropagateConstantsPastStore", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_AddConst, MIPS_REG_A1, MIPS_REG_A0, 0, 0x20 },
         END
      },
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_SetConst, MIPS_REG_A1, 0, 0, 0x25 },
         END
      }
   },
   {
      "PropagateConstantsPastCondExit", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_ExitToConstIfEq, 0, MIPS_REG_A1, MIPS_REG_A2, 0x08804000 },
         { IROP_AddConst, MIPS_REG_A3, MIPS_REG_A0, 0, 1 },
         END
      },
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_ExitToConstIfEq, 0, MIPS_REG_A1, MIPS_REG_A2, 0x08804000 },
         { IROP_SetConst, MIPS_REG_A3, 0, 0, 6 },
         END
      }
   },
   /* Each of these may change a0 after reading it. */
   {
      "PropagateConstantsReadThenWritten", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_MovZ, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_AddConst, MIPS_REG_T0, MIPS_REG_A0, 0, 1 },
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Store32Conditional, MIPS_REG_A0, MIPS_REG_A1, 0, 0 },
         { IROP_AddConst, MIPS_REG_T1, MIPS_REG_A0, 0, 1 },
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Load32Left, MIPS_REG_A0, MIPS_REG_A1, 0, 3 },
         { IROP_AddConst, MIPS_REG_T2, MIPS_REG_A0, 0, 1 },
         END
      },
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_MovZ, MIPS_REG_A0, MIPS_REG_A1, MIPS_REG_A2, 0 },
         { IROP_AddConst, MIPS_REG_T0, MIPS_REG_A0, 0, 1 },
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Store32Conditional, MIPS_REG_A0, MIPS_REG_A1, 0, 0 },
         { IROP_AddConst, MIPS_REG_T1, MIPS_REG_A0, 0, 1 },
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 5 },
         { IROP_Load32Left, MIPS_REG_A0, MIPS_REG_A1, 0, 3 },
         { IROP_AddConst, MIPS_REG_T2, MIPS_REG_A0, 0, 1 },
         END
      }
   },
   /* The exit is always taken, so nothing after it runs. */
   {
      "PropagateConstantsTakenExit", PASS_CONSTANTS,
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0 },
         { IROP_ExitToConstIfEq, 0, MIPS_REG_A0, MIPS_REG_ZERO, 0x08804000 },
         { IROP_Downcount, 0, 0, 0, 4 },
         { IROP_ExitToConst, 0, 0, 0, 0x08804100 },
         END
      },
      {
         { IROP_SetConst, MIPS_REG_A0, 0, 0, 0 },
         { IROP_ExitToConst, 0, 0, 0, 0x08804000 },
         END
      }
   },
   {
      "ForwardStoresToLoads", PASS_LOADS,
      {
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0x10 },
         { IROP_Add, MIPS_REG_T0, MIPS_REG_T1, MIPS_REG_T2, 0 },
         { IROP_Load32, MIPS_REG_A1, MIPS_REG_SP, 0, 0x10 },
         { IROP_StoreFloat, 1, MIPS_REG_SP, 0, 0x20 },
         { IROP_LoadFloat, 2, MIPS_REG_SP, 0, 0x20 },
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0x30 },
         { IROP_LoadFloat, 3, MIPS_REG_SP, 0, 0x30 },
         { IROP_Store8, MIPS_REG_A2, MIPS_REG_SP, 0, 0x40 },
         { IROP_Load8Ext, MIPS_REG_A3, MIPS_REG_SP, 0, 0x40 },
         { IROP_StoreVec4, 32, MIPS_REG_SP, 0, 0x50 },
         { IROP_LoadVec4, 36, MIPS_REG_SP, 0, 0x50 },
         { IROP_Load32, MIPS_REG_T3, MIPS_REG_GP, 0, 0x100 },
         { IROP_Load32, MIPS_REG_T4, MIPS_REG_GP, 0, 0x100 },
         /* Disjoint on the same base, so the first is still known. */
         { IROP_Store32, MIPS_REG_S0, MIPS_REG_S1, 0, 0x20 },
         { IROP_Store32, MIPS_REG_S2, MIPS_REG_S1, 0, 0x24 },
         { IROP_Load32, MIPS_REG_S3, MIPS_REG_S1, 0, 0x20 },
         /* Already in the reg. */
         { IROP_Load32, MIPS_REG_S2, MIPS_REG_S1, 0, 0x24 },
         END
      },
      {
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0x10 },
         { IROP_Add, MIPS_REG_T0, MIPS_REG_T1, MIPS_REG_T2, 0 },
         { IROP_Mov, MIPS_REG_A1, MIPS_REG_A0, 0, 0 },
         { IROP_StoreFloat, 1, MIPS_REG_SP, 0, 0x20 },
         { IROP_FMov, 2, 1, 0, 0 },
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0x30 },
         { IROP_FMovFromGPR, 3, MIPS_REG_A0, 0, 0 },
         { IROP_Store8, MIPS_REG_A2, MIPS_REG_SP, 0, 0x40 },
         { IROP_Ext8to32, MIPS_REG_A3, MIPS_REG_A2, 0, 0 },
         { IROP_StoreVec4, 32, MIPS_REG_SP, 0, 0x50 },
         { IROP_Vec4Mov, 36, 32, 0, 0 },
         { IROP_Load32, MIPS_REG_T3, MIPS_REG_GP, 0, 0x100 },
         { IROP_Mov, MIPS_REG_T4, MIPS_REG_T3, 0, 0 },
         { IROP_Store32, MIPS_REG_S0, MIPS_REG_S1, 0, 0x20 },
         { IROP_Store32, MIPS_REG_S2, MIPS_REG_S1, 0, 0x24 },
         { IROP_Mov, MIPS_REG_S3, MIPS_REG_S0, 0, 0 },
         END
      }
   },
   {
      "NoForwardStoresToLoads", PASS_LOADS,
      {
         /* A store through another base may alias. */
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_Store32, MIPS_REG_A1, MIPS_REG_A2, 0, 0 },
         { IROP_Load32, MIPS_REG_A3, MIPS_REG_SP, 0, 0 },
         /* The value reg changed. */
         { IROP_Store32, MIPS_REG_T0, MIPS_REG_SP, 0, 4 },
         { IROP_AddConst, MIPS_REG_T0, MIPS_REG_T0, 0, 1 },
         { IROP_Load32, MIPS_REG_T1, MIPS_REG_SP, 0, 4 },
         /* An overlapping narrow store. */
         { IROP_Store32, MIPS_REG_T2, MIPS_REG_SP, 0, 0x10 },
         { IROP_Store16, MIPS_REG_T3, MIPS_REG_SP, 0, 0x12 },
         { IROP_Load32, MIPS_REG_T4, MIPS_REG_SP, 0, 0x10 },
         /* The Interpret may do anything. */
         { IROP_Store32, MIPS_REG_S0, MIPS_REG_SP, 0, 0x20 },
         { IROP_Interpret, 0, 0, 0, 0 },
         { IROP_Load32, MIPS_REG_S1, MIPS_REG_SP, 0, 0x20 },
         /* Not RAM, so maybe a hardware register. */
         { IROP_Store32, MIPS_REG_S2, MIPS_REG_ZERO, 0, 0xBC100000 },
         { IROP_Load32, MIPS_REG_S3, MIPS_REG_ZERO, 0, 0xBC100000 },
         /* The base reg changed. */
         { IROP_Store32, MIPS_REG_S4, MIPS_REG_SP, 0, 0x30 },
         { IROP_AddConst, MIPS_REG_SP, MIPS_REG_SP, 0, 0xFFFFFFF0 },
         { IROP_Load32, MIPS_REG_S5, MIPS_REG_SP, 0, 0x30 },
         END
      },
      {
         { IROP_Store32, MIPS_REG_A0, MIPS_REG_SP, 0, 0 },
         { IROP_Store32, MIPS_REG_A1, MIPS_REG_A2, 0, 0 },
         { IROP_Load32, MIPS_REG_A3, MIPS_REG_SP, 0, 0 },
         { IROP_Store32, MIPS_REG_T0, MIPS_REG_SP, 0, 4 },
         { IROP_AddConst, MIPS_REG_T0, MIPS_REG_T0, 0, 1 },
         { IROP_Load32, MIPS_REG_T1, MIPS_REG_SP, 0, 4 },
         { IROP_Store32, MIPS_REG_T2, MIPS_REG_SP, 0, 0x10 },
         { IROP_Store16, MIPS_REG_T3, MIPS_REG_SP, 0, 0x12 },
         { IROP_Load32, MIPS_REG_T4, MIPS_REG_SP, 0, 0x10 },
         { IROP_Store32, MIPS_REG_S0, MIPS_REG_SP, 0, 0x20 },
         { IROP_Interpret, 0, 0, 0, 0 },
         { IROP_Load32, MIPS_REG_S1, MIPS_REG_SP, 0, 0x20 },
         { IROP_Store32, MIPS_REG_S2, MIPS_REG_ZERO, 0, 0xBC100000 },
         { IROP_Load32, MIPS_REG_S3, MIPS_REG_ZERO, 0, 0xBC100000 },
         { IROP_Store32, MIPS_REG_S4, MIPS_REG_SP, 0, 0x30 },
         { IROP_AddConst, MIPS_REG_SP, MIPS_REG_SP, 0, 0xFFFFFFF0 },
         { IROP_Load32, MIPS_REG_S5, MIPS_REG_SP, 0, 0x30 },
         END
      }
   },
   {
      "InterpreterExitElse", PASS_INTERPRETER,
      {
         { IROP_ExitToConstIfLtZ, 0, MIPS_REG_A0, 0, 0x08804000 },
         { IROP_ExitToConst, 0, 0, 0, 0x08804100 },
         END
      },
      {
         { IROP_Downcount, 0, 0, 0, 0 },
         { IROP_OptExitToConstIfLtZElse, 0, MIPS_REG_A0, 0, 0x08804000 },
         { IROP_ExitToConst, 0, 0, 0, 0x08804100 },
         END
      }
   }
};

static void print_code(const char *title, const IRInst *inst, int count)
{
   printf("%s\n", title);
   for (; count > 0 && inst->op != IROP_Bad; count--, inst++)
      printf("   %s %d, %d, %d, %08x\n", ir_meta[inst->op].name, inst->dest, inst->src1, inst->src2, inst->constant);
}

/* In what they use. */
static bool same_inst(const IRInst *a, const IRInst *b)
{
   const char *types = ir_meta[a->op].types;

   if (a->op != b->op)
      return false;
   return (!types[0] || types[0] == '_' || types[0] == 'C' || a->dest == b->dest) && (!types[0] || !types[1] || types[1] == 'C' || a->src1 == b->src1)
      && (!types[0] || !types[1] || !types[2] || types[2] == 'C' || a->src2 == b->src2) && (!strchr(types, 'C') || a->constant == b->constant);
}

static void test_passes(void)
{
   size_t i;

   for (i = 0; i < sizeof(tests) / sizeof(*tests); i++)
   {
      ir_code_t in, out, *result = &in;
      IROptions opts;
      const IRInst *inst;
      int j;
      bool good = true;

      memset(&in, 0, sizeof(in));
      memset(&out, 0, sizeof(out));
      memset(&opts, 0, sizeof(opts));
      opts.unalignedLoadStore    = true;
      opts.optimizeForInterpreter = true;
      for (inst = tests[i].input; inst->op != IROP_Bad; inst++)
         ir_write_inst(&in, *inst);
      switch (tests[i].pass)
      {
         case PASS_VALIDATE:
            ir_apply_memory_validation(&in, &out);
            result = &out;
            break;
         case PASS_HALVES:
            ir_remove_load_store_left_right(&in, &out, &opts);
            result = &out;
            break;
         case PASS_CONSTANTS:
            ir_propagate_constants(&in, &out);
            result = &out;
            break;
         case PASS_TEMPS: ir_purge_temps(&in); break;
         case PASS_LOADS: ir_optimize_loads_after_stores(&in); break;
         default: ir_optimize_for_interpreter(&in); break;
      }
      for (j = 0; tests[i].expected[j].op != IROP_Bad; j++)
         good = good && j < result->count && same_inst(&tests[i].expected[j], &result->inst[j]);
      if (!good || j != result->count)
      {
         printf("irtest: %s\n", tests[i].name);
         print_code("expected", tests[i].expected, j);
         print_code("got", result->inst, result->count);
         failures++;
      }
      ir_code_free(&in);
      ir_code_free(&out);
   }
}

#define CODE  RAM
#define DATA  0x08900000
#define STOP  0x08800800
#define COUNT 12

/* What an assembler makes. Others have results too, but the jits don't get them right. */
static bool good_encoding(u32 op)
{
   const int n = GetNumVectorElements(GetVecSize(op));

   if (op >> 26 == 0)
   {
      const int rs = (op >> 21) & 31, sa = (op >> 6) & 31;

      switch (op & 63)
      {
         case 0: case 3: return rs == 0;
         case 2: return rs <= 1;
         case 4: case 7: return sa == 0;
         case 6: return sa <= 1;
         default: return true;
      }
   }
   switch (mips_op_compile(op))
   {
      case COMPILE_VDot: case COMPILE_VScl: case COMPILE_VHdp: case COMPILE_VRot: case COMPILE_Vhoriz: return n >= 2;
      case COMPILE_VCrs: return n == 3;
      case COMPILE_VCrossQuat: return n >= 3;
      case COMPILE_VDet: return n == 2;
      case COMPILE_VIdt: case COMPILE_Vbfy: return n == 2 || n == 4;
      case COMPILE_Vcmov: return (op & 0x70000) != 0x70000;
      case COMPILE_Vx2i: return op & 0x20000 ? n <= 2 : n == 1;
      case COMPILE_Vi2x: return op & 0x20000 ? n == 2 || n == 4 : n == 4;
      case COMPILE_Vh2f: return n <= 2;
      case COMPILE_ColorConv: return n == 4;
      default: return true;
   }
}

/* A sum of nothing but -0 is 0 for the interpreter and -0 for the others, and it multiplies infinities by the 0
 * of an element that isn't there. */
static bool adds_up(u32 op)
{
   switch (mips_op_compile(op))
   {
      case COMPILE_VDot: case COMPILE_VHdp: case COMPILE_Vhoriz: case COMPILE_VDet: case COMPILE_VCrossQuat:
      case COMPILE_Vmmul: case COMPILE_Vtfm:
         return true;
      default:
         return false;
   }
}

static bool has_zero_or_nan(const MIPSState *mips)
{
   int i;

   for (i = 0; i < 128; i++)
   {
      if (!(mips->vi[i] & 0x7FFFFFFF) || (mips->vi[i] & 0x7F800000) == 0x7F800000)
         return true;
   }
   return false;
}

static bool can_test(u32 op)
{
   const u64 flags = mips_op_flags(op);

   /* The core's own, those that go elsewhere, and what isn't of the CPU alone */
   if (MIPS_IS_EMUHACK(op) || !mips_op_function(op) || (flags & (DELAYSLOT | BAD_INSTRUCTION)) || op >> 26 == 0x2F || mips_is_syscall(op))
      return false;
   if ((op & 0xFC00003F) == 13 || op >> 26 == 63 || mips_op_compile(op) == COMPILE_NONE)
      return false;
   /* mfc0 and mtc0: those registers would still be what the interpreter made of them. */
   if (op >> 26 == 16 && ((op >> 21) & 31) != 10 && ((op >> 21) & 31) != 14)
      return false;
   /* mfic and mtic, the same with whether there are interrupts */
   if (op >> 26 == 28 && ((op & 63) == 36 || (op & 63) == 38))
      return false;
   if (!good_encoding(op))
      return false;
   /* ctc1: the rounding mode is another test's. vrnds sets the state of the random numbers, vrnd changes it. */
   return (op & 0xFFE00000) != 0x44C00000;
}

/* Those that read or write memory do so from gp, near by and aligned where they have to be. */
static u32 random_op(void)
{
   u32 op;

   do
      op = next_random();
   while (!can_test(op));
   if (mips_op_flags(op) & (IN_MEM | OUT_MEM))
   {
      const u32 what = op >> 26;
      u32 keep = 0x7F0;

      if (what == 32 || what == 34 || what == 36 || what == 38 || what == 40 || what == 42 || what == 46)
         keep = 0x7FF;
      else if (what >= 50 && what != 56 && what != 57)
         keep = 0x7F3;
      op = (op & 0xFC1F0000) | (MIPS_REG_GP << 21) | (op & keep);
   }
   return op;
}

static void random_registers(MIPSState *mips, bool zeros)
{
   static const u32 special[] = { 0, 0x80000000, 0x3F800000, 0xBF800000, 0x3F000000, 1, 0x4F000000 };
   int i;

   mips_reset(CPU_CORE_INTERPRETER);
   for (i = 1; i < 32; i++)
      mips->r[i] = DATA + (next_random() & 0x7FFF0);
   for (i = 0; i < 32 + 128; i++)
   {
      const u32 r = next_random();
      const u32 value = r & 3 ? 0x3C000000 + (next_random() & 0x87FFFFFF) : special[zeros ? (r >> 2) % 7 : 2 + (r >> 2) % 5];

      if (i < 32)
         mips->fi[i] = value;
      else
         mips->vi[i - 32] = value;
   }
   mips->hi = next_random();
   mips->lo = next_random();
   mips->fpcond = next_random() & 1;
   mips->vfpuCtrl[VFPU_CTRL_CC] = next_random() & 0x3F;
   mips->pc = CODE;
   mips->r[MIPS_REG_GP] = DATA;
   mips->r[MIPS_REG_RA] = STOP;
}

/* NaNs may be other ones. */
static bool same_float(u32 a, u32 b)
{
   return a == b || ((a & 0x7FFFFFFF) > 0x7F800000 && (b & 0x7FFFFFFF) > 0x7F800000);
}

static bool same_state(const MIPSState *a, const MIPSState *b)
{
   int i;

   for (i = 0; i < 32; i++)
   {
      if (a->r[i] != b->r[i] || !same_float(a->fi[i], b->fi[i]))
         return false;
   }
   for (i = 0; i < 128; i++)
   {
      if (!same_float(a->vi[i], b->vi[i]))
         return false;
   }
   for (i = 0; i < 16; i++)
   {
      if (a->vfpuCtrl[i] != b->vfpuCtrl[i])
         return false;
   }
   return a->hi == b->hi && a->lo == b->lo && a->fpcond == b->fpcond && a->fcr31 == b->fcr31;
}

#define DATA_SIZE 0x810

/* Random code by the interpreter and by the IR, both as it is for the IR's interpreter and as it is for a jit */
static void test_code(void)
{
   static MIPSState start, want;
   static u8 before[DATA_SIZE], wanted[DATA_SIZE];
   u8 *data = GetPointerWriteUnchecked(DATA);
   int i, j, mode, bad = 0;

   for (i = 0; i < DATA_SIZE; i += 4)
      WriteUnchecked_U32(0x3C000000 + (next_random() & 0x87FFFFFF), DATA + i);
   for (i = 0; i < 60000 && bad < 10; i++)
   {
      u32 ops[COUNT];
      const int count = 1 + i % COUNT;

      random_registers(&mipsr4k, (i & 4) != 0);
      start = mipsr4k;
      memcpy(before, data, DATA_SIZE);
      for (j = 0; j < count; )
      {
         want = mipsr4k;
         memcpy(wanted, data, DATA_SIZE);
         ops[j] = random_op();
         mips_interpret(&mipsr4k, ops[j]);
         /* Only the interpreter has a prefix's write mask for lv.q too, and the flag of a division by 0. */
         if (mipsr4k.r[MIPS_REG_GP] != DATA || mipsr4k.r[MIPS_REG_RA] != STOP || mipsr4k.fcr31 != want.fcr31 || (adds_up(ops[j]) && has_zero_or_nan(&mipsr4k)) || (ops[j] >> 26 == 0x36 && want.vfpuCtrl[VFPU_CTRL_DPREFIX] & 0xF00))
         {
            mipsr4k = want;
            memcpy(data, wanted, DATA_SIZE);
         }
         else
            j++;
      }
      want = mipsr4k;
      memcpy(wanted, data, DATA_SIZE);

      for (j = 0; j < count; j++)
         WriteUnchecked_U32(ops[j], CODE + j * 4);
      WriteUnchecked_U32(MIPS_MAKE_JR_RA(), CODE + count * 4);
      WriteUnchecked_U32(0, CODE + count * 4 + 4);
      for (mode = 0; mode < 2; mode++)
      {
         IROptions opts;
         const ir_code_t *code;
         u32 size;

         memset(&opts, 0, sizeof(opts));
         opts.unalignedLoadStore     = true;
         opts.unalignedLoadStoreVec4 = (i & 1) != 0;
         opts.preferVec4             = mode == 1;
         opts.preferVec4Dot          = mode == 1 && (i & 2);
         opts.optimizeForInterpreter = mode == 0;
         ir_frontend_init(true, &opts);
         do
            code = ir_compile(CODE, &size);
         while (js_wrong_assumptions(&ir_js, CODE));
         mipsr4k = start;
         memcpy(data, before, DATA_SIZE);
         CHECK(size == (u32)count * 4 + 8);
         if (IRInterpret(&mipsr4k, code->inst) != STOP || !same_state(&mipsr4k, &want) || memcmp(data, wanted, DATA_SIZE))
         {
            printf("irtest: other results of");
            for (j = 0; j < count; j++)
               printf(" %08x", ops[j]);
            printf(" as %s\n", mode ? "for a jit" : "for the interpreter");
            for (j = 0; j < 32; j++)
            {
               if (mipsr4k.r[j] != want.r[j])
                  printf("   r%d %08x, not %08x\n", j, mipsr4k.r[j], want.r[j]);
            }
            for (j = 0; j < 32; j++)
            {
               if (!same_float(mipsr4k.fi[j], want.fi[j]))
                  printf("   f%d %08x, not %08x\n", j, mipsr4k.fi[j], want.fi[j]);
            }
            for (j = 0; j < 128; j++)
            {
               if (!same_float(mipsr4k.vi[voffset[j]], want.vi[voffset[j]]))
                  printf("   v%d %08x, not %08x\n", j, mipsr4k.vi[voffset[j]], want.vi[voffset[j]]);
            }
            for (j = 0; j < 16; j++)
            {
               if (mipsr4k.vfpuCtrl[j] != want.vfpuCtrl[j])
                  printf("   ctrl%d %08x, not %08x\n", j, mipsr4k.vfpuCtrl[j], want.vfpuCtrl[j]);
            }
            if (memcmp(data, wanted, DATA_SIZE))
               printf("   memory\n");
            printf("   hi %08x lo %08x cond %x fcr31 %x, not %08x %08x %x %x\n", mipsr4k.hi, mipsr4k.lo, mipsr4k.fpcond, mipsr4k.fcr31, want.hi, want.lo, want.fpcond, want.fcr31);
            if (count <= 2)
               print_code("   the IR", code->inst, code->count);
            bad++;
         }
      }
   }
   CHECK(!bad);
}

static void write_code(u32 at, u32 first, u32 to)
{
   WriteUnchecked_U32(first, at);
   WriteUnchecked_U32(MIPS_MAKE_J(to), at + 4);
   WriteUnchecked_U32(0, at + 8);
}

/* The IR's interpreter with code that changes, and what is in memory meanwhile */
static void test_blocks(void)
{
   const u32 first = MIPS_MAKE_ADDIU(MIPS_REG_A0, MIPS_REG_A0, 1);
   int i, n;

   mips_reset(CPU_CORE_IR_INTERPRETER);
   mipsr4k.r[MIPS_REG_A0] = 0;
   write_code(CODE, first, CODE + 0x3F8);
   WriteUnchecked_U32(12, STOP);
   for (n = 1; n <= 5; n++)
   {
      /* It goes over the end of a page. */
      write_code(CODE + 0x3F8, MIPS_MAKE_ADDIU(MIPS_REG_V0, MIPS_REG_ZERO, n), STOP);
      jit_invalidate(CODE + 0x400, 4);
      for (i = 0; i < 2; i++)
      {
         mipsr4k.pc = CODE;
         SET_CORE_STATE(CORE_RUNNING_CPU);
         jit_run();
      }
      CHECK(mipsr4k.r[MIPS_REG_V0] == (u32)n && mipsr4k.r[MIPS_REG_A0] == (u32)n * 2);
      CHECK(MIPS_IS_EMUHACK(ReadUnchecked_U32(CODE)) && mips_instruction_at(CODE, true) == first);
   }
   /* The blocks were CODE, STOP, and the others: of those only the last is left. */
   CHECK(ir_block_at(CODE) == 0 && ir_block_at(CODE + 0x3F8) == ir_blocks_count() - 1);

   /* All of them are there again after they were out of memory, but not where that has changed. */
   jit_take_out_blocks();
   CHECK(ReadUnchecked_U32(CODE) == first && ReadUnchecked_U32(STOP) == 12);
   WriteUnchecked_U32(0, STOP);
   jit_put_back_blocks();
   CHECK(MIPS_IS_EMUHACK(ReadUnchecked_U32(CODE)) && ReadUnchecked_U32(STOP) == 0);
   jit_clear();
   CHECK(ReadUnchecked_U32(CODE) == first && ir_blocks_count() == 0);

   /* A long way without a branch is several blocks. */
   memset(GetPointerWriteUnchecked(CODE), 0, 0x50000);
   write_code(CODE + 0x50000, first, STOP + 0x50000);
   WriteUnchecked_U32(12, STOP + 0x50000);
   mipsr4k.pc             = CODE;
   mipsr4k.r[MIPS_REG_A0] = 0;
   SET_CORE_STATE(CORE_RUNNING_CPU);
   jit_run();
   CHECK(mipsr4k.r[MIPS_REG_A0] == 1 && ir_blocks_count() == 8);
   mips_reset(CPU_CORE_INTERPRETER);
}

/* Against a list of all of them */
static void test_pages(void)
{
   enum { BLOCKS = 5000 };
   static struct { u32 start, size; bool there, found; } blocks[BLOCKS];
   block_pages_t pages;
   int i, j, bad = 0;

   memset(&pages, 0, sizeof(pages));
   for (i = 0; i < BLOCKS; i++)
   {
      blocks[i].start = 0x08000000 + (next_random() & 0x3FFFC);
      blocks[i].size  = 4 + (next_random() & (i % 100 ? 0xFC : 0xFFFC));
      blocks[i].there = block_pages_add(&pages, i, blocks[i].start, blocks[i].size);
      CHECK(blocks[i].there);
   }
   for (i = 0; i < 2000; i++)
   {
      const u32 start = 0x08000000 + (next_random() & 0x4FFFF);
      const u32 size  = next_random() & (i % 50 ? 0xFFF : 0x7FFFFFF);
      block_finder_t finder;

      for (j = 0; j < BLOCKS; j++)
         blocks[j].found = false;
      /* The kernel's addresses are of the same memory. */
      block_pages_find(&pages, &finder, start | (i & 1 ? 0x80000000 : 0x40000000), size);
      while ((j = block_pages_next(&pages, &finder)) != -1)
      {
         bad += blocks[j].found || !blocks[j].there;
         blocks[j].found = true;
         if (!(i % 4) && !(j % 16))
         {
            block_pages_remove(&pages, j);
            blocks[j].there = false;
            blocks[j].found = false;
            bad += blocks[j].start >= start + size || blocks[j].start + blocks[j].size <= start;
         }
      }
      for (j = 0; j < BLOCKS; j++)
         bad += !blocks[j].found && blocks[j].there && blocks[j].start < start + size && blocks[j].start + blocks[j].size > start;
      j = block_pages_at(&pages, start & ~3);
      bad += j != -1 && (blocks[j].start != (start & ~3) || !blocks[j].there);
   }
   block_pages_free(&pages);
   CHECK(!bad);
}

/* The blocks of a jit that has code of its own: here none is run, only linked. */
static u8 jit_code[4096];
static int links[256], unlinked;

static void link_exit(void *jit, u8 *exit, const u8 *entry) { (void)jit; links[exit - jit_code] = (int)(entry - jit_code); }
static void unlink_entry(void *jit, const u8 *entry, u32 address) { (void)jit; (void)entry; (void)address; unlinked++; }

static JitBlock *make_block(int n, u32 address, u32 to)
{
   JitBlock *block = jit_block_add(address);

   block->checkedEntry   = jit_code + n * 16;
   block->normalEntry    = jit_code + n * 16 + 4;
   block->codeSize       = 8;
   block->originalSize   = 8;
   block->exitAddress[0] = to;
   block->exitPtrs[0]    = jit_code + n;
   jit_block_finish(block, true);
   return block;
}

static void test_jit_blocks(void)
{
   int i, replaced[2];

   CHECK(jit_blocks_init(NULL, jit_code, link_exit, unlink_entry));
   for (i = 0; i < 32; i++)
      WriteUnchecked_U32(0x24000000 + i, CODE + i * 4);
   /* Two that go to the third, one of them before it is there, and that to itself */
   make_block(1, CODE, CODE + 64);
   CHECK(!links[1]);
   make_block(2, CODE + 64, CODE + 64);
   make_block(3, CODE + 32, CODE + 64);
   CHECK(links[1] == 32 && links[2] == 32 && links[3] == 32 && !unlinked);
   CHECK(jit_blocks_original_op(ReadUnchecked_U32(CODE + 64)) == 0x24000010 && jit_blocks_original_op(5) == 5);
   CHECK(jit_block_of_code(jit_code + 34) == jit_block_at(CODE + 64) && !jit_block_of_code(jit_code + 60));

   /* It changes: both are linked to the new one. */
   memset(links, 0, sizeof(links));
   jit_blocks_invalidate(CODE + 92, 4);
   CHECK(unlinked == 1 && !jit_block_at(CODE + 64) && ReadUnchecked_U32(CODE + 64) == 0x24000010);
   make_block(4, CODE + 64, 0xFFFFFFFF);
   CHECK(links[1] == 64 && links[3] == 64 && !links[2]);

   /* A load that changes the first one, and another that has the second replaced */
   jit_blocks_take_out();
   CHECK(ReadUnchecked_U32(CODE) == 0x24000000);
   jit_blocks_load_begin(NULL, 0);
   WriteUnchecked_U32(1, CODE + 4);
   jit_blocks_load_end(NULL, 0);
   CHECK(!jit_block_at(CODE) && jit_block_at(CODE + 32) && jit_block_at(CODE + 64) && unlinked == 2);
   replaced[0] = CODE + 40;
   replaced[1] = 0;
   jit_blocks_take_out();
   jit_blocks_load_begin(NULL, 0);
   jit_blocks_load_end(replaced, 2);
   CHECK(!jit_block_at(CODE + 32) && jit_block_at(CODE + 64) && unlinked == 3);

   jit_blocks_invalidate(0, 0x1FFFFFFF);
   CHECK(jit_block_at(CODE + 64));
   WriteUnchecked_U32(1, CODE + 68);
   jit_blocks_invalidate(0, 0x1FFFFFFF);
   CHECK(!jit_block_at(CODE + 64) && ReadUnchecked_U32(CODE + 64) == 0x24000010);
   jit_blocks_shutdown();
   CHECK(!jit_blocks_exist());
}

void jit_create_native(void) { }

int main(void)
{
   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false) || !mem_map_active())
      return 1;
   test_passes();
   test_pages();
   test_jit_blocks();
   test_code();
   ir_frontend_free();
   test_blocks();
   mips_shutdown();
   mem_map_shutdown();
   printf("irtest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
