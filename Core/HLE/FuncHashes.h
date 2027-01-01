#ifndef CORE_HLE_FUNC_HASHES_H
#define CORE_HLE_FUNC_HASHES_H

#include <stdint.h>

/* The name of the known function with this hash and size in bytes, NULL if there is none. */
const char *func_hash_name(uint64_t hash, uint32_t size);

#endif
