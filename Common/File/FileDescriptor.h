#pragma once

#include <cstring>
#include <string>
#include <string_view>

namespace fd_util {

void SetNonBlocking(int fd, bool non_blocking);

}  // fd_util
