
set(LIBRETRO_SRCS
	libretro.cpp
	libretro_link.c
	LibretroGraphicsContext.cpp
	LibretroGLContext.cpp
	LibretroGLCoreContext.cpp
	LibretroVulkanContext.cpp
	LibretroVulkanPresentation.cpp)

if(WIN32)
	set(LIBRETRO_SRCS ${LIBRETRO_SRCS}
		LibretroD3D11Context.cpp
		LibretroD3D12Context.cpp
		LibretroD3D9Context.cpp)
endif()

include_directories(libretro)

add_library(parallel_psp_libretro SHARED ${LIBRETRO_SRCS})
set(LIBRARY_OUTPUT_PATH "${CMAKE_BINARY_DIR}")
set_target_properties(parallel_psp_libretro PROPERTIES PREFIX "")
if(ANDROID)
	set_target_properties(parallel_psp_libretro PROPERTIES SUFFIX "_android.so")
endif()

if(NOT MSVC)
   if (APPLE OR IOS)
   	target_link_libraries(parallel_psp_libretro objc "-Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/libretro.osx.def")
   else()
   	target_link_libraries(parallel_psp_libretro "-Wl,-Bsymbolic")
   endif()
endif()
target_link_libraries(parallel_psp_libretro Core ${CMAKE_THREAD_LIBS_INIT})
if(ANDROID)
	target_link_libraries(parallel_psp_libretro log)
endif()
