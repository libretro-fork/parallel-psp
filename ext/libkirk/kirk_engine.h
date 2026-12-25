/*
	Draan proudly presents:

	With huge help from community:
	coyotebean, Davee, hitchhikr, kgsws, liquidzigong, Mathieulh, Proxima, SilverSpring

	******************** KIRK-ENGINE ********************
	An Open-Source implementation of KIRK (PSP crypto engine) algorithms and keys.
	Includes also additional routines for hash forging.

	********************

	This program is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <stddef.h>

#include <boolean.h>
#include <crypto/crypto.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Kirk return values */
#define KIRK_OPERATION_SUCCESS   0
#define KIRK_NOT_ENABLED         1
#define KIRK_INVALID_MODE        2
#define KIRK_HEADER_HASH_INVALID 3
#define KIRK_DATA_HASH_INVALID   4
#define KIRK_SIG_CHECK_INVALID   5
#define KIRK_NOT_INITIALIZED     0xC
#define KIRK_INVALID_OPERATION   0xD
#define KIRK_INVALID_SEED_CODE   0xE
#define KIRK_INVALID_SIZE        0xF
#define KIRK_DATA_SIZE_ZERO      0x10

/* The commands. The ones that aren't implemented are left out. */
#define KIRK_CMD_DECRYPT_PRIVATE      1
#define KIRK_CMD_ENCRYPT_IV_0         4
#define KIRK_CMD_ENCRYPT_IV_FUSE      5   /* fails */
#define KIRK_CMD_DECRYPT_IV_0         7
#define KIRK_CMD_DECRYPT_IV_FUSE      8   /* fails */
#define KIRK_CMD_PRIV_SIGN_CHECK      10
#define KIRK_CMD_SHA1_HASH            11
#define KIRK_CMD_ECDSA_GEN_KEYS       12
#define KIRK_CMD_ECDSA_MULTIPLY_POINT 13
#define KIRK_CMD_PRNG                 14
#define KIRK_CMD_ECDSA_SIGN           16
#define KIRK_CMD_ECDSA_VERIFY         17

/* "mode" in header */
#define KIRK_MODE_CMD1        1
#define KIRK_MODE_CMD2        2
#define KIRK_MODE_CMD3        3
#define KIRK_MODE_ENCRYPT_CBC 4
#define KIRK_MODE_DECRYPT_CBC 5

/* How many there are for KIRK_CMD_ENCRYPT_IV_0 and KIRK_CMD_DECRYPT_IV_0. */
#define KIRK_KEYS 0x80

/* In front of the data for KIRK_CMD_ENCRYPT_IV_0 and KIRK_CMD_DECRYPT_IV_0 */
typedef struct
{
	int mode;
	int unk_4;
	int unk_8;
	int keyseed;
	int data_size;
} KIRK_AES128CBC_HEADER;

/* In front of the data for KIRK_CMD_DECRYPT_PRIVATE and KIRK_CMD_PRIV_SIGN_CHECK */
typedef struct
{
	u8  AES_key[16];            /* 0 */
	/* With ecdsa_hash set, two signatures of 40 bytes are here instead. */
	u8  CMAC_key[16];           /* 10 */
	u8  CMAC_header_hash[16];   /* 20 */
	u8  CMAC_data_hash[16];     /* 30 */
	u8  unused[32];             /* 40 */
	u32 mode;                   /* 60 */
	u8  ecdsa_hash;             /* 64 */
	u8  unk3[11];               /* 65 */
	u32 data_size;              /* 70 */
	u32 data_offset;            /* 74 */
	u8  unk4[8];                /* 78 */
	u8  unk5[16];               /* 80 */
} KIRK_CMD1_HEADER;

typedef struct KirkState
{
	u32 fuse90;         /* This is to match FuseID HW at BC100090 and BC100094 */
	u32 fuse94;
	struct aes_ctx block_key;
	u8 random[20];      /* The last random number, which the next is made from */
} KirkState;

void kirk_init(KirkState *kirk);

/* With one of the numbered keys below KIRK_KEYS, and size rounded up to 16. out may be in, or start in
 * front of it. */
void kirk4(u8 *out, const u8 *in, size_t size, int key);
void kirk7(u8 *out, const u8 *in, size_t size, int key);
void kirk_key(struct aes_ctx *aes, int key);

/* sceUtilsBufferCopyWithRange is clearly intentionally confusingly named. */
int kirk_sceUtilsBufferCopyWithRange(KirkState *kirk, u8 *out, int out_size, u8 *in, int in_size, int cmd);
/* Whether the command would stay within so much memory, for what the header of in says. */
bool kirk_fits(int cmd, const u8 *in, size_t in_room, size_t out_room);

/* ec.c. Points are x and then y, and all numbers are big endian. */
typedef struct
{
	u8 n[21];    /* the order */
	u8 g[40];    /* the base point */
} kirk_curve_t;

bool ecdsa_verify(const kirk_curve_t *curve, const u8 *public_key, const u8 *hash, const u8 *r, const u8 *s);
void ecdsa_sign(const kirk_curve_t *curve, const u8 *private_key, const u8 *random, const u8 *hash, u8 *r, u8 *s);
void ec_make_keys(const kirk_curve_t *curve, const u8 *random, u8 *private_key, u8 *public_key);
void ec_multiply(const u8 *factor, const u8 *point, u8 *out);

#ifdef __cplusplus
}
#endif
