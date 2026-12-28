if(WIN32)
	set(CommonD3D9
		GPU/D3D9/D3D9ShaderCode.c
		GPU/D3D9/D3D9ShaderCode.h
		GPU/D3D9/D3D9StateCache.cpp
		GPU/D3D9/D3DCompilerLoader.c
		GPU/D3D9/thin3d_d3d9.cpp)
	set(CommonD3D
		GPU/D3D11/thin3d_d3d11.cpp
		GPU/D3D12/D3D12ShaderBank.c
		GPU/D3D12/D3D12ShaderBank.h
		GPU/D3D12/psp_d3d12.c
		GPU/D3D12/psp_d3d12.h
		GPU/D3D12/thin3d_d3d12.cpp
	)
endif()

# The UI framework, the HTTP/WebSocket servers, the path browser and the Windows console
# are for the headless tools; libretro/Makefile.common leaves them out of the core too.
set(CommonNonLibretro)

add_library(Common STATIC
	ABI.cpp
	ABI.h
	CPUDetect.cpp
	CPUDetect.h
	Thunk.cpp
	Thunk.h
	x64Emitter.cpp
	x64Emitter.h
	ArmCPUDetect.cpp
	ArmEmitter.h
	ArmEmitter.cpp
	Arm64Emitter.h
	Arm64Emitter.cpp
	ArmEmitter.h
	ArmEmitter.cpp
	RiscVCPUDetect.cpp
	RiscVEmitter.cpp
	RiscVEmitter.h
	LoongArchCPUDetect.cpp
	LoongArch64Emitter.cpp
	LoongArch64Emitter.h
	${CommonD3D}
	${CommonD3D9}
	${CommonNonLibretro}
	Serialize/Serializer.cpp
	Serialize/Serializer.h
	Serialize/SerializeFuncs.h
	Serialize/SerializeList.h
	Serialize/SerializeMap.h
	Serialize/SerializeSet.h
	Data/Collections/Hashmaps.h
	Data/Collections/TinySet.h
	Data/Collections/FastVec.h
	Data/Color/RGBAUtil.c
	Data/Color/RGBAUtil.h
	Data/Convert/ColorConv.c
	Data/Convert/ColorConv.h
	Data/Convert/SmallDataConvert.h
	Data/Encoding/Inflate.c
	Data/Encoding/Inflate.h
	Data/Encoding/Utf8Char.c
	Data/Encoding/Utf8Char.h
	Data/Format/IniRead.c
	Data/Format/IniRead.h
	Data/Format/JsonRead.h
	Data/Format/JsonRead.c
	Data/Format/DDSLoad.h
	Data/Format/JPEG.c
	Data/Format/SnappyDecode.c
	Data/Format/SnappyDecode.h
	Data/Hash/CityHash64.c
	Data/Hash/CityHash64.h
	Data/Format/JPEG.h
	Data/Format/PNGLoad.c
	Data/Format/PNGLoad.h
	Data/Format/ZIMLoad.c
	Data/Format/ZIMLoad.h
	Data/Text/Translate.c
	Data/Text/Translate.h
	Data/Text/StringWriter.h
	Data/Random/MersenneTwister.c
	Data/Random/MersenneTwister.h
	Data/Random/Rng.h
	File/VFS/AssetC.h
	File/VFS/VFS.h
	File/VFS/Asset.c
	File/VFS/ZipFileReader.cpp
	File/VFS/ZipFileReader.h
	File/VFS/DirectoryReader.cpp
	File/VFS/DirectoryReader.h
	File/HostFile.c
	File/HostFile.h
	File/Path.h
	File/Path.cpp
	File/FileUtil.cpp
	File/PositionalFile.c
	File/PositionalFile.h
	File/FileUtil.h
	File/DirListing.cpp
	File/DirListing.h
	GPU/GraphicsContext.h
	GPU/DataFormat.h
	GPU/MiscTypes.h
	GPU/thin3d.cpp
	GPU/thin3d.h
	GPU/thin3d_create.h
	GPU/Shader.cpp
	GPU/Vulkan/BuiltinVulkanShaders.cpp
	GPU/Vulkan/BuiltinVulkanShaders.h
	GPU/Vulkan/BuiltinShaders.inl
	GPU/Shader.h
	GPU/ShaderWriter.cpp
	GPU/ShaderWriter.h
	GPU/OpenGL/GLCommon.h
	GPU/OpenGL/GLDebugLog.cpp
	GPU/OpenGL/GLDebugLog.h
	GPU/OpenGL/gl3stub.c
	GPU/OpenGL/gl3stub.h
	GPU/OpenGL/GLExtra.c
	GPU/OpenGL/GLExtra.h
	GPU/OpenGL/GLFeatures.cpp
	GPU/OpenGL/GLFeatures.h
	GPU/OpenGL/GLFrameData.cpp
	GPU/OpenGL/GLFrameData.h
	GPU/OpenGL/thin3d_gl.cpp
	GPU/OpenGL/GLMemory.cpp
	GPU/OpenGL/GLMemory.h
	GPU/OpenGL/GLRenderManager.cpp
	GPU/OpenGL/GLRenderManager.h
	GPU/OpenGL/GLQueueRunner.cpp
	GPU/OpenGL/GLQueueRunner.h
	GPU/OpenGL/DataFormatGL.cpp
	GPU/OpenGL/DataFormatGL.h
	GPU/Vulkan/VulkanBarrier.cpp
	GPU/Vulkan/VulkanBarrier.h
	GPU/Vulkan/VulkanDebug.cpp
	GPU/Vulkan/VulkanDebug.h
	GPU/Vulkan/VulkanContext.cpp
	GPU/Vulkan/VulkanContext.h
	GPU/Vulkan/FixedSPIRVCache.h
	GPU/Vulkan/VulkanDescSet.cpp
	GPU/Vulkan/VulkanDescSet.h
	GPU/Vulkan/VulkanFramebuffer.cpp
	GPU/Vulkan/VulkanFramebuffer.h
	GPU/Vulkan/VulkanVideoSurface.cpp
	GPU/Vulkan/VulkanVideoSurface.h
	GPU/Vulkan/VulkanVideoSurfaceSpv.h
	GPU/Vulkan/VulkanImage.cpp
	GPU/Vulkan/VulkanImage.h
	GPU/Vulkan/VulkanLoader.cpp
	GPU/Vulkan/VulkanLoader.h
	GPU/Vulkan/VulkanMemory.cpp
	GPU/Vulkan/VulkanMemory.h
	GPU/Vulkan/VulkanHeap.c
	GPU/Vulkan/VulkanHeap.h
	GPU/Vulkan/thin3d_vulkan.cpp
	GPU/Vulkan/VulkanRenderManager.cpp
	GPU/Vulkan/VulkanRenderManager.h
	GPU/Vulkan/VulkanQueueRunner.cpp
	GPU/Vulkan/VulkanQueueRunner.h
	GPU/Vulkan/VulkanFrameData.cpp
	GPU/Vulkan/VulkanFrameData.h
	GPU/Vulkan/VulkanPresentation.h
	GPU/Vulkan/VulkanGraphicsContext.cpp
	Math/SIMDHeaders.h
	Math/SIMDHeaders.h
	Math/lin/matrix4x4.cpp
	Math/lin/matrix4x4.h
	Math/lin/vec3.h
	Math/float_util.h
	Math/math_util.h
	Net/WebRequest.c
	Net/WebRequest.h
	Net/NetWait.c
	Net/NetWait.h
	Net/Resolve.c
	Net/Resolve.h
	Net/SocketCompat.h
	System/AudioOutput.h
	System/System.h
	System/OSD.c
	System/OSD.h
	Thread/Channel.h
	Thread/ParkingLot.cpp
	Thread/ParkingLot.h
	Thread/Thread.cpp
	Thread/Thread.h
	Thread/Promise.h
	Thread/ThreadUtil.c
	Thread/ThreadUtil.h
	Thread/Workers.c
	BitScan.h
	BitSet.h
	CodeBlock.h
	Common.h
	CommonFuncs.h
	CommonTypes.h
	FakeEmitter.h
	FakeCPUDetect.cpp
	ExceptionHandler.c
	ExceptionHandler.h
	HostClock.h
	Log.h
	Log.c
	LogOnce.c
	LogOnce.h
	MemArena.c
	MemArenaDarwin.c
	MemArenaHorizon.c
	MemoryUtil.cpp
	MemoryUtilHorizon.cpp
	SwitchMemory.c
	SwitchMemory.h
	MemoryUtil.h
	StringUtils.cpp
	StringUtils.h
	${CommonNonLibretro}
)

setup_target_project(Common Common)

if(IOS)
	target_compile_definitions(Common PUBLIC GLES_SILENCE_DEPRECATION)
endif()


if(SDL_LIB_TARGET AND TARGET SDL3::Headers)
	target_link_libraries(Common SDL3::Headers)
endif()


target_compile_definitions(Common PRIVATE Z7_CRC_NUM_TABLES=1)

# The GL 1.1 entry points Common's OpenGL code calls directly.
target_link_libraries(Common ${OPENGL_LIBRARIES})


if(WIN32)
	target_link_libraries(Common winmm dsound dxguid d2d1 dwrite d3d11 Version dbghelp)
endif()

target_link_libraries(Common basis_universal libretro-common ${RT_LIB} ${ATOMIC_LIB})
