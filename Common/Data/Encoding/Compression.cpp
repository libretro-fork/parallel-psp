#include <cstring>

#include <encodings/deflate.h>

#include "Common/Data/Encoding/Compression.h"
#include "Common/Log.h"

// Runs a stream to its end, growing *dest as output arrives.
template <class Process, class SetOut>
static bool RunToEnd(void *stream, std::string *dest, size_t initial, Process process, SetOut setOut) {
	std::string out;
	out.resize(initial < 4096 ? 4096 : initial);
	size_t used = 0;
	for (;;) {
		setOut(stream, (uint8_t *)&out[used], out.size() - used);
		size_t rd = 0, wr = 0;
		const int status = process(stream, &rd, &wr);
		used += wr;
		if (status == RDEFLATE_PROCESS_END)
			break;
		if (status != RDEFLATE_PROCESS_NEXT)
			return false;
		if (used == out.size())
			out.resize(out.size() * 2);
		else if (rd == 0 && wr == 0)
			return false;  // input ran out before the end of the stream
	}
	out.resize(used);
	*dest = std::move(out);
	return true;
}

bool compress_string(const std::string &str, std::string *dest, int compressionlevel, int windowBits) {
	void *stream = rdeflate_new(compressionlevel, windowBits);
	if (!stream)
		return false;
	rdeflate_set_in(stream, (const uint8_t *)str.data(), str.size());
	rdeflate_finish(stream);
	const bool ok = RunToEnd(stream, dest, str.size() / 2 + 64, rdeflate_process, rdeflate_set_out);
	rdeflate_free(stream);
	if (!ok)
		ERROR_LOG(Log::IO, "deflate failed while compressing.");
	return ok;
}

bool decompress_string(const std::string &str, std::string *dest) {
	if (str.empty())
		return false;
	void *stream = rinflate_new(47);
	if (!stream)
		return false;
	rinflate_set_in(stream, (const uint8_t *)str.data(), str.size());
	// rinflate_set_out treats each new window as following the last, so growing works.
	const bool ok = RunToEnd(stream, dest, str.size() * 4, rinflate_process, rinflate_set_out);
	rinflate_free(stream);
	if (!ok)
		ERROR_LOG(Log::IO, "inflate failed while decompressing.");
	return ok;
}

