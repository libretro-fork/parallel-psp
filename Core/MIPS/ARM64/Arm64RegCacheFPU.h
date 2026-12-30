/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */


/* The registers of the FPU and the VFPU in those of the CPU, one float in each. FPU registers are numbered 0 to 31,
 * those of the VFPU 32 to 159, and after them there are temporaries. Functions with a V take numbers of the VFPU,
 * that is without the 32. S0 to S3 are free for everyone. */

#ifndef CORE_MIPS_ARM64_ARM64REGCACHEFPU_H
#define CORE_MIPS_ARM64_ARM64REGCACHEFPU_H

#include "Core/MIPS/ARM64/Arm64RegCache.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

#ifdef __cplusplus
extern "C" {
#endif

/* At the start of a block */
void fpr_start(void);

/* These work as those of the integer registers do. */
ARM64Reg fpr_map(int preg, int flags);
void fpr_map_in_in(int rd, int rs);
void fpr_map_dirty_in(int rd, int rs, bool avoid_load);
void fpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load);
void fpr_map_V(int vreg, int flags);
void fpr_map_in_in_V(int vs, int vt);
void fpr_map_dirty_in_V(int vd, int vs, bool avoid_load);
void fpr_map_dirty_in_in_V(int vd, int vs, int vt, bool avoid_load);
/* To another register */
void fpr_load_V(ARM64Reg reg, int vreg);

/* They stay where they are until the locks are released, and then the temporaries are gone. */
void fpr_spill_lock_V(int vreg);
/* The registers of a vector, which are locked */
void fpr_map_lock_V(const u8 *vregs, VectorSize size, int flags);
/* A temporary, as a number of the VFPU. It has to be mapped with MAP_NOINIT. */
int fpr_temp_V(void);
void fpr_release_locks(void);

ARM64Reg fpr_R(int preg);
ARM64Reg fpr_V(int vreg);
bool fpr_is_mapped(int preg);
bool fpr_is_mapped_V(int vreg);

/* Memory has it afterwards. */
void fpr_flush_arm_reg(ARM64Reg reg);
void fpr_flush_all(void);
/* Only those a function doesn't leave alone */
void fpr_flush_before_call(void);

/* Where it is in the state */
int fpr_offset(int preg);
int fpr_offset_V(int vreg);

#ifdef __cplusplus
}
#endif

#endif
