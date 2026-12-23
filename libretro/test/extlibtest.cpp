// The pieces that came from ext/ libraries and are now libretro-common's: hashing, JPEG,
// JSON and what the CPU can do. Exits nonzero on the first family that is wrong.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <encodings/xxh3.h>
#include <encodings/xxh32.h>
#include <encodings/xxh64.h>
#include <lrc_hash.h>

#include "ppsspp_config.h"
#include "Common/CPUDetect.h"
#include "Common/Data/Format/JPEG.h"
#include "Common/Data/Format/JSONReader.h"

static int fails;

static void Check(bool ok, const char *what) {
	if (!ok) {
		printf("FAIL: %s\n", what);
		fails++;
	}
}

// Texture replacement packs and the caches on disk are keyed by these: they must stay the
// values every other xxHash gives.
static void TestHashes() {
	uint8_t data[1024];
	for (int i = 0; i < (int)sizeof(data); i++)
		data[i] = (uint8_t)(i * 131 + 7);

	Check(xxh32("", 0, 0) == 0x02CC5D05u, "xxh32 of nothing");
	Check(xxh64("", 0, 0) == 0xEF46DB3751D8E999ull, "xxh64 of nothing");
	Check(xxh3_64("", 0, 0) == 0x2D06800538D394C2ull, "xxh3 of nothing");
	Check(xxh32(data, 1024, 0xC0108888u) == 0x37AC9C0Du, "xxh32 of 1024 bytes");
	Check(xxh64(data, 1024, 0) == 0x5960AF0C625ACFB7ull, "xxh64 of 1024 bytes");
	// One length for each of XXH3's ways through: 0-16, 17-128, 129-240 and the long one.
	Check(xxh3_64(data, 13, 0) == 0x413D6B8B972B0623ull, "xxh3 of 13 bytes");
	Check(xxh3_64(data, 100, 0) == 0x5DA67EAC6D4093D5ull, "xxh3 of 100 bytes");
	Check(xxh3_64(data, 200, 0) == 0xC0FBC0F4E181C826ull, "xxh3 of 200 bytes");
	Check(xxh3_64(data, 1024, 0) == 0x70BD377D9574F4BBull, "xxh3 of 1024 bytes");

	// In pieces it is the same hash.
	xxh3_state_t state;
	xxh3_reset(&state, 0);
	xxh3_update(&state, data, 1);
	xxh3_update(&state, data + 1, 300);
	xxh3_update(&state, data + 301, 723);
	Check(xxh3_digest(&state) == xxh3_64(data, 1024, 0), "xxh3 in pieces");
}

// MD5, SHA-1 and SHA-256 of "abc" and of a million 'a's (RFC 1321, FIPS 180), whole and in
// uneven pieces: sceMd5, sceKernelUtilsSha1* and sceSha256Digest stand on these.
static void TestDigests() {
	static const u8 md5abc[16] = { 0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0, 0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1, 0x7f, 0x72 };
	static const u8 sha1abc[20] = { 0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e, 0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d };
	static const u8 sha256abc[32] = { 0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
		0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad };
	static const u8 md5million[16] = { 0x77, 0x07, 0xd6, 0xae, 0x4e, 0x02, 0x7c, 0x70, 0xee, 0xa2, 0xa9, 0x35, 0xc2, 0x29, 0x6f, 0x21 };
	static const u8 sha1million[20] = { 0x34, 0xaa, 0x97, 0x3c, 0xd4, 0xc4, 0xda, 0xa4, 0xf6, 0x1e, 0xeb, 0x2b, 0xdb, 0xad, 0x27, 0x31, 0x65, 0x34, 0x01, 0x6f };
	static const u8 sha256million[32] = { 0xcd, 0xc7, 0x6e, 0x5c, 0x99, 0x14, 0xfb, 0x92, 0x81, 0xa1, 0xc7, 0xe2, 0x84, 0xd7, 0x3e, 0x67,
		0xf1, 0x80, 0x9a, 0x48, 0xa4, 0x97, 0x20, 0x0e, 0x04, 0x6d, 0x39, 0xcc, 0xc7, 0x11, 0x2c, 0xd0 };
	u8 out[32];

	MD5_CTX md5;
	MD5_Init(&md5);
	MD5_Update(&md5, "abc", 3);
	MD5_Final(out, &md5);
	Check(!memcmp(out, md5abc, 16), "MD5 of abc");
	SHA1Digest((const u8 *)"abc", 3, out);
	Check(!memcmp(out, sha1abc, 20), "SHA-1 of abc");
	struct sha256_state sha256;
	sha256_stream_init(&sha256, 0);
	sha256_stream_update(&sha256, (const u8 *)"abc", 3);
	sha256_stream_final(&sha256, out);
	Check(!memcmp(out, sha256abc, 32), "SHA-256 of abc");

	std::vector<u8> million(1000000, 'a');
	struct sha1_state sha1;
	MD5_Init(&md5);
	sha1_stream_init(&sha1);
	sha256_stream_init(&sha256, 0);
	size_t at = 0, step = 1;
	while (at < million.size()) {
		const size_t n = step < million.size() - at ? step : million.size() - at;
		MD5_Update(&md5, &million[at], (unsigned long)n);
		sha1_stream_update(&sha1, &million[at], n);
		sha256_stream_update(&sha256, &million[at], n);
		at += n;
		step = step * 3 + 1;
	}
	MD5_Final(out, &md5);
	Check(!memcmp(out, md5million, 16), "MD5 in pieces");
	Check(sha1_stream_final(&sha1, out) && !memcmp(out, sha1million, 20), "SHA-1 in pieces");
	sha256_stream_final(&sha256, out);
	Check(!memcmp(out, sha256million, 32), "SHA-256 in pieces");
}

static double PSNR(const uint8_t *a, const uint8_t *b, size_t n) {
	double e = 0.0;
	for (size_t i = 0; i < n; i++) {
		const double d = (double)a[i] - (double)b[i];
		e += d * d;
	}
	e /= (double)n;
	return e == 0.0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / e);
}

static void TestJpeg() {
	static const int sizes[][2] = { { 480, 272 }, { 37, 19 }, { 1, 1 }, { 16, 16 }, { 17, 8 }, { 8, 17 }, { 640, 480 } };
	for (const auto &s : sizes) {
		const int w = s[0], h = s[1];
		std::vector<uint8_t> rgb((size_t)w * h * 3);
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				uint8_t *p = &rgb[((size_t)y * w + x) * 3];
				p[0] = (uint8_t)(x * 255 / (w > 1 ? w - 1 : 1));
				p[1] = (uint8_t)(y * 255 / (h > 1 ? h - 1 : 1));
				p[2] = (uint8_t)(128 + 60 * sin((x + y) * 0.05));
			}
		}
		const size_t bound = JpegEncodeBound(w, h);
		std::vector<uint8_t> out(bound + 16, 0xA5);
		const size_t size = JpegEncodeRGB(out.data(), bound, rgb.data(), w, h, 90);
		bool guard = true;
		for (int i = 0; i < 16; i++)
			guard = guard && out[bound + i] == 0xA5;
		int dw = 0, dh = 0;
		uint8_t *decoded = size ? JpegDecodeRGB(out.data(), size, &dw, &dh) : nullptr;
		const double psnr = decoded && dw == w && dh == h ? PSNR(decoded, rgb.data(), rgb.size()) : -1.0;
		// A buffer too small is refused, not overrun.
		const size_t refused = JpegEncodeRGB(out.data(), size / 2, rgb.data(), w, h, 90);
		const bool ok = size > 0 && size <= bound && guard && psnr > 30.0 && refused == 0;
		if (!ok) {
			printf("FAIL: JPEG %dx%d: %zu bytes of %zu, psnr %.1f, guard %d, half buffer gave %zu\n",
				w, h, size, bound, psnr, (int)guard, refused);
			fails++;
		}
		free(decoded);
	}

	// Not a JPEG, nothing at all, and one cut short anywhere: refused or a picture, no crash.
	uint8_t junk[64];
	memset(junk, 0x37, sizeof(junk));
	int w = 0, h = 0;
	uint8_t *decoded = JpegDecodeRGB(junk, sizeof(junk), &w, &h);
	Check(decoded == nullptr, "junk decoded as a JPEG");
	free(decoded);
	decoded = JpegDecodeRGB(junk, 0, &w, &h);
	Check(decoded == nullptr, "nothing decoded as a JPEG");
	free(decoded);

	std::vector<uint8_t> flat(64 * 64 * 3, 90);
	std::vector<uint8_t> out(JpegEncodeBound(64, 64));
	const size_t size = JpegEncodeRGB(out.data(), out.size(), flat.data(), 64, 64, 80);
	Check(size > 0, "flat picture encoded");
	for (size_t cut = 0; cut < size; cut += 7)
		free(JpegDecodeRGB(out.data(), cut, &w, &h));
}

// The reader over rjson: the tree the callers walk, in the text's order, and what is refused.
static void TestJson() {
	static const char text[] =
		"{\"name\":\"caf\\u00e9 \\ud83d\\ude00\",\"n\":[0,-2.5e3,1E-5,123456789012345678],"
		"\"on\":true,\"off\":false,\"none\":null,\"inner\":{\"b\":2,\"a\":1},\"empty\":[]} tail";
	json::JsonReader reader(text, sizeof(text) - 1);
	Check(reader.ok(), "JSON parsed");
	const json::JsonGet root = reader.root();
	Check((bool)root && root.numChildren() == 7, "JSON root has its members");
	Check(!strcmp(root.getStringOr("name", ""), "caf\xC3\xA9 \xF0\x9F\x98\x80"), "JSON string escapes");
	Check(root.getBool("on") && !root.getBool("off") && root.getBoolOr("missing", true), "JSON booleans");
	Check(root.get("none") && root.get("none")->value.getTag() == JSON_NULL, "JSON null");
	Check(root.getInt("missing", 7) == 7 && !root.hasChild("name", JSON_NUMBER), "JSON defaults and types");

	const JsonNode *numbers = root.getArray("n");
	static const double expected[] = { 0.0, -2.5e3, 1E-5, 123456789012345678.0 };
	int count = 0;
	if (numbers) {
		for (const JsonNode *it : numbers->value) {
			Check(count < 4 && it->value.getTag() == JSON_NUMBER && it->value.toNumber() == expected[count < 4 ? count : 0], "JSON number");
			count++;
		}
	}
	Check(count == 4, "JSON array has its elements");

	// Members come in the order written, not sorted.
	const json::JsonGet inner = root.getDict("inner");
	const JsonNode *first = inner.value_.toNode();
	Check(first && !strcmp(first->key, "b") && first->next && !strcmp(first->next->key, "a") && !first->next->next, "JSON member order");
	Check(inner.getInt("a") == 1 && inner.getInt("b") == 2, "JSON nested numbers");
	const JsonNode *empty = root.getArray("empty");
	Check(empty && empty->value.toNode() == nullptr, "JSON empty array");

	static const char *const bad[] = { "", "{\"a\":[1,2", "{\"a\":tru}", "{\"a\" 1}", "[1 2]" };
	for (const char *b : bad) {
		json::JsonReader refused(b, strlen(b));
		Check(!refused.ok() && !refused.root(), "bad JSON refused");
	}

	std::string deep(100, '[');
	deep.append(100, ']');
	json::JsonReader tooDeep(deep.data(), deep.size());
	Check(!tooDeep.ok(), "JSON nested too deep refused");
}

// The JITs pick their instructions by these flags: one missing is slower code, one too many
// is an illegal instruction. The compiler's own detection is the second opinion.
static void TestCPU() {
#if (PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)) && defined(__GNUC__)
	__builtin_cpu_init();
#define SAME(flag, name) \
	if ((bool)cpu_info.flag != (bool)__builtin_cpu_supports(name)) { \
		printf("FAIL: CPU %s: detected %d, compiler says %d\n", name, (int)cpu_info.flag, (int)(bool)__builtin_cpu_supports(name)); \
		fails++; \
	}
	SAME(bSSE2, "sse2")
	SAME(bSSE3, "sse3")
	SAME(bSSSE3, "ssse3")
	SAME(bSSE4_1, "sse4.1")
	SAME(bSSE4_2, "sse4.2")
	SAME(bAVX, "avx")
	SAME(bAVX2, "avx2")
	SAME(bFMA3, "fma")
	SAME(bBMI1, "bmi")
	SAME(bBMI2, "bmi2")
	SAME(bPOPCNT, "popcnt")
	SAME(bAES, "aes")
#if !defined(__clang__) && __GNUC__ >= 11
	SAME(bMOVBE, "movbe")
	SAME(bLZCNT, "lzcnt")
	SAME(bF16C, "f16c")
#endif
#undef SAME
	Check(cpu_info.brand_string[0] != 0, "CPU has a name");
#endif
	Check(cpu_info.num_cores >= 1 && cpu_info.logical_cpu_count >= 1, "CPU has cores");
}

int main() {
	TestHashes();
	TestDigests();
	TestJpeg();
	TestJson();
	TestCPU();
	if (fails) {
		printf("extlibtest: %d wrong\n", fails);
		return 1;
	}
	printf("extlibtest: hashes, digests, JPEG, JSON and CPU flags OK (%s)\n", cpu_info.brand_string);
	return 0;
}
