#include <string.h>

#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceChnnlsv.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/scePspNpDrm_user.h"
#include "ext/libkirk/AES.h"
#include "ext/libkirk/amctrl.h"

#define LICENSEE_KEY_SIZE 16

static u8 licensee_key[LICENSEE_KEY_SIZE];
static bool has_licensee_key;

void __NpDrmInit(void)
{
	memset(licensee_key, 0, sizeof(licensee_key));
	has_licensee_key = false;
}

void __NpDrmDoState(PointerWrap *p)
{
	if (!state_section(p, "sceNpDrm", 0, 1))
	{
		/* Older states didn't keep the key. The game set it once at startup, so EDATA it opens after
		 * the load can't be decrypted until it runs again. */
		if (state_loading(p))
			__NpDrmInit();
		return;
	}
	STATE_DO(p, has_licensee_key);
	STATE_DO(p, licensee_key);
	state_section_end(p, "sceNpDrm");
}

/* Whether the file is an EDAT one. Its position stays what it was. */
static bool is_encrypted(u32 handle)
{
	const s64 position = pspfs_tell(handle);
	u8 header[8];
	s64 count;

	pspfs_seek(handle, 0, FILEMOVE_BEGIN);
	count = pspfs_read(handle, header, sizeof(header), NULL);
	pspfs_seek(handle, (s32)position, FILEMOVE_BEGIN);
	return count == sizeof(header) && !memcmp(header, "\0PSPEDAT", sizeof(header));
}

static int sceNpDrmSetLicenseeKey(u32 key_addr)
{
	if (!IsValidRange(key_addr, LICENSEE_KEY_SIZE))
		return hleLogError(LOG_sceIo, SCE_NPDRM_ERROR_INVALID_FILE, "Invalid address");
	MemcpyFromGuestUnchecked(licensee_key, key_addr, LICENSEE_KEY_SIZE);
	has_licensee_key = true;
	return hleLogInfo(LOG_sceIo, 0);
}

static int sceNpDrmClearLicenseeKey(void)
{
	__NpDrmInit();
	return hleLogInfo(LOG_sceIo, 0);
}

static int sceNpDrmRenameCheck(const char *filename)
{
	(void)filename;
	return hleLogWarning(LOG_sceIo, 0, "UNIMPL");
}

static int sceNpDrmEdataSetupKey(u32 fd)
{
	u32 error;
	const u32 handle = __IoGetFileHandleFromId(fd, &error);
	int usec         = 0;
	int result;

	if (handle == (u32)-1)
		return hleLogError(LOG_sceIo, -1, "Invalid file descriptor");
	if (!is_encrypted(handle))
		return hleLogInfo(LOG_sceIo, 0);

	/* In Wipeout Pure, the licensee key is not set, but the game's DLC still works.
	 * The data isn't encrypted, so it's likely that the check for having set the licensee key
	 * doesn't happen unless the file is actually encrypted.
	 * An empty key is valid, as long as it was set with sceNpDrmSetLicenseeKey. */
	if (!has_licensee_key)
		return hleLogError(LOG_sceIo, SCE_NPDRM_ERROR_NO_K_LICENSEE_SET, "Licensee key not set");

	/* The PGD data comes after the header. From here on what is read of the file is decrypted. */
	result = __IoIoctl(fd, 0x04100002, 0x90, 0, 0, 0, &usec);
	if (result >= 0)
		result = __IoIoctl(fd, 0x04100001, 0, 0, 0, 0, &usec);
	if (result < 0)
		return hleDelayResult(hleLogError(LOG_sceIo, result), "io ctrl command", usec);
	return hleDelayResult(hleLogDebug(LOG_sceIo, 0), "io ctrl command", usec);
}

static int sceNpDrmEdataGetDataSize(u32 fd)
{
	int usec         = 0;
	const int result = hleLogInfo(LOG_sceIo, __IoIoctl(fd, 0x04100010, 0, 0, 0, 0, &usec));

	return usec != 0 ? (int)hleDelayResult(result, "io ctrl command", usec) : result;
}

static int sceNpDrmOpen(void)
{
	return hleLogError(LOG_sceIo, 0, "UNIMPL: sceNpDrmOpen()");
}

bool NpDrmDeriveModuleKey(const u8 *header, u8 *key)
{
	/* The last pass over a module key. This one belongs to npdrm.prx's module path rather than to the
	 * PGD/amctrl side, so it isn't among the keys in ext/libkirk. */
	static const u8 module_key[16] = {
		0xBA, 0x87, 0xE4, 0xAB, 0x2C, 0x60, 0x5F, 0x59, 0xB8, 0x3B, 0xDB, 0xA6, 0x82, 0xFD, 0xAE, 0x14
	};
	const u8 flags = header[0x0F];
	char content_id[0x31];
	AES_ctx ctx;
	int i;

	/* The low byte of the u32 at 0x08 picks which fixed key to derive from the content ID at 0x10. */
	memcpy(content_id, header + 0x10, 0x30);
	content_id[0x30] = '\0';
	if (sceNpDrmGetFixedKey(__ChnnlsvKirkState(), key, content_id, 0x01000000 | header[0x08]) != 0)
		return false;

	if (flags & 1)
	{
		/* The game is meant to hand the licensee key over before it loads the module. */
		if (!has_licensee_key)
			return false;
		for (i = 0; i < LICENSEE_KEY_SIZE; i++)
			key[i] ^= licensee_key[i];
	}
	if (flags & 2)
	{
		for (i = 0; i < 16; i++)
			key[i] ^= header[0x40 + i];
	}

	/* JPCSP does this as CBC with an all-zero IV, which over a single block is a plain decrypt. */
	AES_set_key(&ctx, module_key, 128);
	AES_decrypt(&ctx, key, key);
	return true;
}

HLE_WRAP1(HLE_RET, sceNpDrmSetLicenseeKey, N)
HLE_WRAP0(HLE_RET, sceNpDrmClearLicenseeKey)
HLE_WRAP1(HLE_RET, sceNpDrmRenameCheck, S)
HLE_WRAP1(HLE_RET, sceNpDrmEdataSetupKey, N)
HLE_WRAP1(HLE_RET, sceNpDrmEdataGetDataSize, N)
HLE_WRAP0(HLE_RET, sceNpDrmOpen)

static const HLEFunction sceNpDrm[] = {
	{ 0xA1336091, Wrap_sceNpDrmSetLicenseeKey,   "sceNpDrmSetLicenseeKey",   'i', "x", 0, 0 },
	{ 0x9B745542, Wrap_sceNpDrmClearLicenseeKey, "sceNpDrmClearLicenseeKey", 'i', "",  0, 0 },
	{ 0x275987D1, Wrap_sceNpDrmRenameCheck,      "sceNpDrmRenameCheck",      'i', "s", 0, 0 },
	{ 0x08D98894, Wrap_sceNpDrmEdataSetupKey,    "sceNpDrmEdataSetupKey",    'i', "x", 0, 0 },
	{ 0x219EF5CC, Wrap_sceNpDrmEdataGetDataSize, "sceNpDrmEdataGetDataSize", 'i', "x", 0, 0 },
	{ 0x2BAA4294, Wrap_sceNpDrmOpen,             "sceNpDrmOpen",             'i', "",  0, 0 }
};

void Register_sceNpDrm(void)
{
	RegisterHLEModule("sceNpDrm", ARRAY_SIZE(sceNpDrm), sceNpDrm);
	RegisterHLEModule("scePspNpDrm_user", ARRAY_SIZE(sceNpDrm), sceNpDrm);
}
