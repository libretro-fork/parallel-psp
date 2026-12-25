#pragma once

#include "kirk_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* type 2 is for data that belongs to one PSP. Neither these nor the ciphers below can do that: it fails.
 * With type 3, the MAC itself is encrypted again. */
typedef struct
{
	int type;
	struct aes_ctx aes;
	struct aes_cmac_ctx cmac;
} MAC_KEY;

typedef struct
{
	int type;
	u32 seed;
	struct aes_ctx aes;
	u8 counter[16];
} CIPHER_KEY;

/* Part of save states */
typedef struct
{
	u8  vkey[16];   /* key to decrypt PGD header */
	u8  dkey[16];   /* key to decrypt PGD data */

	u32 open_flag;
	u32 key_index;
	u32 drm_type;
	u32 mac_type;
	u32 cipher_type;

	u32 data_size;
	u32 align_size;
	u32 block_size;
	u32 block_nr;
	u32 data_offset;
	u32 table_offset;

	u8  *block_buf;
	u32 current_block;
	u32 file_offset;
} PGD_DESC;

/* These return 0 or an error. A MAC_KEY has to stay where it was made. */
void sceDrmBBMacInit(MAC_KEY *mac, int type);
void sceDrmBBMacUpdate(MAC_KEY *mac, const u8 *data, int size);
/* version_key can be NULL. */
int sceDrmBBMacFinal(MAC_KEY *mac, u8 *out, const u8 *version_key);
/* Compares it to the expected one instead. */
int sceDrmBBMacFinal2(MAC_KEY *mac, const u8 *expected, const u8 *version_key);
/* The version key that makes it the expected one */
int bbmac_getkey(MAC_KEY *mac, const u8 *expected, u8 *version_key);

/* For data from block seed of 16 bytes on. version_key can be NULL. */
int sceDrmBBCipherInit(CIPHER_KEY *cipher, int type, const u8 *header_key, const u8 *version_key, u32 seed);
void sceDrmBBCipherUpdate(CIPHER_KEY *cipher, u8 *data, int size);

/* npdrm.prx */
int sceNpDrmGetFixedKey(u8 *key, const char *name, int type);

/* The header is decrypted in place. NULL if it can't be. */
PGD_DESC *pgd_open(u8 *header, int flags, const u8 *version_key);
void pgd_decrypt_block(PGD_DESC *pgd, int block);
void pgd_close(PGD_DESC *pgd);

#ifdef __cplusplus
}
#endif
