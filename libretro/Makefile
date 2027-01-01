DEBUG     := 0
WITH_DYNAREC := 1

DYNAFLAGS :=
INCFLAGS  := -I.
COREFLAGS :=
CPUFLAGS  :=

PLATOFRM_EXT :=

UNAME=$(shell uname -a)

# Cross compile ?

ifeq (,$(TARGET_ARCH))
	TARGET_ARCH = $(shell uname -m)
endif

ifneq (,$(filter aarch64% arm64%,$(TARGET_ARCH)))
   TARGET_ARCH := arm64
else ifneq (,$(filter armv%,$(TARGET_ARCH)))
   TARGET_ARCH := arm
else ifneq (,$(filter riscv64% loongarch64%,$(TARGET_ARCH)))
   TARGET_ARCH := $(firstword $(filter riscv64 loongarch64,$(TARGET_ARCH)))
else ifneq (,$(findstring 64,$(TARGET_ARCH)))
   TARGET_ARCH := x86_64
else ifneq (,$(findstring 86,$(TARGET_ARCH)))
   TARGET_ARCH := x86
endif

ifeq ($(platform),)
	platform = unix
	ifeq ($(UNAME),)
		platform = win
	else ifneq ($(findstring MINGW,$(UNAME)),)
		platform = win
	else ifneq ($(findstring Darwin,$(UNAME)),)
		platform = osx
		LDFLAGS += -lm
	else ifneq ($(findstring win,$(UNAME)),)
		platform = win
	endif
endif

ifeq ($(platform), unix)
LDFLAGS += -lm
endif

# Dirs
CORE_DIR			= ..
LIBRETRODIR		= $(CORE_DIR)/libretro
COREDIR			= $(CORE_DIR)/Core
COMMONDIR		= $(CORE_DIR)/Common
GPUCOMMONDIR	= $(CORE_DIR)/GPU/Common
GPUDIR			= $(CORE_DIR)/GPU
EXTDIR			= $(CORE_DIR)/ext

TARGET_NAME := parallel_psp

# Unix
ifneq (,$(findstring unix,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.so
	LDFLAGS += -shared -Wl,--version-script=link.T -Wl,--no-undefined

	fpic = -fPIC
	ifneq (,$(findstring gles,$(platform)))
		GLES = 1
		GL_LIB := -lGLESv2
	else
		GL_LIB := -lGL
	endif
	PLATFORM_EXT = unix
	LDFLAGS += -lrt -ldl

# Raspberry Pi
else ifneq (,$(findstring rpi,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.so
	LDFLAGS += -shared -Wl,--version-script=link.T
	fpic = -fPIC
	GLES = 1
	GL_LIB := -lGLESv2
	INCFLAGS += -I/opt/vc/include
	CPUFLAGS += -DARMv5_ONLY
	PLATFORM_EXT = unix
	TARGET_ARCH = arm
	LDFLAGS += -lrt -ldl

# ARM64
else ifneq (,$(findstring arm64,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.so
	TARGET_ARCH = arm64
	fpic := -fPIC
	LDFLAGS += -shared -Wl,--version-script=link.T -Wl,--no-undefined
	INCFLAGS += -I.
	HAVE_NEON=1
	ifneq (,$(findstring gles,$(platform)))
		GLES := 1
		GL_LIB := -lGLESv2 -lEGL
		LDFLAGS += -lGLESv2 -lEGL
	else
		GL_LIB := -lGL
	endif
	CPUFLAGS += -D__arm64__ -DARM64_ASM -D__NEON_OPT
	LDFLAGS += -lrt -ldl
	PLATFORM_EXT = unix

# i.MX6
else ifneq (,$(findstring imx6,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.so
	LDFLAGS += -shared -Wl,--version-script=link.T
	fpic = -fPIC
	GLES = 1
	GL_LIB := -lGLESv2
	CPUFLAGS +=
	PLATFORM_EXT = unix
	TARGET_ARCH = arm
	HAVE_NEON=1
	LDFLAGS += -lrt -ldl

# OS X
else ifneq (,$(findstring osx,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.dylib
   MINVERSION :=
	LDFLAGS += -dynamiclib
	OSXVER = `sw_vers -productVersion | cut -d. -f 2`
	OSX_LT_MAVERICKS = `(( $(OSXVER) <= 9 )) && echo "YES"`
	ifeq ($(OSX_LT_MAVERICKS),"YES")
      MINVERSION += -mmacosx-version-min=10.5
	endif
	LDFLAGS += $(MINVERSION)
   LDFLAGS += -stdlib=libc++
	fpic = -fPIC

	PLATCFLAGS += -D__MACOSX__
	GL_LIB := -framework OpenGL
	PLATFORM_EXT = darwin

   ifeq ($(CROSS_COMPILE),1)
		TARGET_RULE   = -target $(LIBRETRO_APPLE_PLATFORM) -isysroot $(LIBRETRO_APPLE_ISYSROOT)
		PLATCFLAGS   += $(TARGET_RULE)
		LDFLAGS      += $(TARGET_RULE)
   endif

	PLATCFLAGS  += $(ARCHFLAGS)
	LDFLAGS += $(ARCHFLAGS)

# iOS
else ifneq (,$(findstring ios,$(platform)))
	TARGET := $(TARGET_NAME)_libretro_ios.dylib
	LDFLAGS += -dynamiclib -marm
	fpic = -fPIC
	GLES = 1
	GL_LIB := -framework OpenGLES
   MINVERSION :=
	HAVE_NEON = 1


	ifeq ($(IOSSDK),)
		IOSSDK := $(shell xcodebuild -version -sdk iphoneos Path)
	endif

ifeq ($(platform),ios-arm64)
	CC = clang -arch arm64 -isysroot $(IOSSDK)
	CXX = clang++ -arch arm64 -isysroot $(IOSSDK)
else
	CC = clang -arch armv7 -isysroot $(IOSSDK)
	CXX = clang++ -arch armv7 -isysroot $(IOSSDK)
endif
	OSXVER = `sw_vers -productVersion | cut -c 4`
   ifneq ($(OSXVER),9)
      MINVERSION = -miphoneos-version-min=5.0
   else
      MINVERSION = -miphoneos-version-min=8.0
   endif
	PLATCFLAGS += $(MINVERSION)
	PLATCFLAGS += -DHAVE_POSIX_MEMALIGN
	CPUFLAGS += -DARMv5_ONLY -DARM
	PLATFORM_EXT = darwin
	TARGET_ARCH = arm

else ifeq ($(platform), tvos-arm64)
	TARGET := $(TARGET_NAME)_libretro_tvos.dylib
	LDFLAGS += -dynamiclib -marm
	fpic = -fPIC
	GLES = 1
	GL_LIB := -framework OpenGLES
   MINVERSION :=
	HAVE_NEON = 1


	ifeq ($(IOSSDK),)
		IOSSDK := $(shell xcodebuild -version -sdk appletvos Path)
	endif

	CC = clang -arch arm64 -isysroot $(IOSSDK)
	CXX = clang++ -arch arm64 -isysroot $(IOSSDK)
	OSXVER = `sw_vers -productVersion | cut -c 4`
	PLATCFLAGS += $(MINVERSION)
	PLATCFLAGS += -DHAVE_POSIX_MEMALIGN
	CPUFLAGS += -DARMv5_ONLY -DARM
	PLATFORM_EXT = darwin
	TARGET_ARCH = arm

# Android
else ifneq (,$(findstring android,$(platform)))
	fpic = -fPIC
	TARGET := $(TARGET_NAME)_libretro_android.so
	LDFLAGS += -shared -Wl,--version-script=link.T -Wl,--no-undefined -Wl,--warn-common
	GL_LIB := -lGLESv2

	CC = arm-linux-androideabi-gcc
	CXX = arm-linux-androideabi-g++
	TARGET_ARCH = arm
	GLES = 1
	PLATCFLAGS += -DANDROID
	CPUCFLAGS  +=
	HAVE_NEON = 1
	CPUFLAGS += -marm -mcpu=cortex-a8 -mfpu=neon -mfloat-abi=softfp -D__arm__ -DARM_ASM -D__NEON_OPT
	CFLAGS += -DANDROID
	LDFLAGS += -llog -lGLESv2 -lEGL


	PLATFORM_EXT = android

# Nintendo Switch (libnx) and Switch 2 (libounce): an archive for a RetroArch linked
# with one core, or for the Switch 2, with HAVE_DYNAMIC=1, the .nro that one with
# dynamic cores loads. The renderer is deko3d's (docs/deko3d.md), whose library is
# the frontend's; HAVE_DEKO3D=0 leaves it out.
else ifneq (,$(filter libnx libounce,$(platform)))
	ifeq ($(platform), libounce)
		include $(DEVKITPRO)/libounce/switch2_rules
		PLATCFLAGS += -D__SWITCH2__=1
		CPUFLAGS += $(SWITCH2_CPU)
		DEKO3D_HEADER := drako3d.h
	else
		include $(DEVKITPRO)/libnx/switch_rules
		CPUFLAGS += -march=armv8-a+crc+crypto -mtune=cortex-a57
		DEKO3D_HEADER := deko3d.h
	endif
	TARGET_ARCH = arm64
	CPUFLAGS += -D__arm64__ -DARM64_ASM -D__NEON_OPT
	PLATCFLAGS += -DSWITCH=1 -D__SWITCH__=1 -DHAVE_LIBNX=1 -D_GNU_SOURCE $(CPPFLAGS)
	INCFLAGS_PLATFORM := -I$(LIBNX)/include -I$(PORTLIBS)/include
	PLATFORM_EXT = libnx
	HAVE_DEKO3D ?= $(if $(wildcard $(LIBNX)/include/$(DEKO3D_HEADER)),1,0)
	ifeq ($(HAVE_DYNAMIC), 1)
		TARGET_NRO := $(TARGET_NAME)_libretro_$(platform).nro
		TARGET := $(TARGET_NRO:.nro=.elf)
		fpic = -fPIC
		CPUFLAGS += $(SWITCH2_SHARED_ARCH)
		LDFLAGS += -shared -specs=$(SWITCH2_SHARED_SPECS) $(SWITCH2_SHARED_LIBPATHS) -Wl,--version-script=link.T -Wl,-soname,$(TARGET_NRO)
	else
		TARGET := $(TARGET_NAME)_libretro_$(platform).a
		STATIC_LINKING = 1
		fpic = -fPIE
		CPUFLAGS += -mtp=soft -ftls-model=local-exec
	endif

# QNX
else ifeq ($(platform), qnx)
	fpic = -fPIC
	TARGET := $(TARGET_NAME)_libretro_qnx.so
	LDFLAGS += -shared -Wl,--version-script=link.T -Wl,--no-undefined -Wl,--warn-common
	GL_LIB := -lGLESv2

	CC = qcc -Vgcc_ntoarmv7le
	AS = qcc -Vgcc_ntoarmv7le
	CXX = QCC -Vgcc_ntoarmv7le
	AR = QCC -Vgcc_ntoarmv7le
	TARGET_ARCH = arm
	GLES = 1
	PLATCFLAGS += -D__BLACKBERRY_QNX__
	HAVE_NEON = 1
	CPUFLAGS += -marm -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=softfp -D__arm__ -DARM_ASM -D__NEON_OPT
	CFLAGS += -D__QNX__

	PLATFORM_EXT = unix

# ARM
else ifneq (,$(findstring armv,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.so
	TARGET_ARCH = armv7
	fpic := -fPIC
	LDFLAGS += -shared -Wl,--version-script=link.T -Wl,--no-undefined
	INCFLAGS += -I.
	ifneq (,$(findstring gles,$(platform)))
		GLES := 1
		GL_LIB := -lGLESv2 -lEGL
		LDFLAGS += -lGLESv2 -lEGL
	else
		GL_LIB := -lGL
	endif
	ifneq (,$(findstring cortexa8,$(platform)))
		CPUFLAGS += -marm -mcpu=cortex-a8
	else ifneq (,$(findstring cortexa9,$(platform)))
		CPUFLAGS += -marm -mcpu=cortex-a9
	endif
		CPUFLAGS += -marm
	ifneq (,$(findstring neon,$(platform)))
		CPUFLAGS += -mfpu=neon -D__NEON_OPT
		HAVE_NEON = 1
	endif
	ifneq (,$(findstring softfloat,$(platform)))
		CPUFLAGS += -mfloat-abi=softfp
	else ifneq (,$(findstring hardfloat,$(platform)))
		CPUFLAGS += -mfloat-abi=hard
	endif
	CPUFLAGS += -D__arm__ -DARM_ASM
	LDFLAGS += -lrt -ldl

# emscripten
else ifeq ($(platform), emscripten)
	TARGET_ARCH = wasm32
	GLES = 1
	TARGET := $(TARGET_NAME)_libretro_emscripten.bc
	PLATCFLAGS += -msimd128 -msse3 -mssse3 -msse4.1 -pthread -D__EMSCRIPTEN__ -DNO_MMAP
	PLATFORM_EXT = emscripten
	STATIC_LINKING = 1

# Windows MSVC all architectures
else ifneq (,$(findstring windows_msvc2019,$(platform)))

	PlatformSuffix = $(subst windows_msvc2019_,,$(platform))
	ifneq (,$(findstring desktop,$(PlatformSuffix)))
		WinPartition = desktop
		MSVCCompileFlags = -DWINAPI_FAMILY=WINAPI_FAMILY_DESKTOP_APP -D_UNICODE -DUNICODE -DWINVER=0x0600 -D_WIN32_WINNT=0x0600
		LDFLAGS += -MANIFEST -NXCOMPAT -DYNAMICBASE -DEBUG -OPT:REF -INCREMENTAL:NO -SUBSYSTEM:WINDOWS -MANIFESTUAC:"level='asInvoker' uiAccess='false'" -OPT:ICF -ERRORREPORT:PROMPT -NOLOGO -TLBID:1
		LIBS += kernel32.lib user32.lib gdi32.lib winspool.lib comdlg32.lib advapi32.lib
	else ifneq (,$(findstring uwp,$(PlatformSuffix)))
		WinPartition = uwp
		MSVCCompileFlags = -DWINAPI_FAMILY=WINAPI_FAMILY_APP -DWINDLL -D_UNICODE -DUNICODE -DWRL_NO_DEFAULT_LIB
		LDFLAGS += -APPCONTAINER -NXCOMPAT -DYNAMICBASE -MANIFEST:NO -OPT:REF -SUBSYSTEM:CONSOLE -MANIFESTUAC:NO -OPT:ICF -ERRORREPORT:PROMPT -NOLOGO -TLBID:1 -DEBUG:FULL -WINMD:NO
		LIBS += WindowsApp.lib
	endif

	ifeq ($(DEBUG), 1)
		MSVCCompileFlags += -DEBUG
	endif

	CFLAGS += $(MSVCCompileFlags) -nologo
	CXXFLAGS += $(MSVCCompileFlags) -nologo -EHsc

	TargetArchMoniker = $(subst $(WinPartition)_,,$(PlatformSuffix))

	CC  = cl.exe
	CXX = cl.exe

	SPACE :=
	SPACE := $(SPACE) $(SPACE)
	BACKSLASH :=
	BACKSLASH := \$(BACKSLASH)
	filter_out1 = $(filter-out $(firstword $1),$1)
	filter_out2 = $(call filter_out1,$(call filter_out1,$1))

	reg_query = $(call filter_out2,$(subst $2,,$(shell reg query "$2" -v "$1" 2>/dev/null)))
	fix_path = $(subst $(SPACE),\ ,$(subst \,/,$1))

	VSCommand := bash VSWhere.sh -latest -property installationPath
	VSInstallPathw := $(shell cmd //c "$(VSCommand)")
	VSInstallPath := $(shell cygpath "$(VSInstallPathw)")

	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Wow6432Node\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir ?= $(call reg_query,InstallationFolder,HKEY_CURRENT_USER\SOFTWARE\Microsoft\Microsoft SDKs\Windows\v10.0)
	WindowsSdkDir := $(WindowsSdkDir)

	WindowsSDKVersion ?= $(firstword $(foreach folder,$(subst $(subst \,/,$(WindowsSdkDir)Include/),,$(wildcard $(call fix_path,$(WindowsSdkDir)Include\*))),$(if $(wildcard $(call fix_path,$(WindowsSdkDir)Include/$(folder)/um/Windows.h)),$(folder),)))$(BACKSLASH)
	WindowsSDKVersion := $(WindowsSDKVersion)

	VsInstallRoot := $(VSInstallPath)

	VcCompilerToolsVer := $(shell cat "$(VsInstallRoot)/VC/Auxiliary/Build/Microsoft.VCToolsVersion.default.txt" | grep -o '[0-9\.]*')
	VcCompilerToolsDir := $(VsInstallRoot)/VC/Tools/MSVC/$(VcCompilerToolsVer)
	VcCompilerLibDir := $(VcCompilerToolsDir)/lib/$(TargetArchMoniker)

	WindowsSDKSharedIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\shared")
	WindowsSDKUCRTIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\ucrt")
	WindowsSDKUMIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\um")
	WindowsSDKWinRTIncludeDir := $(shell cygpath -w "$(WindowsSdkDir)\Include\$(WindowsSDKVersion)\winrt")
	WindowsSDKUCRTLibDir := $(shell cygpath -w "$(WindowsSdkDir)\Lib\$(WindowsSDKVersion)\ucrt\$(TargetArchMoniker)")
	WindowsSDKUMLibDir := $(shell cygpath -w "$(WindowsSdkDir)\Lib\$(WindowsSDKVersion)\um\$(TargetArchMoniker)")

	LIB := $(shell IFS=$$'\n'; cygpath -w "$(VcCompilerLibDir)")
	INCLUDE := $(shell IFS=$$'\n'; cygpath -w "$(VcCompilerToolsDir)/include")

	# For some reason the HostX86 compiler doesn't like compiling for x64
	# ("no such file" opening a shared library), and vice-versa.
	# Work around it for now by using the strictly x86 compiler for x86, and x64 for x64.
	# NOTE: What about ARM?
	ifneq (,$(findstring x64,$(TargetArchMoniker)))
		override TARGET_ARCH = x86_64
		VCCompilerToolsBinDir := $(VcCompilerToolsDir)/bin/HostX64/$(TargetArchMoniker)
	else
		override TARGET_ARCH = x86
		VCCompilerToolsBinDir := $(VcCompilerToolsDir)/bin/HostX86/$(TargetArchMoniker)
	endif

	PATH := $(shell IFS=$$'\n'; cygpath "$(VCCompilerToolsBinDir)"):$(PATH)
	PATH := $(PATH):$(shell IFS=$$'\n'; cygpath "$(VsInstallRoot)/Common7/IDE")

	export INCLUDE := $(INCLUDE);$(WindowsSDKSharedIncludeDir);$(WindowsSDKUCRTIncludeDir);$(WindowsSDKUMIncludeDir);$(WindowsSDKWinRTIncludeDir)
	export LIB := $(LIB);$(WindowsSDKUCRTLibDir);$(WindowsSDKUMLibDir)
	TARGET := $(TARGET_NAME)_libretro.dll
	PSS_STYLE :=2
	LDFLAGS += -DLL
	PLATFORM_EXT = win32
	GL_LIB := opengl32.lib
	LDFLAGS += ws2_32.lib user32.lib shell32.lib advapi32.lib winmm.lib gdi32.lib Iphlpapi.lib

# Windows
else ifneq (,$(findstring win,$(platform)))
	TARGET := $(TARGET_NAME)_libretro.dll
	CFLAGS += -D_UNICODE -DUNICODE
	CXXFLAGS += -fpermissive -Wno-multichar -D_UNICODE -DUNICODE
	LDFLAGS += -shared -Wl,--no-undefined -static-libgcc -static-libstdc++ -Wl,--version-script=link.T -lwinmm -lgdi32 -lwsock32 -lws2_32 -lversion -liphlpapi
	GL_LIB := -lopengl32
	PLATFORM_EXT = win32
   fpic = -fPIC
	CC = gcc
	CXX = g++
endif

include Makefile.common

# The Switch has deko3d and the software renderer: no OpenGL, no Vulkan. (The Vulkan
# renderer's shader bank stays: it is what a deko3d shader is looked up by.)
ifeq ($(PLATFORM_EXT), libnx)
SOURCES_CXX := $(filter-out $(addprefix $(CORE_DIR)/, Common/GPU/OpenGL/% Common/GPU/Vulkan/% GPU/GLES/% GPU/Vulkan/% libretro/LibretroGL% libretro/LibretroVulkan%), $(SOURCES_CXX))
SOURCES_C := $(filter-out $(addprefix $(CORE_DIR)/, Common/GPU/OpenGL/% Common/GPU/Vulkan/% libretro/libretro-common/glsym/% libretro/libretro-common/vulkan/%), $(SOURCES_C))
SOURCES_C += $(COMMONDIR)/GPU/OpenGL/GLFeatures.c $(COMMONDIR)/GPU/Vulkan/BuiltinVulkanShaders.c
endif

ifeq ($(GLES), 1)
	GLFLAGS += -DGLES -DUSING_GLES2
else
	GLFLAGS += -DHAVE_OPENGL
endif

COREFLAGS += -DPPSSPP

ifeq ($(DEBUG), 1)
	ifneq (,$(findstring msvc,$(platform)))
		CPUOPTS += -Od -MDd -Zi -FS
		LDFLAGS += -DEBUG
	else
		CPUOPTS += -O0 -g
	endif
	CPUOPTS += -D_DEBUG
else ifeq ($(platform), emscripten)
	CPUOPTS += -O3 -DNDEBUG
else
	CPUOPTS += -O2 -DNDEBUG
endif

ifeq (,$(findstring msvc,$(platform)))
   CXXFLAGS += -std=c++17
else
   CXXFLAGS += -std:c++17
endif

### Finalize ###
OBJECTS		+= $(SOURCES_CXX:.cpp=.o) $(SOURCES_C:.c=.o) $(ASMFILES:.S=.o)

# Sanitizer flags for the software renderer alone (GPU/Software), as the softgpu UBSan check builds it.
# The whole core and the hosts that load it under one sanitizer: SANITIZE="-fsanitize=thread -g1".
ifneq ($(SANITIZE),)
CFLAGS += $(SANITIZE) -fno-omit-frame-pointer
CXXFLAGS += $(SANITIZE) -fno-omit-frame-pointer
LDFLAGS += $(SANITIZE)
endif

ifneq ($(SOFTGPU_SANITIZE),)
$(filter ../GPU/Software/%.o,$(OBJECTS)): CXXFLAGS += $(SOFTGPU_SANITIZE)
$(filter ../GPU/Software/%.o,$(OBJECTS)): CFLAGS += $(SOFTGPU_SANITIZE)
LDFLAGS += $(SOFTGPU_SANITIZE)
endif

ifeq (,$(findstring msvc,$(platform)))
# No fused multiply-adds in CPU emulation unless written explicitly, so its float results are the
# same on every CPU. Elsewhere (the vertex decoder, say) they're fine.
$(filter $(COREDIR)/MIPS/%,$(SOURCES_CXX:.cpp=.o)): CXXFLAGS += -ffp-contract=off
$(filter $(COREDIR)/MIPS/%,$(SOURCES_C:.c=.o)): CFLAGS += -ffp-contract=off
endif
CXXFLAGS    += $(CPUOPTS) $(COREFLAGS) $(INCFLAGS) $(INCFLAGS_PLATFORM) $(PLATCFLAGS) $(fpic) $(PLATCFLAGS) $(CPUFLAGS) $(GLFLAGS) $(DYNAFLAGS)
CFLAGS		+= $(CPUOPTS) $(COREFLAGS) $(INCFLAGS) $(INCFLAGS_PLATFORM) $(PLATCFLAGS) $(fpic) $(PLATCFLAGS) $(CPUFLAGS) $(GLFLAGS) $(DYNAFLAGS)

LDFLAGS		+= $(fpic)
ifeq (,$(findstring android,$(platform))$(findstring msvc,$(platform)))
   LDFLAGS	+= -lpthread
endif

OBJOUT   = -o
LINKOUT  = -o

ifneq (,$(findstring msvc,$(platform)))
	OBJOUT = -Fo
	LINKOUT = -out:
	LD = link.exe
else ifneq (,$(findstring osx,$(platform)))
	LD = $(CXX)
else
	LD = $(CXX)
   CFLAGS += -ffunction-sections -fdata-sections
   CXXFLAGS += -ffunction-sections -fdata-sections
   LDFLAGS += -Wl,--gc-sections
endif

all: $(TARGET) $(TARGET_NRO)

# Keep translation units consistent after shared header/layout changes.
ifneq (,$(findstring msvc,$(platform)))
DEPFLAGS = -sourceDependencies $@.deps.json
DEPPOST = python3 msvc_deps.py "$@.deps.json" "$@" "$@.d"
else
DEPFLAGS = -MMD -MP -MF $@.d -MT $@
DEPPOST =
endif

%.o: %.S
	$(AS) $(CFLAGS) -c $(OBJOUT)$@ $<

%.o: %.c
	$(CC) $(CFLAGS) $(DEPFLAGS) -c $(OBJOUT)$@ $<
	$(DEPPOST)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $(OBJOUT)$@ $<
	$(DEPPOST)

$(TARGET): $(OBJECTS)
ifeq ($(STATIC_LINKING), 1)
	$(AR) rcs $(TARGET) $(OBJECTS)
else
	$(LD) $(LINKOUT)$@ $(OBJECTS) $(LDFLAGS) $(GL_LIB)
endif

# Host-side image and codec checks (test/run.sh). They link the core's own objects,
# so they build with the same flags; minixmlvalid.o is a program of its own.
comma := ,
TEST_OBJECTS = $(filter-out %/minixmlvalid.o,$(OBJECTS))
TEST_LDFLAGS = $(filter-out -shared -Wl$(comma)--version-script=link.T,$(LDFLAGS))

test/%: test/%.o $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $< $(TEST_OBJECTS) $(TEST_LDFLAGS) $(GL_LIB)

# On a GL context of its own
test/glrendertest: test/glrendertest.o $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $< $(TEST_OBJECTS) $(TEST_LDFLAGS) $(GL_LIB) -lEGL

test/readbacktest: test/readbacktest.o $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $< $(TEST_OBJECTS) $(TEST_LDFLAGS) $(GL_LIB) -ld3d11 -ld3d9

test/videomemtest: test/videomemtest.o ../unittest/TestVideoMemoryHost.o $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $< ../unittest/TestVideoMemoryHost.o $(TEST_OBJECTS) $(TEST_LDFLAGS) $(GL_LIB)

test/vkvideotest: test/vkvideotest.o ../unittest/TestVulkanVideoSurface.o $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $< ../unittest/TestVulkanVideoSurface.o $(TEST_OBJECTS) $(TEST_LDFLAGS) $(GL_LIB)

# tesscachetest again with AddressSanitizer on the curve code it runs. The core's other objects
# are the usual ones, so this needs no sanitized build of the whole core.
CURVE_ASAN_SOURCES = ../GPU/Common/SplineCommon.c ../GPU/Common/VertexDecoderCommon.c ../GPU/Common/DrawEngineCommon.c
CURVE_ASAN_FLAGS = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
CURVE_ASAN_OBJECTS = $(addsuffix .asan.o,$(basename $(CURVE_ASAN_SOURCES))) test/tesscachetest.asan.o

%.asan.o: %.cpp
	$(CXX) $(CXXFLAGS) $(CURVE_ASAN_FLAGS) $(DEPFLAGS) -c $(OBJOUT)$@ $<
	$(DEPPOST)

%.asan.o: %.c
	$(CC) $(CFLAGS) $(CURVE_ASAN_FLAGS) $(DEPFLAGS) -c $(OBJOUT)$@ $<
	$(DEPPOST)

test/tesscachetest-asan: $(CURVE_ASAN_OBJECTS) $(TEST_OBJECTS)
	$(LD) $(LINKOUT)$@ $(CURVE_ASAN_OBJECTS) $(filter-out $(addsuffix .o,$(basename $(CURVE_ASAN_SOURCES))),$(TEST_OBJECTS)) $(TEST_LDFLAGS) $(GL_LIB) $(CURVE_ASAN_FLAGS)

test/lrtest: test/lrtest.c
	$(CC) -O2 $(SANITIZE) -I$(LIBRETROCOMMONDIR)/include -rdynamic -o $@ $< -ldl

test/lrgltest: test/lrgltest.c
	$(CC) -O2 $(SANITIZE) -I$(LIBRETROCOMMONDIR)/include -o $@ $< -ldl -lEGL -lGL

# The Vulkan heap against a stub driver, built as the C89 it is.
LEAF_SOURCES = ../Common/Serialize/Serializer.c ../Common/Data/Convert/ColorConv.c ../Common/Data/Format/SnappyDecode.c \
	../Common/Data/Hash/CityHash64.c ../Core/HW/SasReverb.c ../ext/xbrz/xbrz.c \
	../Common/Data/Random/MersenneTwister.c ../Core/HLE/FuncHashes.c \
	../Core/LoadStore.c ../Core/Util/KL4E.c ../Core/FileSystems/tlzrc.c ../Core/ELF/PrxDecrypter.c \
	$(addprefix $(LIBRETROCOMMONDIR)/, crypto/crypto.c features/features_cpu.c hash/lrc_hash.c)
test/leaftest: test/leaftest.c $(LEAF_SOURCES) $(wildcard ../ext/libkirk/*.c)
	$(CC) -O2 -std=gnu89 $(SOFTGPU_SANITIZE) -ffunction-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -Wl,--gc-sections -lm

# The Direct3D 9 renderer's shaders: written, held to their rules and run, without Direct3D.
test/d3d9shadertest: test/d3d9shadertest.c test/d3d9run.h ../Common/GPU/D3D9/D3D9ShaderCode.c ../Common/GPU/D3D9/D3D9ShaderCode.h
	$(CC) -O2 -std=c89 -ffp-contract=off -I.. -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -lm

test-tools: test/d3d9shadertest

.PHONY: clean-d3d9shadertest
clean-d3d9shadertest:
	rm -f test/d3d9shadertest

clean: clean-d3d9shadertest

# Kernel objects against threads, a clock and interrupts of the test's own.
KERNEL_SOURCES = ../Core/ELF/ElfReader.c ../Core/HLE/HLECalls.c ../Core/HLE/KernelObject.c ../Core/HLE/KernelWait.c \
	../Core/HLE/ThreadQueue.c ../Core/HLE/UidList.c \
	../Core/HLE/sceCcc.c ../Core/HLE/sceKernelAlarm.c ../Core/HLE/sceKernelMemory.c \
	../Core/HLE/sceKernelVTimer.c ../Core/HLE/sceUsbMic.c ../Core/Util/BlockAllocator.c \
	../Common/Data/Encoding/Utf8Char.c ../Common/LogOnce.c \
	../Core/HLE/sceSas.c ../Core/HW/SasAudio.c ../Core/HW/SasReverb.c \
	$(LIBRETROCOMMONDIR)/rthreads/rthreads.c $(LIBRETROCOMMONDIR)/rthreads/retro_eventcount.c
test/kerneltest: test/kerneltest.c $(KERNEL_SOURCES)
	$(CC) -O2 $(SOFTGPU_SANITIZE) -DHAVE_THREADS -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lpthread -lm

# What the keys of the on-screen keyboard do.
test/osktest: test/osktest.c ../Core/Dialog/OskText.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^

# Disc images, the files they are in, and what a file is taken for.
DISC_SOURCES = ../Common/File/PositionalFile.c ../Common/Data/Encoding/Inflate.c \
	../Core/ELF/PBPReader.c ../Core/ELF/SfoFind.c ../Core/FileLoaders/LocalFileLoader.c \
	../Core/FileLoaders/RamCachingFileLoader.c ../Core/FileLoaders/ZipFileLoader.c \
	../Core/FileSystems/BlockDevices.c ../Core/FileSystems/IsoImage.c ../Core/FileSystems/tlzrc.c \
	../Core/Loaders.c $(wildcard ../ext/libkirk/*.c) \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
test/disctest: test/disctest.c $(DISC_SOURCES)
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lpthread -lm -ldl

# The PSP's devices, on directories of the host.
FS_SOURCES = $(DISC_SOURCES) ../Common/File/HostFile.c ../Core/FileSystems/FileSystem.c \
	../Core/FileSystems/MetaFileSystem.c ../Core/FileSystems/DirectoryFileSystem.c \
	../Core/FileSystems/VirtualDiscFileSystem.c
test/fstest: test/fstest.c test/statestub.h $(FS_SOURCES) ../Core/PSPLoaders.c ../Core/ELF/ParamSFO.c \
	../Core/FileSystems/BlobFileSystem.c ../Core/FileSystems/ISOFileSystem.c ../Core/HDRemaster.c ../Core/Util/SafePath.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -lpthread -lm -ldl

# System calls on files.
test/iotest: test/iotest.c test/statestub.h $(FS_SOURCES) ../Core/HLE/sceIo.c \
	../Core/HLE/sceMd5.c ../Common/Data/Random/MersenneTwister.c ../Core/HLE/sceParseHttp.c ../Core/HLE/sceParseUri.c ../Core/HLE/sceReg.c \
	../Core/HLE/KernelObject.c ../Core/HLE/KernelWait.c ../Core/HLE/UidList.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -lpthread -lm -ldl

# Modules that import from each other, and broken ones. And formats and INI files.
test/moduletest: test/moduletest.c test/statestub.h ../Core/HLE/sceKernelModule.c ../Core/HLE/HLEFormat.c \
	../Common/Data/Encoding/Inflate.c ../Common/Data/Format/IniRead.c ../Common/File/HostFile.c ../Core/ELF/ElfReader.c \
	../Core/ELF/PrxDecrypter.c ../Core/HLE/KernelObject.c ../Core/HLE/Plugins.c ../Core/HLE/UidList.c \
	../Core/Util/BlockAllocator.c ../Core/Util/KL4E.c $(wildcard ../ext/libkirk/*.c) \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lpthread -lm -ldl

# Events, cheats, fonts, functions that are replaced and the GE's system calls.
test/coretest: test/coretest.c test/statestub.h ../Core/CoreTiming.c ../Core/CwCheat.c ../Core/Font/PGF.c \
	../Core/HLE/ReplaceTables.c ../Core/HLE/UidList.c ../Core/HLE/sceGe.c ../Core/MIPS/MIPSAnalyst.c \
	../Common/Data/Hash/CityHash64.c ../Common/File/HostFile.c \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lpthread -lm -ldl

# The options, compat.ini, the languages and the log.
test/settingstest: test/settingstest.c ../Common/Data/Format/IniRead.c ../Common/Data/Text/Translate.c \
	../Common/ExceptionHandler.c ../Common/File/HostFile.c ../Common/File/VFS/Asset.c ../Common/Log.c ../Common/System/OSD.c \
	../Core/CompatFlags.c ../Core/Config.c ../Core/Util/Path.c ../GPU/Common/TextureShaderInfo.c \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lpthread -lm -ldl

# The firmware from a disc's updater.
test/updatertest: test/updatertest.c ../Core/Util/Updater.c ../Common/Data/Encoding/Inflate.c ../Common/Data/Format/IniRead.c \
	../Common/Data/Text/Translate.c ../Common/File/HostFile.c ../Common/File/VFS/Asset.c ../Common/Log.c ../Core/ELF/ParamSFO.c ../Core/Util/Path.c \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter-out ../Core/Util/Updater.c,$(filter %.c,$^)) -Wl,--gc-sections -lpthread -lm -ldl

# The interpreter, the CPU's part of save states and the guest's memory.
test/cputest: test/cputest.c test/cpustub.h test/statestub.h $(addprefix ../Core/MIPS/, Interpreter.c InterpreterDispatch.c \
	InterpreterVFPU.c MIPS.c MIPSTables.c MIPSVFPUUtils.c) \
	../Common/MemArena.c ../Core/MemMap.c $(LIBRETROCOMMONDIR)/memmap/memmap.c
	$(CC) -O2 -ffp-contract=off $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -lm

# The IR, against the interpreter, and the blocks of the jits.
test/irtest: test/irtest.c test/cpustub.h test/cpurandom.h test/statestub.h $(addprefix ../Core/MIPS/, Interpreter.c InterpreterDispatch.c \
	InterpreterVFPU.c MIPS.c MIPSAnalyst.c MIPSTables.c MIPSVFPUUtils.c) $(filter-out %/IRRegCache.c ../Core/MIPS/IR/IRNative%,$(filter ../Core/MIPS/IR/% ../Core/MIPS/JitCommon/%,$(SOURCES_C))) \
	../Common/CPUDetect.c ../Common/MemArena.c ../Core/MemMap.c $(LIBRETROCOMMONDIR)/memmap/memmap.c \
	$(LIBRETROCOMMONDIR)/encodings/encoding_xxh3.c $(LIBRETROCOMMONDIR)/features/features_cpu.c
	$(CC) -O2 -ffp-contract=off $(SOFTGPU_SANITIZE) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lm

# The recompiler of this CPU against the interpreter. For ARM on another CPU, with qemu:
# make TARGET_ARCH=arm64 CC="aarch64-linux-gnu-gcc -static" test/jittest test/vertextest
JIT_TEST_EMITTERS = $(filter %Emitter.c %/ABI.c %/Thunk.c,$(SOURCES_C)) ../Common/CodeSpace.c ../Common/MemoryUtil.c \
	../Common/CPUDetect.c $(LIBRETROCOMMONDIR)/memmap/memmap.c $(LIBRETROCOMMONDIR)/features/features_cpu.c \
	$(filter $(addprefix $(LIBRETROCOMMONDIR)/, compat/% encodings/encoding_utf.c file/file_path%.c streams/file_stream.c string/% time/% vfs/%),$(SOURCES_C))
JIT_TEST_SOURCES = test/jittest.c $(addprefix ../Core/MIPS/, Interpreter.c \
	InterpreterDispatch.c InterpreterVFPU.c MIPS.c MIPSAnalyst.c MIPSTables.c MIPSVFPUUtils.c) \
	$(filter ../Core/MIPS/x86/% ../Core/MIPS/ARM/% ../Core/MIPS/ARM64/% ../Core/MIPS/RiscV/% ../Core/MIPS/LoongArch64/% ../Core/MIPS/JitCommon/%,$(SOURCES_C)) \
	$(if $(filter riscv64 loongarch64,$(TARGET_ARCH)),$(filter ../Core/MIPS/IR/%,$(SOURCES_C))) $(JIT_TEST_EMITTERS) \
	../Common/MemArena.c ../Core/MemMap.c ../Core/MemMapFunctions.c $(LIBRETROCOMMONDIR)/encodings/encoding_xxh3.c
JIT_TEST_HEADERS = test/cpustub.h test/cpurandom.h test/statestub.h

test/jittest: $(JIT_TEST_SOURCES) $(JIT_TEST_HEADERS)
	$(CC) -O2 -ffp-contract=off $(SOFTGPU_SANITIZE) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lm

# The same for 32 bit, which takes gcc-multilib, so test-tools is without it.
test/jittest32: $(JIT_TEST_SOURCES) $(JIT_TEST_HEADERS)
	$(CC) -m32 -msse2 -mfpmath=sse -O2 -ffp-contract=off $(SOFTGPU_SANITIZE) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lm

# The compiled vertex decoders of this CPU against the steps that they are made of.
test/vertextest: test/vertextest.c $(addprefix ../GPU/Common/, VertexDecoderCommon.c VertexDecoderHandwritten.c) \
	$(filter %/VertexDecoderX86.c %/VertexDecoderArm.c %/VertexDecoderArm64.c %/VertexDecoderNative.c %/VertexDecoderRiscV.c %/VertexDecoderLoongArch64.c,$(SOURCES_C)) $(JIT_TEST_EMITTERS)
	$(CC) -O2 $(SOFTGPU_SANITIZE) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lm

# What draws through thin3d.h, on a backend that only counts.
test/drawtest: test/drawtest.c $(addprefix ../Common/, GPU/thin3d.c GPU/Shader.c GPU/ShaderWriter.c GPU/PresetShaders.c \
	GPU/DataFormat.c Data/Convert/ColorConv.c LogOnce.c) $(addprefix ../GPU/Common/, Draw2D.c Draw2DShaders.c PresentationCommon.c \
	TextureShaderCommon.c DepalettizeShaderCommon.c FramebufferManagerCommon.c StencilCommon.c DepthBufferCommon.c) ../GPU/GeConstants.c \
	$(LIBRETROCOMMONDIR)/compat/compat_strl.c $(LIBRETROCOMMONDIR)/encodings/encoding_xxh3.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) -ffunction-sections -fdata-sections -I.. -I../Common -I../ext -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -Wl,--gc-sections -lm

# What the emitters for ARM write, on any CPU.
test/armemittest: test/armemittest.c ../Common/ArmEmitter.c ../Common/CodeSpace.c ../Common/MemoryUtil.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lm

test/arm64emittest: test/armemittest.c ../Common/Arm64Emitter.c ../Common/CodeSpace.c ../Common/MemoryUtil.c
	$(CC) -DARM64_EMITTER -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lm

# The same for RISC-V and LoongArch.
NATIVE_EMIT_TEST_SOURCES = test/nativeemittest.c ../Common/CodeSpace.c ../Common/MemoryUtil.c

test/riscvemittest: $(NATIVE_EMIT_TEST_SOURCES) ../Common/RiscVEmitter.c
	$(CC) -DRISCV_EMITTER -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lm

test/loongarch64emittest: $(NATIVE_EMIT_TEST_SOURCES) ../Common/LoongArch64Emitter.c
	$(CC) -DLOONGARCH64_EMITTER -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lm

# Save data, and the list of it that a dialog shows.
test/savetest: test/savetest.c test/statestub.h $(FS_SOURCES) ../Core/Dialog/SavedataParam.c ../Core/ELF/ParamSFO.c \
	../Core/HLE/sceChnnlsv.c ../Core/Util/SafePath.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -ffunction-sections -fdata-sections -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -Wl,--gc-sections -lpthread -lm -ldl

# The audio decoders and what is in front of them, up to the contexts of sceAtrac.
test/audiotest: test/audiotest.c test/statestub.h ../Core/HW/AudioDecoder.c ../Core/HW/AudioStream.c \
	../Core/HW/BufferQueue.c ../Core/HW/MpegDemux.c ../Core/HLE/AtracCtx.c ../Core/HLE/AtracCtx2.c \
	../Core/Util/AtracTrack.c $(addprefix $(LIBRETROCOMMONDIR)/formats/, \
	aac/raac.c atrac3/ratrac3.c atrac3p/ratrac3p.c mp3/rmp3.c)
	$(CC) -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $(filter %.c,$^) -lm

# Games on the network, against this machine.
test/nettest: test/nettest.c ../Core/HLE/sceNetInet.c ../Core/HLE/sceHttp.c ../Core/HLE/sceNetResolver.c \
	../Core/HLE/sceNet.c ../Core/HLE/sceNp.c ../Core/HLE/InfraDNS.c ../Core/HLE/GameMode.c ../Core/HLE/AdhocServer.c ../Core/HLE/proAdhoc.c ../Core/HLE/NetAdhocCommon.c ../Common/Data/Format/JsonRead.c ../Core/HLE/NetInetConstants.c ../Core/HLE/NetWaits.c ../Core/Util/BlockAllocator.c \
	../Common/Net/WebRequest.c ../Common/Net/NetWait.c ../Common/Net/Resolve.c \
	$(filter-out %/glsym_gl.c %/glsym_es2.c %/rglgen.c %/vulkan_symbol_wrapper.c,$(filter $(LIBRETROCOMMONDIR)/%.c,$(SOURCES_C)))
	$(CC) -O2 $(SOFTGPU_SANITIZE) $(filter -DHAVE_%,$(COREFLAGS)) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^ -lpthread -lm $(if $(filter win%,$(platform)),-lws2_32,-ldl)

# The guest's memory and its mirrors.
test/simdtest: test/simdtest.c ../Common/Math/simd.h
	$(CC) $(CFLAGS) $(LINKOUT)$@ $< -lm

test/memarenatest: test/memarenatest.c ../Common/MemArena.c $(LIBRETROCOMMONDIR)/memmap/memmap.c
	$(CC) -O2 $(SOFTGPU_SANITIZE) -I.. -I../Common -I$(LIBRETROCOMMONDIR)/include -o $@ $^

test/vkheaptest: test/vkheaptest.c ../Common/GPU/Vulkan/VulkanHeap.c ../Common/GPU/Vulkan/VulkanHeap.h
	$(CC) -O2 -std=c89 -isystem .. -o $@ test/vkheaptest.c ../Common/GPU/Vulkan/VulkanHeap.c

test/vk_negotiate: test/vk_negotiate.c
	$(CC) -O2 $(SANITIZE) -I$(LIBRETROCOMMONDIR)/include -I../ext -o $@ $< -ldl

test-tools: $(TARGET) test/codectest test/blocktest test/lrtest test/lrgltest test/atrac3ptest test/mediatest test/gldelayedtest test/sasreverbtest test/leaftest test/audiotest test/memarenatest test/metimetest test/swmathtest test/simdtest test/softjitabitest test/texdecodetest test/texcachetest test/drawenginetest test/gpulisttest test/keymaptest test/indexboundstest test/extlibtest test/tesscachetest test/tesscachetest-asan test/gpustatstest test/gluploadtest test/glrendertest test/videomemtest test/vkvideotest test/vkheaptest test/vkpushtest test/kerneltest test/disctest test/fstest test/iotest test/nettest test/osktest test/savetest test/moduletest test/cputest test/irtest test/jittest test/vertextest test/drawtest test/armemittest test/arm64emittest test/riscvemittest test/loongarch64emittest test/settingstest test/updatertest test/coretest test/vk_negotiate

# Native Windows make cannot spawn one command containing every object and
# dependency sidecar. Static pattern targets keep each deletion command short.
CLEAN_OBJECT_TARGETS := $(addsuffix .clean,$(OBJECTS))
.PHONY: $(CLEAN_OBJECT_TARGETS)
$(CLEAN_OBJECT_TARGETS): %.clean:
	@rm -f $* $*.d $*.deps.json

clean: $(CLEAN_OBJECT_TARGETS)
	rm -f $(TARGET) test/dxstatetest test/dxstatetest.exe test/dxstatetest.o test/readbacktest test/readbacktest.exe test/readbacktest.o ../unittest/TestVideoMemoryHost.o ../unittest/TestVulkanVideoSurface.o $(CURVE_ASAN_OBJECTS) $(addsuffix .d,$(CURVE_ASAN_OBJECTS)) ../unittest/*.o.d test/*.o test/*.o.d test/*.o.deps.json test/codectest test/blocktest test/lrtest test/lrgltest test/atrac3ptest test/mediatest test/gldelayedtest test/sasreverbtest test/leaftest test/audiotest test/memarenatest test/metimetest test/swmathtest test/simdtest test/softjitabitest test/texdecodetest test/texcachetest test/drawenginetest test/gpulisttest test/keymaptest test/indexboundstest test/extlibtest test/tesscachetest test/tesscachetest-asan test/gpustatstest test/gluploadtest test/glrendertest test/videomemtest test/vkvideotest test/vkheaptest test/vkpushtest test/kerneltest test/disctest test/fstest test/iotest test/nettest test/osktest test/savetest test/moduletest test/cputest test/irtest test/jittest test/jittest32 test/vertextest test/drawtest test/armemittest test/riscvemittest test/loongarch64emittest test/arm64emittest test/riscvemittest test/loongarch64emittest test/settingstest test/updatertest test/coretest test/vk_negotiate

.PHONY: clean test-tools

# The tests' own objects outside the core's: unittest/ and the sanitized curve objects too, or a
# header change leaves them built against the old layout.
# An object made when its source was still C++ is made again from the C one.
STALE_OBJECTS := $(patsubst %.d,%,$(shell grep -l '\.cpp:\{0,1\}\( \|$$\)' /dev/null $(wildcard $(patsubst %.c,%.o.d,$(SOURCES_C)) test/*.o.d ../unittest/*.o.d) 2>/dev/null))
ifneq ($(STALE_OBJECTS),)
$(shell rm -f $(STALE_OBJECTS) $(addsuffix .d,$(STALE_OBJECTS)))
endif

-include $(addsuffix .d,$(OBJECTS)) $(wildcard test/*.o.d) $(wildcard ../unittest/*.o.d) $(wildcard $(addsuffix .d,$(CURVE_ASAN_OBJECTS)))

print-%:
	@echo '$*=$($*)'
