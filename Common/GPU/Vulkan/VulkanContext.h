#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <functional>
#include <unordered_map>

#include "Common/Common.h"
#include "Common/Log.h"
#include <wchar.h>  /* before FILE is another name */
#include <streams/file_stream_transforms.h>
#include "Common/GPU/MiscTypes.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/GPU/Vulkan/VulkanPresentation.h"
#include "Common/Thread/MpscQueue.h"
#include "Common/Thread/ParkingLot.h"

enum {
	VULKAN_VENDOR_NVIDIA = 0x000010de,
	VULKAN_VENDOR_INTEL = 0x00008086,   // Haha!
	VULKAN_VENDOR_AMD = 0x00001002,
	VULKAN_VENDOR_ARM = 0x000013B5,  // Mali
	VULKAN_VENDOR_QUALCOMM = 0x00005143,
	VULKAN_VENDOR_IMGTEC = 0x00001010,  // PowerVR
	VULKAN_VENDOR_APPLE = 0x0000106b,  // Apple through MoltenVK
	VULKAN_VENDOR_MESA = 0x00010005, // lavapipe
};

#include "Common/GPU/Vulkan/VulkanHeap.h"

template<class R, class T> inline void ChainStruct(R &root, T *newStruct) {
	newStruct->pNext = root.pNext;
	root.pNext = newStruct;
}

struct VulkanPhysicalDeviceInfo {
	VkFormat preferredDepthStencilFormat;
	bool canBlitToPreferredDepthStencilFormat;
};

class VulkanContext;

// Extremely rough split of capabilities.
enum class PerfClass {
	SLOW,
	FAST,
};

typedef std::function<void(VulkanContext *)> DeleteCallback;

// This is a bit repetitive...
//
// Thread safety: the queueing functions can be called from any thread - the render thread queues
// deletes too (VulkanDescSetPool::Recreate from FlushDescSets). They push onto
// a lock-free MPSC queue. Take() and PerformDeletes() belong to one thread, the main thread, which
// moves the queued items into the per-kind vectors.
class VulkanDeleteList {
	struct BufferWithAlloc {
		VkBuffer buffer;
		vk_heap_alloc_t alloc;
	};
	struct ImageWithAlloc {
		VkImage image;
		vk_heap_alloc_t alloc;
	};

	enum class Kind : uint8_t {
		CMD_POOL, DESC_POOL, SHADER_MODULE, BUFFER, BUFFER_VIEW, IMAGE_VIEW, DEVICE_MEMORY, SAMPLER,
		PIPELINE, PIPELINE_CACHE, RENDER_PASS, FRAMEBUFFER, PIPELINE_LAYOUT, DESC_SET_LAYOUT, QUERY_POOL,
		BUFFER_ALLOC, IMAGE_ALLOC, CALLBACK_FN,
	};
	struct Item {
		Kind kind;
		uint64_t handle;
		vk_heap_alloc_t alloc;
		DeleteCallback callback;
	};

	// Handles are pointers or 64-bit integers depending on the platform.
	template <class H>
	static uint64_t Bits(H h) {
		uint64_t v = 0;
		memcpy(&v, &h, sizeof(h));
		return v;
	}
	template <class H>
	static H FromBits(uint64_t v) {
		H h;
		memcpy(&h, &v, sizeof(h));
		return h;
	}
	template <class H>
	void Push(Kind kind, H &handle) {
		_dbg_assert_(handle != VK_NULL_HANDLE);
		pending_.Push(Item{ kind, Bits(handle), vk_heap_alloc_t{}, nullptr });
		handle = VK_NULL_HANDLE;
	}

public:
	void QueueDeleteDescriptorPool(VkDescriptorPool &pool) { Push(Kind::DESC_POOL, pool); }
	void QueueDeleteShaderModule(VkShaderModule &module) { Push(Kind::SHADER_MODULE, module); }
	void QueueDeleteImageView(VkImageView &imageView) { Push(Kind::IMAGE_VIEW, imageView); }
	void QueueDeleteSampler(VkSampler &sampler) { Push(Kind::SAMPLER, sampler); }
	void QueueDeletePipeline(VkPipeline &pipeline) { Push(Kind::PIPELINE, pipeline); }
	void QueueDeletePipelineCache(VkPipelineCache &pipelineCache) { Push(Kind::PIPELINE_CACHE, pipelineCache); }
	void QueueDeleteRenderPass(VkRenderPass &renderPass) { Push(Kind::RENDER_PASS, renderPass); }
	void QueueDeleteFramebuffer(VkFramebuffer &framebuffer) { Push(Kind::FRAMEBUFFER, framebuffer); }
	void QueueDeletePipelineLayout(VkPipelineLayout &pipelineLayout) { Push(Kind::PIPELINE_LAYOUT, pipelineLayout); }
	void QueueDeleteDescriptorSetLayout(VkDescriptorSetLayout &descSetLayout) { Push(Kind::DESC_SET_LAYOUT, descSetLayout); }
	void QueueCallback(DeleteCallback func) { pending_.Push(Item{ Kind::CALLBACK_FN, 0, vk_heap_alloc_t{}, std::move(func) }); }

	void QueueDeleteBufferAllocation(VkBuffer &buffer, vk_heap_alloc_t &alloc) {
		_dbg_assert_(buffer != VK_NULL_HANDLE);
		pending_.Push(Item{ Kind::BUFFER_ALLOC, Bits(buffer), alloc, nullptr });
		buffer = VK_NULL_HANDLE;
		alloc = vk_heap_alloc_t{};
	}
	void QueueDeleteImageAllocation(VkImage &image, vk_heap_alloc_t &alloc) {
		_dbg_assert_(image != VK_NULL_HANDLE && alloc.memory != VK_NULL_HANDLE);
		pending_.Push(Item{ Kind::IMAGE_ALLOC, Bits(image), alloc, nullptr });
		image = VK_NULL_HANDLE;
		alloc = vk_heap_alloc_t{};
	}

	// Main thread. Moves everything from del into this list.
	void Take(VulkanDeleteList &del);
	void PerformDeletes(VulkanContext *vulkan, vk_heap_t *heap);

private:
	// Does the actual destruction, on a list that's been drained out of the shared one. Returns the count.
	int PerformDeletesInternal(VulkanContext *vulkan, vk_heap_t *heap);
	// Main thread. Sorts the queued items into the vectors below.
	void Collect();

	MpscQueue<Item> pending_;
	std::vector<VkCommandPool> cmdPools_;
	std::vector<VkDescriptorPool> descPools_;
	std::vector<VkShaderModule> modules_;
	std::vector<VkBuffer> buffers_;
	std::vector<BufferWithAlloc> buffersWithAllocs_;
	std::vector<VkBufferView> bufferViews_;
	std::vector<ImageWithAlloc> imagesWithAllocs_;
	std::vector<VkImageView> imageViews_;
	std::vector<VkDeviceMemory> deviceMemory_;
	std::vector<VkSampler> samplers_;
	std::vector<VkPipeline> pipelines_;
	std::vector<VkPipelineCache> pipelineCaches_;
	std::vector<VkRenderPass> renderPasses_;
	std::vector<VkFramebuffer> framebuffers_;
	std::vector<VkPipelineLayout> pipelineLayouts_;
	std::vector<VkDescriptorSetLayout> descSetLayouts_;
	std::vector<VkQueryPool> queryPools_;
	std::vector<DeleteCallback> callbacks_;
	int deleteCount_ = 0;
};

// VulkanContext manages the device, and deferred deletion of objects.
class VulkanContext {
public:
	VulkanContext();
	~VulkanContext();

	// The instance is the frontend's, which also destroys it.
	VkResult CreateInstanceExternal(VkInstance instance);
	void DestroyInstance();

	int GetBestPhysicalDevice() const;

	bool EnableDeviceExtension(const char *extension, uint32_t coreVersion);

	// Was previously two functions, ChooseDevice and CreateDevice.
	// extraDeviceExtensions/extraRequiredFeatures let a host application (e.g. libretro) merge in extra
	// requirements it needs on top of what PPSSPP would normally request, without needing to intercept
	// the underlying vkCreateDevice call.
	VkResult CreateDevice(int physical_device,
		const std::vector<const char *> &extraDeviceExtensions = {},
		const VkPhysicalDeviceFeatures *extraRequiredFeatures = nullptr,
		VkDevice (*createDevice)(VkPhysicalDevice, void *, const VkDeviceCreateInfo *) = nullptr,
		void *createDeviceUser = nullptr);

	// Some host applications (e.g. a libretro frontend, per its create_device contract) take over
	// responsibility for eventually destroying the VkDevice once we've handed it back to them, even
	// though we're the one that called vkCreateDevice. Call this after CreateDevice() succeeds in that
	// case - DestroyDevice() will still run all our own device-resource cleanup, just skip the final
	// vkDestroyDevice call.
	void SetDeviceExternallyOwned() { ownsDevice_ = false; }

	const std::string &InitError() const { return init_error_; }

	VkDevice GetDevice() const { return device_; }

	VulkanDeleteList &Delete() { return globalDeleteList_; }

	void DestroyDevice();

	void PerformPendingDeletes();
	void WaitUntilQueueIdle();

	// Utility functions for shorter code
	VkFence CreateFence(bool presignalled);
	bool CreateShaderModule(const std::vector<uint32_t> &spirv, VkShaderModule *shaderModule);

	void BeginFrame();
	void EndFrame();

	bool MemoryTypeFromProperties(uint32_t typeBits, VkFlags requirements_mask, uint32_t *typeIndex);

	VkPhysicalDevice GetPhysicalDevice(int n) const {
		return physical_devices_[n];
	}
	VkPhysicalDevice GetCurrentPhysicalDevice() const {
		return physical_devices_[physical_device_];
	}
	int GetCurrentPhysicalDeviceIndex() const {
		return physical_device_;
	}
	int GetNumPhysicalDevices() const {
		return (int)physical_devices_.size();
	}

	VkQueue GetGraphicsQueue() const {
		return gfx_queue_;
	}

	int GetGraphicsQueueFamilyIndex() const {
		return graphics_queue_family_index_;
	}

	// Only valid to call after CreateDevice() has succeeded.
	bool ChooseGraphicsQueueWithoutSurface();

	struct PhysicalDeviceProps {
		VkPhysicalDeviceProperties properties;
		VkPhysicalDevicePushDescriptorPropertiesKHR pushDescriptorProperties;
		VkPhysicalDeviceExternalMemoryHostPropertiesEXT externalMemoryHostProperties;
		VkPhysicalDeviceDepthStencilResolveProperties depthStencilResolve;
	};

	struct AllPhysicalDeviceFeatures {
		VkPhysicalDeviceFeatures standard;
		VkPhysicalDeviceMultiviewFeatures multiview;
		VkPhysicalDeviceProvokingVertexFeaturesEXT provokingVertex;
		VkPhysicalDeviceScalarBlockLayoutFeatures scalarBlockLayout;
	};

	const PhysicalDeviceProps &GetPhysicalDeviceProperties(int i = -1) const {
		if (i < 0)
			i = GetCurrentPhysicalDeviceIndex();
		return physicalDeviceProperties_[i];
	}

	const VkQueueFamilyProperties &GetQueueFamilyProperties(int family) const {
		return queueFamilyProperties_[family];
	}

	VkResult GetDeviceExtensionList(std::vector<VkExtensionProperties> *extensions);

	struct PhysicalDeviceFeatures {
		AllPhysicalDeviceFeatures available{};
		AllPhysicalDeviceFeatures enabled{};
	};

	const std::vector<const char *> &GetDeviceExtensionsEnabled() const {
		return device_extensions_enabled_;
	}

	const PhysicalDeviceFeatures &GetDeviceFeatures() const { return deviceFeatures_; }
	const VulkanPhysicalDeviceInfo &GetDeviceInfo() const { return deviceInfo_; }

	int GetInflightFrames() const {
		// out of MAX_INFLIGHT_FRAMES.
		return inflightFrames_;
	}

	// Don't call while a frame is in progress.
	void UpdateInflightFrames(int n);

	int GetCurFrame() const {
		return curFrame_;
	}

	VkFormat GetSwapchainFormat() const { return presentation_ ? presentation_->GetFormat() : VK_FORMAT_UNDEFINED; }

	// Where the frames go (see VulkanPresentation.h). There are no backbuffers without it.
	void SetPresentation(std::unique_ptr<VulkanPresentation> presentation) { presentation_ = std::move(presentation); }
	VulkanPresentation *GetPresentation() const { return presentation_.get(); }

	VkImageLayout GetPresentLayout() const {
		return presentation_->GetPresentLayout();
	}

	// Wrap every real vkQueueSubmit/vkQueueWaitIdle call with these - no-ops unless a presentation backend
	// that shares its VkQueue with another owner (e.g. libretro) is active.
	void LockQueue() { if (presentation_) presentation_->LockQueue(); }
	void UnlockQueue() { if (presentation_) presentation_->UnlockQueue(); }
	void PrepareSubmit(VkSubmitInfo &submitInfo) { if (presentation_) presentation_->PrepareSubmit(submitInfo); }

	int GetBackbufferWidth() { return (int)(presentation_ ? presentation_->GetExtent().width : 0); }
	int GetBackbufferHeight() { return (int)(presentation_ ? presentation_->GetExtent().height : 0); }

	// 1 for no frame overlap and thus minimal latency but worst performance.
	// 2 is an OK compromise, while 3 performs best but risks slightly higher latency.
	enum {
		MAX_INFLIGHT_FRAMES = 3,
	};

	const VulkanExtensions &Extensions() { return extensionsLookup_; }

	PerfClass DevicePerfClass() const {
		return devicePerfClass_;
	}

	// Device memory. Owned by the thread that records frames, like the delete lists' drain.
	vk_heap_t *Heap() {
		return &heap_;
	}

	u32 InstanceApiVersion() const {
		return vulkanInstanceApiVersion_;
	}

	u32 DeviceApiVersion() const {
		return vulkanDeviceApiVersion_;
	}

private:

	VkInstance instance_ = VK_NULL_HANDLE;
	VkDevice device_ = VK_NULL_HANDLE;
	VkQueue gfx_queue_ = VK_NULL_HANDLE;
	u32 vulkanInstanceApiVersion_ = 0;
	u32 vulkanDeviceApiVersion_ = 0;

	// False when it is the frontend that destroys it.
	bool ownsDevice_ = true;

	std::string init_error_;

	std::vector<const char *> device_extensions_enabled_;
	std::vector<VkExtensionProperties> device_extension_properties_;
	VulkanExtensions extensionsLookup_{};

	std::vector<VkPhysicalDevice> physical_devices_;

	int physical_device_ = -1;

	uint32_t graphics_queue_family_index_ = -1;
	std::vector<PhysicalDeviceProps> physicalDeviceProperties_;
	std::vector<VkQueueFamilyProperties> queueFamilyProperties_;

	VkPhysicalDeviceMemoryProperties memory_properties_{};

	// Custom collection of things that are good to know
	VulkanPhysicalDeviceInfo deviceInfo_{};

	PerfClass devicePerfClass_ = PerfClass::SLOW;

	int inflightFrames_ = MAX_INFLIGHT_FRAMES;

	struct FrameData {
		FrameData() {}
		VulkanDeleteList deleteList;
	};
	FrameData frame_[MAX_INFLIGHT_FRAMES];
	int curFrame_ = 0;

	// At the end of the frame, this is copied into the frame's delete list, so it can be processed
	// the next time the frame comes around again.
	VulkanDeleteList globalDeleteList_;

	std::unique_ptr<VulkanPresentation> presentation_;

	uint32_t queue_count = 0;

	PhysicalDeviceFeatures deviceFeatures_;

	std::vector<VkCommandBuffer> cmdQueue_;

	vk_heap_t heap_{};
	bool heapReady_ = false;
};

enum class GLSLVariant {
	VULKAN,
	GL140,
	GLES300,
};

// Compiled SPIR-V, keyed on the GLSL source, stage and variant, so that a shader compiled in an earlier
// run can reuse the specialized shader binary.
//
// Lookup and Insert are lock-free and can run on any thread. Lookups read a published table; inserts
// queue up and join the table at the next Write or SaveIfDirty. The other calls are for one thread
// at a time (the GPU thread that owns the cache).
class SPIRVCache {
public:
	SPIRVCache();
	~SPIRVCache();

	bool Lookup(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source, std::vector<uint32_t> *spirv);
	void Insert(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source, const std::vector<uint32_t> &spirv);
	void Clear();

	// For a cache stored inside another file. Read replaces the contents; Write can skip entries that
	// haven't been looked up or inserted since, so that ones nothing uses anymore age out.
	bool Read(FILE *f);
	bool Write(FILE *f, bool onlyUsed);

private:
	// The source length along with the hash makes a collision, which would hand a shader the wrong
	// SPIR-V, far less likely than a 32-bit hash alone.
	struct Key {
		uint32_t hash;
		uint32_t length;
		bool operator==(const Key &other) const { return hash == other.hash && length == other.length; }
	};
	struct KeyHash {
		size_t operator()(const Key &key) const { return key.hash; }
	};
	struct Entry {
		Entry() { retro_atomic_int_init(&used, 0); }
		std::vector<uint32_t> spirv;
		retro_atomic_int_t used;
	};
	typedef std::unordered_map<Key, Entry *, KeyHash> Table;
	struct PendingEntry {
		Key key;
		Entry *entry;
	};

	static Key MakeKey(VkShaderStageFlagBits stage, GLSLVariant variant, const char *source);
	static void FreeTable(Table *table);
	const Table *Current() const;
	// Publishes table, waits out readers of the old one, then frees the entries in retired.
	void Publish(Table *table, std::vector<Entry *> &retired);
	// Moves pending inserts into the table.
	void Merge();
	bool ReadTable(FILE *f, Table *table);

	retro_atomic_ptr_t table_;
	ReaderGate gate_;
	MpscQueue<PendingEntry> pending_;
};

// For thin3d's and other fixed shaders. Game shaders use a cache of their own, stored with the rest of
// the game's shader cache.
extern SPIRVCache g_spirvCache;

// Resolves checked-in shader programs and patches their specialization defaults. No compiler is linked.
// From the bank (BuiltinVulkanShaders.h). False if it isn't there, and spirv stays as it is.
bool LookupBuiltinVulkanShader(VkShaderStageFlagBits stage, const char *source, std::vector<uint32_t> &spirv);
bool GLSLtoSPV(const VkShaderStageFlagBits shader_type, const char *sourceCode, GLSLVariant variant, std::vector<uint32_t> &spirv, std::string *errorMessage, SPIRVCache *cache = nullptr);

const char *VulkanFormatToString(VkFormat format);
const char *VulkanPresentModeToString(VkPresentModeKHR presentMode);
const char *VulkanImageLayoutToString(VkImageLayout imageLayout);

std::string FormatAPIVersion(u32 version);

// Simple heuristic.
bool IsHashMaliDriverVersion(const VkPhysicalDeviceProperties &props);

