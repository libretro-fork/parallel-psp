#pragma once

#include <string>

#include "Common/Data/Encoding/Inflate.h"

// Whole-string helpers. compress_string writes zlib by default (31 for gzip);
// decompress_string accepts zlib or gzip.
bool compress_string(const std::string &str, std::string *dest, int compressionlevel = 9, int windowBits = 15);
bool decompress_string(const std::string &str, std::string *dest);
