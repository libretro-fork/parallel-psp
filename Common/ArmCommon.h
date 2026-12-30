/* Copyright 2013 Dolphin Emulator Project
 * Licensed under GPLv2
 * Refer to the license.txt file included. */

#ifndef COMMON_ARMCOMMON_H
#define COMMON_ARMCOMMON_H

#include <retro_inline.h>

/* The conditions of 32-bit and 64-bit ARM */
typedef int CCFlags;
enum
{
	CC_EQ = 0,
	CC_NEQ,
	CC_CS, /* carry set */
	CC_CC, /* carry clear */
	CC_MI, /* negative */
	CC_PL,
	CC_VS, /* overflow */
	CC_VC,
	CC_HI, /* unsigned > */
	CC_LS, /* unsigned <= */
	CC_GE, /* signed */
	CC_LT,
	CC_GT,
	CC_LE,
	CC_AL, /* always */
	CC_HS = CC_CS, /* unsigned >= */
	CC_LO = CC_CC  /* unsigned < */
};

static INLINE CCFlags InvertCond(CCFlags cond) { return cond ^ 1; }

#endif
