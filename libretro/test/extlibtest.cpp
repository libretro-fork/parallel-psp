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
	TestJpeg();
	TestJson();
	TestCPU();
	if (fails) {
		printf("extlibtest: %d wrong\n", fails);
		return 1;
	}
	printf("extlibtest: hashes, JPEG, JSON and CPU flags OK (%s)\n", cpu_info.brand_string);
	return 0;
}
