#pragma once

#include <string>

#include "GPUCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/ShaderCommon.h"

class StringWriter;

// Shared GPUCommon implementation for the HW backends.
// Things that are irrelevant for SoftGPU should live here.
class GPUCommonHW : public GPUCommon {
public:
	GPUCommonHW(GraphicsContext *gfxCtx, DrawContext *draw);
	~GPUCommonHW() override;

	// This can fail, and if so no render pass is active.
	void SetCurFramebufferDirty(bool dirty) override { curFramebufferDirty_ = dirty; }
	void PrepareCopyDisplayToOutput() override;
	void CopyDisplayToOutput() override;
	void DoState(PointerWrap *p) override;
	std::vector<DrawnFramebuffer> GetDrawnFramebuffers() const override;
	void SetLostFramebuffers(const std::vector<DrawnFramebuffer> &lost) override;
	void DeviceLost() override;
	void DeviceRestore(DrawContext *draw) override;
	void ContinueHostFrame() override;

	u32 CheckGPUFeatures() const override;

	framebuffer_manager_t *GetFramebufferManagerCommon() override {
		return framebufferManager_;
	}
	struct texture_cache *GetTextureCacheCommon() override {
		return textureCache_;
	}

	// Using string because it's generic - makes no assumptions on the size of the shader IDs of this backend.

	void SetDisplayFramebuffer(u32 framebuf, u32 stride, GEBufferFormat format) override;
	void InvalidateCache(u32 addr, int size, GPUInvalidationType type) override;

	u32 DrawSync(int mode) override;
	int ListSync(int listid, int mode) override;

	bool FramebufferDirty() override;
	bool FramebufferReallyDirty() override;

	void Execute_VertexTypeSkinning(u32 op, u32 diff);

	void Execute_Prim(u32 op, u32 diff);
	void Execute_Bezier(u32 op, u32 diff);
	void Execute_Spline(u32 op, u32 diff);
	void Execute_BlockTransferStart(u32 op, u32 diff);

	void Execute_TexSize0(u32 op, u32 diff);
	void Execute_TexLevel(u32 op, u32 diff);
	void Execute_LoadClut(u32 op, u32 diff);

	void Execute_WorldMtxNum(u32 op, u32 diff);
	void Execute_WorldMtxData(u32 op, u32 diff);
	void Execute_ViewMtxNum(u32 op, u32 diff);
	void Execute_ViewMtxData(u32 op, u32 diff);
	void Execute_ProjMtxNum(u32 op, u32 diff);
	void Execute_ProjMtxData(u32 op, u32 diff);
	void Execute_TgenMtxNum(u32 op, u32 diff);
	void Execute_TgenMtxData(u32 op, u32 diff);
	void Execute_BoneMtxNum(u32 op, u32 diff);
	void Execute_BoneMtxData(u32 op, u32 diff);

	void Execute_TexFlush(u32 op, u32 diff);

	// TODO: Have these return an error code if they jump to a bad address. If bad, stop the FastRunLoop.
	typedef void (GPUCommonHW::*CmdFunc)(u32 op, u32 diff);

	void FastRunLoop(DisplayList &list) override;
	void ExecuteOp(u32 op, u32 diff) override;

	bool PresentedThisFrame() const override;

private:
	void CheckDepthUsage(VirtualFramebuffer *vfb) override;
	void CheckFlushOp(int cmd, u32 diff);

protected:
	framebuffer_manager_t framebuffers_{};

	// Where the shaders of the running game are kept. Not Valid() if it has no ID. Makes the directory.
	static std::string ShaderCachePath(const char *extension);

	void UpdateCmdInfo() override;

	void PreExecuteOp(u32 op, u32 diff) override;
	void ClearCacheNextFrame() override;

	// Needs to be called on GPU thread, not reporting thread.
	void UpdateMSAALevel(DrawContext *draw) override;

	void CheckDisplayResized() override;
	void CheckRenderResized() override;
	void CheckConfigChanged() override;

	u32 CheckGPUFeaturesLate(u32 features) const;

	int msaaLevel_ = 0;
	ShaderManagerCommon *shaderManager_ = nullptr;
	bool curFramebufferDirty_ = false;
};
