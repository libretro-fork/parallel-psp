/*
 *  amctrl.c  -- Reverse engineering of amctrl.prx
 *               written by tpu.
 */

#include <stdlib.h>
#include <string.h>

#include "amctrl.h"

#define ERROR_MAC_MISMATCH 0x80510300
#define ERROR_FUSE_KEY     0x80510312

/* key_vault's */
#define KEY_MAC           0x38
#define KEY_CIPHER_HEADER 0x39
#define KEY_CIPHER_DATA   0x63

static const u8 mac_xor[16] =
{
	0xE3, 0x50, 0xED, 0x1D, 0x91, 0x0A, 0x1F, 0xD0, 0x29, 0xBB, 0x1C, 0x3E, 0xF3, 0x40, 0x77, 0xFB
};
static const u8 cipher_out_xor[16] =
{
	0x13, 0x5F, 0xA4, 0x7C, 0xAB, 0x39, 0x5B, 0xA4, 0x76, 0xB8, 0xCC, 0xA9, 0x8F, 0x3A, 0x04, 0x45
};
static const u8 cipher_in_xor[16] =
{
	0x67, 0x8D, 0x7F, 0xA3, 0x2A, 0x9C, 0xA0, 0xD1, 0x50, 0x8A, 0xD8, 0x38, 0x5E, 0x4B, 0x01, 0x7E
};
static const u8 fixed_keys[48] =
{
	0x07, 0x3D, 0x9E, 0x9D, 0xA8, 0xFD, 0x3B, 0x2F, 0x63, 0x18, 0x93, 0x2E, 0xF8, 0x57, 0xA6, 0x64,
	0x37, 0x49, 0xB7, 0x01, 0xCA, 0xE2, 0xE0, 0xC5, 0x44, 0x2E, 0x06, 0xB6, 0x1E, 0xFF, 0x84, 0xF2,
	0x9D, 0x31, 0xB8, 0x5A, 0xC8, 0xFA, 0x16, 0x80, 0x73, 0x60, 0x18, 0x82, 0x18, 0x77, 0x91, 0x9D
};
static const u8 fixed_version_key[16] =
{
	0x38, 0x20, 0xD0, 0x11, 0x07, 0xA3, 0xFF, 0x3E, 0x0A, 0x4C, 0x20, 0x85, 0x39, 0x10, 0xB5, 0x54
};
static const u8 dnas_key_1[16] =
{
	0x27, 0x74, 0xFB, 0xEB, 0xA4, 0xA0, 0x01, 0xD7, 0x02, 0x56, 0x9E, 0x33, 0x8C, 0x19, 0x57, 0x83
};
static const u8 dnas_key_2[16] =
{
	0xED, 0xE2, 0x5D, 0x2D, 0xBB, 0xF8, 0x12, 0xE5, 0x3C, 0x5C, 0x59, 0x32, 0xFA, 0xE3, 0xE2, 0x43
};

static void xor_16(u8 *data, const u8 *with)
{
	int i;

	for (i = 0; i < 16; i++)
		data[i] ^= with[i];
}

/* It is AES-CMAC with something on top. */

void sceDrmBBMacInit(MAC_KEY *mac, int type)
{
	mac->type = type;
	kirk_key(&mac->aes, KEY_MAC);
	aes_cmac_init(&mac->cmac, &mac->aes);
}

void sceDrmBBMacUpdate(MAC_KEY *mac, const u8 *data, int size)
{
	aes_cmac_update(&mac->cmac, data, size);
}

int sceDrmBBMacFinal(MAC_KEY *mac, u8 *out, const u8 *version_key)
{
	if (mac->type == 2)
		return ERROR_FUSE_KEY;
	aes_cmac_final(&mac->cmac, out);
	xor_16(out, mac_xor);
	if (version_key)
	{
		xor_16(out, version_key);
		aes_encrypt_block(&mac->aes, out, out);
	}
	return 0;
}

/* The MAC as it was before it was encrypted for type 3 */
static void plain_mac(const MAC_KEY *mac, const u8 *in, u8 *out)
{
	if (mac->type == 3)
		kirk7(out, in, 16, KEY_CIPHER_DATA);
	else
		memcpy(out, in, 16);
}

int sceDrmBBMacFinal2(MAC_KEY *mac, const u8 *expected, const u8 *version_key)
{
	u8 plain[16];
	u8 result[16];
	const int err = sceDrmBBMacFinal(mac, result, version_key);

	if (err)
		return err;
	plain_mac(mac, expected, plain);
	return memcmp(plain, result, 16) == 0 ? 0 : (int)ERROR_MAC_MISMATCH;
}

int bbmac_getkey(MAC_KEY *mac, const u8 *expected, u8 *version_key)
{
	u8 result[16];
	const int err = sceDrmBBMacFinal(mac, result, NULL);

	if (err)
		return err;
	plain_mac(mac, expected, version_key);
	aes_decrypt_block(&mac->aes, version_key, version_key);
	xor_16(version_key, result);
	return 0;
}

int sceDrmBBCipherInit(CIPHER_KEY *cipher, int type, const u8 *header_key, const u8 *version_key, u32 seed)
{
	cipher->type = type;
	if (type == 2)
		return ERROR_FUSE_KEY;
	cipher->seed = seed + 1;
	memcpy(cipher->counter, header_key, 16);
	if (version_key)
		xor_16(cipher->counter, version_key);
	xor_16(cipher->counter, cipher_in_xor);
	kirk7(cipher->counter, cipher->counter, 16, KEY_CIPHER_HEADER);
	xor_16(cipher->counter, cipher_out_xor);
	kirk_key(&cipher->aes, KEY_CIPHER_DATA);
	return 0;
}

/* Every block is XORed with its number, decrypted as CBC data. */
void sceDrmBBCipherUpdate(CIPHER_KEY *cipher, u8 *data, int size)
{
	u8 numbers[32 * 16];
	u8 iv[16];

	if (cipher->type == 2)
		return;
	memset(iv, 0, sizeof(iv));
	if (cipher->seed != 1)
	{
		const u32 number = cipher->seed - 1;

		memcpy(iv, cipher->counter, 12);
		memcpy(iv + 12, &number, 4);
	}
	while (size > 0)
	{
		const int count = size > (int)sizeof(numbers) ? (int)sizeof(numbers) : size;
		int i;

		for (i = 0; i < count; i += 16)
		{
			memcpy(numbers + i, cipher->counter, 12);
			memcpy(numbers + i + 12, &cipher->seed, 4);
			cipher->seed++;
		}
		aes_cbc_decrypt(&cipher->aes, iv, numbers, numbers, i);
		for (i = 0; i < count; i++)
			data[i] ^= numbers[i];
		data += count;
		size -= count;
	}
}

int sceNpDrmGetFixedKey(u8 *key, const char *name, int type)
{
	MAC_KEY mac;
	struct aes_ctx aes;
	char padded[0x30];
	const size_t length = strlen(name);

	if ((type & 0x01000000) == 0)
		return 0x80550901;
	type &= 0xFF;

	memset(padded, 0, sizeof(padded));
	memcpy(padded, name, length < sizeof(padded) ? length : sizeof(padded));
	sceDrmBBMacInit(&mac, 1);
	sceDrmBBMacUpdate(&mac, (const u8 *)padded, sizeof(padded));
	sceDrmBBMacFinal(&mac, key, fixed_version_key);
	if (type == 0)
		return 0;
	if (type > 3)
		return 0x80550901;
	aes_init(&aes, fixed_keys + (type - 1) * 16, 16);
	aes_encrypt_block(&aes, key, key);
	return 0;
}

static u32 read_u32(const u8 *data)
{
	u32 value;

	memcpy(&value, data, sizeof(value));
	return value;
}

PGD_DESC *pgd_open(u8 *header, int flags, const u8 *version_key)
{
	const u32 key_index = read_u32(header + 4);
	const u32 drm_type  = read_u32(header + 8);
	/* The other types belong to one PSP. */
	const int mac_type  = drm_type != 1 ? 2 : key_index > 1 ? 3 : 1;
	const u8 *fixed_key;
	PGD_DESC *pgd;
	MAC_KEY mac;
	CIPHER_KEY cipher;
	u8 vkey[16];

	if (drm_type == 1)
		flags |= key_index > 1 ? 12 : 4;
	fixed_key = (flags & 1) ? dnas_key_1 : (flags & 2) ? dnas_key_2 : NULL;
	if (!fixed_key)
		return NULL;

	sceDrmBBMacInit(&mac, mac_type);
	sceDrmBBMacUpdate(&mac, header, 0x80);
	if (sceDrmBBMacFinal2(&mac, header + 0x80, fixed_key) != 0)
		return NULL;
	sceDrmBBMacInit(&mac, mac_type);
	sceDrmBBMacUpdate(&mac, header, 0x70);
	if (!version_key)
		bbmac_getkey(&mac, header + 0x70, vkey);
	else if (sceDrmBBMacFinal2(&mac, header + 0x70, version_key) == 0)
		memcpy(vkey, version_key, 16);
	else
		return NULL;

	sceDrmBBCipherInit(&cipher, 1, header + 0x10, vkey, 0);
	sceDrmBBCipherUpdate(&cipher, header + 0x30, 0x30);

	pgd = (PGD_DESC *)calloc(1, sizeof(PGD_DESC));
	if (!pgd)
		return NULL;
	memcpy(pgd->vkey, vkey, 16);
	memcpy(pgd->dkey, header + 0x30, 16);
	pgd->open_flag     = flags;
	pgd->key_index     = key_index;
	pgd->drm_type      = drm_type;
	pgd->mac_type      = mac_type;
	pgd->cipher_type   = 1;
	pgd->data_size     = read_u32(header + 0x44);
	pgd->block_size    = read_u32(header + 0x48);
	pgd->data_offset   = read_u32(header + 0x4C);
	pgd->align_size    = (pgd->data_size + 15) & ~15;
	pgd->table_offset  = pgd->data_offset + pgd->align_size;
	pgd->block_nr      = pgd->block_size ? ((pgd->align_size + pgd->block_size - 1) & ~(pgd->block_size - 1)) / pgd->block_size : 0;
	pgd->current_block = (u32)-1;
	pgd->block_buf     = pgd->block_size && pgd->block_size <= 0x1000000 ? (u8 *)malloc(pgd->block_size * 2) : NULL;
	if (!pgd->block_buf)
	{
		pgd_close(pgd);
		return NULL;
	}
	return pgd;
}

void pgd_decrypt_block(PGD_DESC *pgd, int block)
{
	CIPHER_KEY cipher;

	sceDrmBBCipherInit(&cipher, pgd->cipher_type, pgd->dkey, pgd->vkey, block * pgd->block_size >> 4);
	sceDrmBBCipherUpdate(&cipher, pgd->block_buf, pgd->block_size);
}

void pgd_close(PGD_DESC *pgd)
{
	if (pgd)
		free(pgd->block_buf);
	free(pgd);
}
