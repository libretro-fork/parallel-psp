/* CityHash64, by Geoff Pike and Jyrki Alakuijala. The hashes of functions
 * that the core replaces are made with it. */

#ifndef CITY_HASH64_H
#define CITY_HASH64_H

#include <stddef.h>
#include <stdint.h>

uint64_t city_hash64(const void *data, size_t len);

#endif
