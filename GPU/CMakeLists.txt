set(GPUArch)
list(APPEND GPUArch
	Common/VertexDecoderArm.cpp
	Common/VertexDecoderArm64.cpp
	Common/VertexDecoderX86.c
	Software/DrawPixelX86.c
	Software/SamplerX86.c
	Common/VertexDecoderRiscV.cpp
	Common/VertexDecoderLoongArch64.cpp
)

set(GPU_GLES
	GLES/StencilBufferGLES.cpp
	GLES/GPU_GLES.cpp
	GLES/GPU_GLES.h
	GLES/FragmentTestCacheGLES.cpp
	GLES/FragmentTestCacheGLES.h
	GLES/FramebufferManagerGLES.cpp
	GLES/FramebufferManagerGLES.h
	GLES/ShaderManagerGLES.cpp
	GLES/ShaderManagerGLES.h
	GLES/StateMappingGLES.cpp
	GLES/StateMappingGLES.h
	GLES/TextureCacheGLES.cpp
	GLES/TextureCacheGLES.h
	GLES/DrawEngineGLES.cpp
	GLES/DrawEngineGLES.h
)

set(GPU_VULKAN
	Vulkan/DrawEngineVulkan.cpp
	Vulkan/DrawEngineVulkan.h
	Vulkan/MotionPassShaders.h
	Vulkan/MotionPassVulkan.cpp
	Vulkan/MotionPassVulkan.h
	Vulkan/FramebufferManagerVulkan.cpp
	Vulkan/FramebufferManagerVulkan.h
	Vulkan/GPU_Vulkan.cpp
	Vulkan/GPU_Vulkan.h
	Vulkan/PipelineManagerVulkan.cpp
	Vulkan/PipelineManagerVulkan.h
	Vulkan/ShaderManagerVulkan.cpp
	Vulkan/ShaderManagerVulkan.h
	Vulkan/StateMappingVulkan.cpp
	Vulkan/StateMappingVulkan.h
	Vulkan/TextureCacheVulkan.cpp
	Vulkan/TextureCacheVulkan.h
	Vulkan/VulkanUtil.cpp
	Vulkan/VulkanUtil.h
)

set(GPU_D3D11
	D3D11/DrawEngineD3D11.cpp
	D3D11/DrawEngineD3D11.h
	D3D11/FramebufferManagerD3D11.cpp
	D3D11/FramebufferManagerD3D11.h
	D3D11/GPU_D3D11.cpp
	D3D11/GPU_D3D11.h
	D3D11/D3D11Util.cpp
	D3D11/D3D11Util.h
	D3D11/ShaderManagerD3D11.cpp
	D3D11/ShaderManagerD3D11.h
	D3D11/StateMappingD3D11.cpp
	D3D11/StateMappingD3D11.h
	D3D11/TextureCacheD3D11.cpp
	D3D11/TextureCacheD3D11.h
)

set(GPU_D3D12
	D3D12/DrawEngineD3D12.cpp
	D3D12/DrawEngineD3D12.h
	D3D12/FramebufferManagerD3D12.h
	D3D12/GPU_D3D12.cpp
	D3D12/GPU_D3D12.h
	D3D12/PipelineManagerD3D12.cpp
	D3D12/PipelineManagerD3D12.h
	D3D12/ShaderManagerD3D12.cpp
	D3D12/ShaderManagerD3D12.h
	D3D12/TextureCacheD3D12.cpp
	D3D12/TextureCacheD3D12.h
	D3D12/psp_d3d12_game.c
	D3D12/psp_d3d12_game.h
	D3D12/psp_d3d12_motion.c
	D3D12/psp_d3d12_motion.h
	D3D12/psp_d3d12_motion_shaders.h
)

# We build Vulkan even on Apple to avoid annoying build differences.
set(GPU_IMPLS ${GPU_GLES} ${GPU_VULKAN})
if(WIN32)
	list(APPEND GPU_IMPLS ${GPU_D3D11} ${GPU_D3D12}
		Directx9/DrawEngineDX9.cpp
		Directx9/FramebufferManagerDX9.cpp
		Directx9/GPU_DX9.cpp
		Directx9/ShaderManagerDX9.cpp
		Directx9/StateMappingDX9.cpp
		Directx9/TextureCacheDX9.cpp)
endif()

set(GPU_SOURCES
	${GPUArch}
	${GPU_IMPLS}
	${GPU_NEON}
	Common/Draw2D.cpp
	Common/Draw2D.h
	Common/DepthBufferCommon.cpp
	Common/BoundingBox.c
	Common/BoundingBox.h
	Common/DisplayRect.c
	Common/DisplayRect.h
	Common/Draw2DShaders.c
	Common/Draw2DShaders.h
	Common/ShaderBindings.h
	Vulkan/SpecializedShaders.c
	Vulkan/SpecializedShaders.h
	Common/DepthRaster.c
	Common/DepthRaster.h
	Common/TextureShaderInfo.c
	Common/TextureShaderInfo.h
	Common/TextureShaderCommon.cpp
	Common/TextureShaderCommon.h
	Common/DepalettizeShaderCommon.c
	Common/DepalettizeShaderCommon.h
	Common/FragmentShaderGenerator.c
	Common/FragmentShaderGenerator.h
	Common/VertexShaderGenerator.c
	Common/VertexShaderGenerator.h
	Common/FramebufferManagerCommon.cpp
	Common/FramebufferManagerCommon.h
	Common/GPUDebugInterface.cpp
	Common/GPUDebugInterface.h
	Common/GPUStateUtils.c
	Common/GPUStateUtils.h
	Common/DrawEngineCommon.cpp
	Common/DrawEngineCommon.h
	Common/PresentationCommon.cpp
	Common/PresentationCommon.h
	Common/ShaderId.c
	Common/ShaderId.h
	Common/ShaderUniforms.c
	Common/ShaderUniforms.h
	Common/temporal_upscaler.c
	Common/temporal_upscaler.h
	Common/ShaderCommon.h
	Common/SplineCommon.c
	Common/SplineCommon.h
	Common/StencilCommon.cpp
	Common/SoftwareTransformCommon.c
	Common/SoftwareTransformCommon.h
	Common/VertexDecoderCommon.c
	Common/VertexDecoderCommon.h
	Common/VertexDecoderHandwritten.c
	Common/VertexDecoderHandwritten.h
	Common/VertexDecoderJitCache.h
	Common/DirtyFlags.h
	Common/TransformCommon.c
	Common/TransformedVertex.h
	Common/TransformCommon.h
	Common/IndexGenerator.c
	Common/IndexGenerator.h
	Common/ImageCommon.h
	Common/TextureDecoder.cpp
	Common/TextureDecoder.h
	Common/TextureCacheCommon.cpp
	Common/TextureCacheCommon.h
	Common/TextureScalerCommon.cpp
	Common/TextureScalerCommon.h
	Common/TextureReplacer.c
	Common/TextureReplacer.h
	Common/ReplacedTexture.c
	Common/TexturePack.c
	Common/TexturePack.h
	Common/Ktx2.cpp
	Common/Ktx2.h
	Common/TextureDecoderC.h
	Common/ReplacedTexture.h
	Debugger/Playback.cpp
	Debugger/RecordFormat.h
	ge_constants.h
	GeConstants.c
	DisplayList.h
	GPUDefinitions.h
	GPU.cpp
	GPU.h
	GPUCommon.cpp
	GPUCommon.h
	GPUCommonHW.cpp
	GPUCommonHW.h
	GPUState.c
	GPUState.h
	Software/BinManager.c
	Software/BinManager.h
	Software/Clipper.c
	Software/Clipper.h
	Software/DrawPixel.c
	Software/DrawPixel.h
	Software/FuncId.c
	Software/FuncId.h
	Software/GEMath.c
	Software/GEMath.h
	Software/Lighting.c
	Software/Lighting.h
	Software/Rasterizer.c
	Software/Rasterizer.h
	Software/RasterizerRectangle.c
	Software/RasterizerRectangle.h
	Software/Sampler.c
	Software/Sampler.h
	Software/SoftJit.c
	Software/SoftJit.h
	Software/SoftGpu.cpp
	Software/SoftGpu.h
	Software/TransformUnit.c
	Software/TransformUnit.h
)

# GPU has a genuine two-way dependency with Core (Core/System.c calls gpu_start(), while
# all of GPU/ calls back into Core for Memory/Config/CoreTiming/etc). An OBJECT library's
# object files are always included wherever it's consumed rather than being lazily pulled
# from an archive, which sidesteps the GNU ld single-pass archive-ordering problem a normal
# two-way STATIC dependency would hit. Core links this PUBLICLY so consumers of Core get it.
add_library(GPU OBJECT ${GPU_SOURCES})
target_compile_features(GPU PUBLIC cxx_std_17)

setup_target_project(GPU GPU)

# The only direct external dependencies of GPU/ itself (as opposed to Common/GPU/*, which
# already carries its own GL/Vulkan loader abstractions): raw gl*() calls in GPU/GLES, rzstd
# calls in GPU/Debugger/Record.cpp and Playback.cpp.
target_link_libraries(GPU PUBLIC ${OPENGL_LIBRARIES} ${X11_LIBRARIES} libretro-common)
