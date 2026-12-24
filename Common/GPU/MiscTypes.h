#pragma once

#include "Common/Common.h"

#include <functional>
#include <cstdint>


// Not all will be usable on all platforms, of course...
enum WindowSystem {
	WINDOWSYSTEM_UNINITIALIZED,
	WINDOWSYSTEM_WIN32,
	WINDOWSYSTEM_ANDROID,
	WINDOWSYSTEM_METAL_EXT,
	WINDOWSYSTEM_XLIB,
	WINDOWSYSTEM_XCB,
	WINDOWSYSTEM_WAYLAND,
	WINDOWSYSTEM_DISPLAY,
	WINDOWSYSTEM_SDL,
	WINDOWSYSTEM_NONE,
};

// Flags and structs shared between backends that haven't found a good home.

enum class InvalidationFlags {
	CACHED_RENDER_STATE = 1,
};
ENUM_CLASS_BITOPS(InvalidationFlags);

enum class InvalidationCallbackFlags {
	RENDER_PASS_STATE = 1,
	COMMAND_BUFFER_STATE = 2,
};
ENUM_CLASS_BITOPS(InvalidationCallbackFlags);

typedef std::function<void(InvalidationCallbackFlags)> InvalidationCallback;


// Different APIs use different coordinate conventions
enum class CoordConvention {
	Direct3D11,
	Vulkan,
	OpenGL,
	Direct3D9,
};
