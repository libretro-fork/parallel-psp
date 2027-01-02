

add_subdirectory(libkirk)
add_subdirectory(sfmt19937)
add_subdirectory(xbrz)

add_library(aemu_postoffice_client STATIC
	aemu_postoffice_client/postoffice.c
	aemu_postoffice_client/postoffice_client.h
)
target_link_libraries(aemu_postoffice_client libretro-common)

set(FT_REQUIRE_ZLIB OFF CACHE BOOL "" FORCE)
set(FT_REQUIRE_BZIP2 OFF CACHE BOOL "" FORCE)
set(FT_REQUIRE_PNG OFF CACHE BOOL "" FORCE)
set(FT_REQUIRE_HARFBUZZ OFF CACHE BOOL "" FORCE)
set(FT_REQUIRE_BROTLI OFF CACHE BOOL "" FORCE)


