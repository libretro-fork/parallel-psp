/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* An allocation the containers of Basis Universal cannot get is a failure to report, not an abort. It is C++, as they are. */

#include "ext/basis_universal/basisu_transcoder.h"
#include "unittest/UnitTest.h"

struct Big
{
	uint8_t bytes[1 << 20];
};

bool TestBasisVectorAllocFails(void)
{
	basisu::vector<uint32_t> small;
	basisu::vector<Big> v;

	v.resize(2);
	EXPECT_EQ_INT((int)v.size(), 2);
	/* Four thousand terabytes: no allocator hands this out. */
	EXPECT_FALSE(v.try_resize(0xF0000000u));
	EXPECT_EQ_INT((int)v.size(), 2);
	v.resize(0xF0000000u);
	EXPECT_EQ_INT((int)v.size(), 2);
	EXPECT_TRUE(v.try_resize(3));
	EXPECT_EQ_INT((int)v.size(), 3);

	EXPECT_TRUE(small.try_resize(16));
	small.push_back(7);
	EXPECT_EQ_INT((int)small.size(), 17);
	EXPECT_EQ_INT((int)small[16], 7);
	return true;
}
