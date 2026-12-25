#pragma once

#include <string>
#include <vector>

#include "Common/CommonTypes.h"

std::vector<std::string> DisassembleX86(const u8 *data, int size);
