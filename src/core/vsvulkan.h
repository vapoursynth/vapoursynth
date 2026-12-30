/*
* Copyright (c) 2026 Fredrik Mellbin
*
* This file is part of VapourSynth.
*
* VapourSynth is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* VapourSynth is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with VapourSynth; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*/

#ifndef VSVULKAN_H
#define VSVULKAN_H

#include "VSVulkan4.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/* Prints the message and terminates: the shape VS_FATAL_ERROR has, for the contract violations
   this layer detects, without pulling the core header into the Vulkan files. */
[[noreturn]] void vulkanFatal(const char *message);

/* Owns whatever the entry points were reached through, and the entry points themselves. A device
   object will hold one of these; nothing here knows about instances or devices beyond needing the
   handles passed in, so it can be built and tested on its own. */
class VSVulkanLoader {
public:
    VSVulkanLoader() = default;
    ~VSVulkanLoader();
    VSVulkanLoader(const VSVulkanLoader &) = delete;
    VSVulkanLoader &operator=(const VSVulkanLoader &) = delete;

    /* Opens the platform loader and resolves the global entry points. */
    bool initialize(std::string &errorMessage);

    /* The same, but reusing an entry point supplied from outside instead of opening the
       platform loader, which is what lets the test harness drive the whole loader against
       fake function pointers. */
    bool initialize(PFN_vkGetInstanceProcAddr getInstanceProcAddr, std::string &errorMessage);

    /* Called once the instance exists, then once the device does. Splitting them is not optional:
       instance level entry points cannot be resolved before there is an instance, and device
       level ones resolved through the instance would go through the dispatch trampoline. */
    bool loadInstance(VkInstance instance, std::string &errorMessage);
    bool loadDevice(VkDevice device, std::string &errorMessage);

    const VSVulkanFunctions &functions() const { return vk; }
    PFN_vkGetInstanceProcAddr getInstanceProcAddr() const { return getInstanceProcAddrFn; }

    /* Reports what the loader itself supports, which bounds what an instance may ask for.
       A device reports its own, possibly lower, version separately. */
    bool checkInstanceVersion(uint32_t required, uint32_t &found, std::string &errorMessage) const;

private:
    void closeLibrary();

    /* Value initialized since the public struct, being C, cannot default its members. */
    VSVulkanFunctions vk = {};
    PFN_vkGetInstanceProcAddr getInstanceProcAddrFn = nullptr;
    void *library = nullptr;     /* null when the entry point came from outside */
};

/* Features switched on at device creation. One list expanded both into the availability check
   and into the enable chain so the two cannot drift apart; the number picks which
   VkPhysicalDeviceVulkanNNFeatures struct the member lives in. A required feature missing makes
   the device unusable; an optional one is enabled when present and exposed as a capability.

   Every REQUIRED entry is mandatory for a conformant implementation of the Vulkan version
   noted beside it, so requiring them costs no hardware beyond the 1.4 gate itself. The list is
   maximal within that rule, being the baseline plugin kernels may target as published in
   VSVulkan4.h; additions after release need an API version bump plugins can gate on. It covers
   the mandatory features a compute plugin can consume, as SPIR-V capabilities or through the
   exposed API, and omits internal conveniences and graphics-pipeline state.

   The OPTIONAL entries -- shaderFloat16, shaderInt64, shaderFloat64 and the two int64 atomic
   features -- are optional in every core version, so a kernel wanting one asks the physical
   device rather than the 1.4 gate; per the documented policy, what the device reports is what
   got enabled.

   hostImageCopy is deliberately absent: it exists to avoid a staging allocation, not to move
   bulk linear data, and measured 17-26x slower than the path in use on two Metal drivers
   because the image is optimally tiled and the driver swizzles on the CPU. */
#define VS_VK_FEATURE_LIST(FT) \
    /* 10 is the plain VkPhysicalDeviceFeatures block; everything here became mandatory in
       1.4. The 8 and 16 bit storage and arithmetic features let kernels address planes as
       their real sample type; the dynamic indexing quartet and the image features are SPIR-V
       capabilities kernels may declare. */ \
    FT(10, shaderInt16,        VS_VK_REQUIRED) \
    FT(10, shaderUniformBufferArrayDynamicIndexing, VS_VK_REQUIRED) \
    FT(10, shaderSampledImageArrayDynamicIndexing,  VS_VK_REQUIRED) \
    FT(10, shaderStorageBufferArrayDynamicIndexing, VS_VK_REQUIRED) \
    FT(10, shaderStorageImageArrayDynamicIndexing,  VS_VK_REQUIRED) \
    FT(10, shaderImageGatherExtended, VS_VK_REQUIRED) \
    FT(10, shaderStorageImageExtendedFormats, VS_VK_REQUIRED) \
    /* Mandatory in 1.4. Variable pointers because DXC-generated SPIR-V leans on them, the
       ycbcr conversion because the function table already carries the object pair. */ \
    FT(11, storageBuffer16BitAccess, VS_VK_REQUIRED) \
    FT(11, variablePointersStorageBuffer, VS_VK_REQUIRED) \
    FT(11, variablePointers,   VS_VK_REQUIRED) \
    FT(11, samplerYcbcrConversion, VS_VK_REQUIRED) \
    /* Mandatory in 1.2... */ \
    FT(12, timelineSemaphore,  VS_VK_REQUIRED) \
    FT(12, hostQueryReset,     VS_VK_REQUIRED) \
    FT(12, uniformBufferStandardLayout, VS_VK_REQUIRED) \
    FT(12, shaderSubgroupExtendedTypes, VS_VK_REQUIRED) \
    FT(12, subgroupBroadcastDynamicId, VS_VK_REQUIRED) \
    /* ...in 1.3... */ \
    FT(12, bufferDeviceAddress, VS_VK_REQUIRED) \
    FT(12, vulkanMemoryModel,  VS_VK_REQUIRED) \
    FT(12, vulkanMemoryModelDeviceScope, VS_VK_REQUIRED) \
    /* ...and in 1.4. */ \
    FT(12, storageBuffer8BitAccess,  VS_VK_REQUIRED) \
    FT(12, shaderInt8,         VS_VK_REQUIRED) \
    FT(12, scalarBlockLayout,  VS_VK_REQUIRED) \
    FT(12, shaderFloat16,      VS_VK_OPTIONAL) \
    /* 64 bit integer arithmetic is universal on desktop devices and lets ported CUDA/HIP
       kernels keep size_t shaped arguments; optional like shaderFloat16, so a plugin that
       needs it checks the physical device. Lives in the plain features block, exposed
       through the 1.1 features2 chain like the rest of this table. shaderFloat64 likewise:
       niche for video work but free to pass through, and the float64 atomic bits below are
       unusable without the Float64 capability it grants. */ \
    FT(10, shaderInt64,        VS_VK_OPTIONAL) \
    FT(10, shaderFloat64,      VS_VK_OPTIONAL) \
    /* The int64 atomic pair, promoted into the 1.2 block from VK_KHR_shader_atomic_int64 and
       optional in every core version. Enabled when reported purely for plugins targeting
       hardware they know; nothing in the tree uses 64 bit atomics, Apple hardware never
       supports them and Intel only sometimes, so portable kernels keep avoiding them. */ \
    FT(12, shaderBufferInt64Atomics, VS_VK_OPTIONAL) \
    FT(12, shaderSharedInt64Atomics, VS_VK_OPTIONAL) \
    /* Mandatory in 1.3. subgroupSizeControl/computeFullSubgroups because kernels built
       around a fixed subgroup size (one subgroup per work item is a common GPU filter
       shape) must pin it at pipeline creation or wave size variance silently breaks them. */ \
    FT(13, synchronization2,   VS_VK_REQUIRED) \
    FT(13, maintenance4,       VS_VK_REQUIRED) \
    FT(13, subgroupSizeControl, VS_VK_REQUIRED) \
    FT(13, computeFullSubgroups, VS_VK_REQUIRED) \
    FT(13, shaderIntegerDotProduct, VS_VK_REQUIRED) \
    FT(13, shaderZeroInitializeWorkgroupMemory, VS_VK_REQUIRED) \
    FT(13, inlineUniformBlock, VS_VK_REQUIRED) \
    FT(13, pipelineCreationCacheControl, VS_VK_REQUIRED) \
    FT(13, privateData,        VS_VK_REQUIRED) \
    /* Mandatory in 1.4. */ \
    FT(14, maintenance5,       VS_VK_REQUIRED) \
    FT(14, maintenance6,       VS_VK_REQUIRED) \
    FT(14, pushDescriptor,     VS_VK_REQUIRED) \
    FT(14, shaderSubgroupRotate, VS_VK_REQUIRED) \
    FT(14, shaderSubgroupRotateClustered, VS_VK_REQUIRED) \
    FT(14, shaderFloatControls2, VS_VK_REQUIRED) \
    FT(14, shaderExpectAssume, VS_VK_REQUIRED) \
    FT(14, pipelineRobustness, VS_VK_REQUIRED)

/* What enumerateDevices() reports per physical device, mainly so a frontend can present the
   choice. The reason string is filled in when a device is unusable and says which requirement it
   failed first. */
struct VSVulkanDeviceInfo {
    std::string name;
    uint32_t apiVersion = 0;
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    VkDeviceSize deviceLocalMemory = 0; /* largest device local heap, which is the VRAM size */
    bool usable = false;
    std::string reason;
    uint8_t uuid[VK_UUID_SIZE] = {};
    uint8_t luid[VK_LUID_SIZE] = {};
    uint32_t nodeMask = 0;
    bool luidValid = false;
};

class VSVulkanDevice;
class VSVulkanExecPool;
/* One retained object and its release function, defined with the exec pool that owns them.
   Named here only through a reference, so the device can hand a detached batch back to
   whichever thread is going to run it. */
struct VSVulkanExecRetained;

struct VSVulkanAllocatorStats {
    uint64_t blockCount = 0;
    uint64_t blockBytes = 0;      /* VRAM reserved from the driver */
    uint64_t usedBytes = 0;       /* handed out to live buffers, rounding included */
    uint64_t freeRegionCount = 0; /* recycled regions waiting in the buckets */
};

/* Sub allocates plane memory out of big blocks: one vkAllocateMemory per plane would hit
   maxMemoryAllocationCount, only 4096, after a few hundred cached frames. Blocks are carved
   with a bump pointer and freed regions go into free lists bucketed by exact rounded size --
   video workloads reuse the same handful of plane sizes, so exact reuse nearly always hits and
   no coalescing is needed. A block returns to the driver only once every region in it is free,
   in trim() or destroy(); MemoryUse accounts blockBytes, the driver's budget being spent on
   blocks rather than the regions carved from them.

   Known design decision, not an oversight: nothing splits or coalesces, so a mix of long-lived
   small regions and transient ones of other sizes can pin blocks that trim() cannot return --
   a 2026-09 audit constructed a case where 144 KiB of live regions kept 1 GiB committed.
   Graphs in practice reuse a few plane sizes per node and have not shown it. Revisit only if
   fragmentation is observed to cause allocation failures; the remedies then are ordered free
   ranges that split and coalesce, or a separate pool for small long-lived allocations, with
   the exact-size buckets kept as the fast path.

   Only buffers live here, which is what makes ignoring bufferImageGranularity legal; images
   keep their dedicated allocations. */
class VSVulkanAllocator {
public:
    struct Block {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size = 0;
        VkDeviceSize used = 0;
        void *mapped = nullptr; /* whole block, when the type is host visible */
        uint32_t typeIndex = 0;
        uint32_t liveRegions = 0;
        /* Monotonic per device and never reused, so importers on the other side of an
           exported handle can cache one import per allocation and trust the identity across
           block free/allocate cycles. Assigned whether or not the block is exportable. */
        uint64_t exportId = 0;
        bool exportable = false;
        /* Windows: the block's one NT handle, exported the first time a plane in it is and
           closed when the block's memory goes back to the driver. An NT handle may be exported
           only once per memory object (VUID-VkMemoryGetWin32HandleInfoKHR-handleType-00663),
           and NVIDIA and Intel refuse to import any later export, so every export call gets a
           duplicate of this one instead. Guarded by the allocator's mutex. */
        intptr_t exportHandle = 0;
    };

    /* Exportable blocks and plain blocks never mix, matching the bind rule that couples
       VkExternalMemoryBufferCreateInfo on the buffer with VkExportMemoryAllocateInfo on the
       memory in both directions; the free lists segregate on the same flag. */
    bool allocate(VSVulkanDevice &dev, uint32_t typeIndex, VkDeviceSize size, VkDeviceSize alignment,
        bool exportable, Block *&block, VkDeviceSize &offset, VkDeviceSize &roundedSize, std::string &errorMessage);
    /* No device needed: returning a region only moves it into a bucket, and the memory it
       came from goes back to the driver in trim() or destroy() instead. */
    void free(VSVulkanDevice &dev, Block *block, VkDeviceSize offset, VkDeviceSize roundedSize);
    /* Hands every block with no live regions back to the driver, called under memory pressure
       after cache eviction so the reclaimed VRAM is real for the rest of the system rather
       than banked in the free lists forever. Returns the bytes given back. */
    VkDeviceSize trim(VSVulkanDevice &dev);
    /* Frees every block; all buffers carved from them must already be gone. */
    void destroy(VSVulkanDevice &dev);
    /* A new handle to an exportable block's memory, owned by the caller. On Windows the block
       is exported once and every call duplicates that handle (Block::exportHandle); the fd
       path exports anew each time, which vkGetMemoryFdKHR allows. */
    bool exportBlock(VSVulkanDevice &dev, Block *block, intptr_t &handle, std::string &errorMessage);
    VSVulkanAllocatorStats stats() const;

private:
    VkDeviceSize trimLocked(VSVulkanDevice &dev);

    std::vector<std::unique_ptr<Block>> blocks;
    /* (memory type + exportable bit, rounded size) -> reusable regions */
    std::map<std::pair<uint64_t, VkDeviceSize>, std::vector<std::pair<Block *, VkDeviceSize>>> freeLists;
    uint64_t usedBytes = 0;
    uint64_t freeRegions = 0;
    uint64_t nextExportId = 1;
    mutable std::mutex mutex;
};

/* One region taken from the allocator. offset/size are the region itself and are what gives
   it back; usableOffset is where the resource actually binds, which differs only when the
   resource wanted an alignment coarser than a region -- see VSVulkanDevice::allocatePooled. */
struct VSVulkanPooledRegion {
    VSVulkanAllocator::Block *block = nullptr;
    VkDeviceSize offset = 0;
    VkDeviceSize size = 0;
    VkDeviceSize usableOffset = 0;
};

/* A buffer and the memory backing it, freed with destroyBuffer. Ownership is deliberately
   explicit rather than RAII: frame pooling and cache accounting will want to manage these
   lifetimes themselves later, and a device pointer per buffer would only get in the way.
   Host visible buffers stay persistently mapped from creation to destruction. */
struct VSVulkanBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;      /* nonzero when created with SHADER_DEVICE_ADDRESS usage */
    void *mapped = nullptr;           /* nonnull when the memory ended up host visible */
    VkDeviceSize size = 0;
    VkMemoryPropertyFlags memoryFlags = 0; /* what the chosen memory type actually provides */
    /* Set when the memory came from the device's block allocator instead of its own
       vkAllocateMemory; destroyBuffer routes on it. */
    VSVulkanAllocator::Block *poolBlock = nullptr;
    VkDeviceSize poolOffset = 0;
    VkDeviceSize poolSize = 0;
    /* Where the buffer is actually bound inside the block, which is poolOffset unless the
       resource wanted an alignment coarser than a region. Anything naming the buffer's
       bytes in its allocation -- the memory export path -- must use this, not poolOffset. */
    VkDeviceSize poolBindOffset = 0;
    /* What createBuffer reported for a standalone allocation: the driver's requirement size,
       to the GPU pool when the memory is device local and to the host pool otherwise.
       destroyBuffer reverses exactly this, so a buffer created before the callbacks were
       installed, which reported nothing, can never drive a pool negative. Pooled buffers
       leave it zero: their block was accounted when the driver committed it. */
    VkDeviceSize accountedBytes = 0;
    bool accountedHost = false;
};

/* The public handle from VSVULKANAPI::createGPUBuffer: a pooled buffer plus the device
   reference that keeps the allocator reachable for however late the destroy comes. */
struct VSGPUBuffer {
    VSVulkanBuffer buffer;
    VSVulkanDevice *device = nullptr;
};

/* The public bare region handle from VSVULKANAPI::allocateGPUMemory: what the allocator needs
   back to return the region, plus the device reference keeping it reachable. */
struct VSGPUMemory {
    VSVulkanPooledRegion region;
    VSVulkanDevice *device = nullptr;
};

/* The public handle from VSVULKANAPI::reserveGPUMemory: the published byte total and the
   references keeping the accounting reachable. The core pointer is touched only on increases,
   which a live filter performs while the core is necessarily alive; a late release goes through
   the device's accounting callback, which outlives the core by design.

   The total is a plain value under the mutex rather than an atomic, deliberately: an atomic
   exchange makes the publication look safe on its own while leaving the accounting that follows
   it unordered, which is exactly the bug the mutex exists to prevent. Per reservation, so
   updates to different ones never contend. */
struct VSGPUMemoryReservation {
    std::mutex lock;
    int64_t bytes = 0;
    VSVulkanDevice *device = nullptr;
    VSCore *core = nullptr;
};

/* One queue plus the mutex that serializes access to it. vkQueueSubmit is externally
   synchronized and filters run fmParallel, submitting from many threads at once, so taking
   the lock around every submission is mandatory, not defensive. The interface is
   BasicLockable on purpose: submission sites take a std::lock_guard on the queue itself. */
class VSVulkanQueue {
    friend class VSVulkanDevice;
public:
    VkQueue handle() const { return queue; }
    uint32_t familyIndex() const { return family; }
    uint32_t queueIndex() const { return index; }

    void lock() {
        mutex.lock();
    }

    void unlock() {
        mutex.unlock();
    }

    /* The queue's progress timeline: every exec pool submission on the queue signals its next
       value, and the admission gate sleeps on all of them at once. One per queue because a
       timeline must be signalled in increasing order, and only one queue's submission order
       gives that; two queues finishing out of order would signal a shared one backwards. Null
       until the first pool on the queue creates it under execPoolsMutex, and read without it
       by the gate and every submission, since a pool created while frames are flowing puts the
       creating thread and a gated worker on the handle at once; hence atomic. The value is
       guarded by the queue lock like every pool's nextValue: call nextProgressValue and
       progressSubmitted with the queue locked. */
    VkSemaphore progressSemaphore() const { return progress.load(std::memory_order_acquire); }
    uint64_t nextProgressValue() const { return progressNext + 1; }
    void progressSubmitted() { progressNext++; }

private:
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    uint32_t index = 0;
    std::mutex mutex;
    std::atomic<VkSemaphore> progress{ VK_NULL_HANDLE };
    uint64_t progressNext = 0;
};

/* Owns one Vulkan device and everything needed to reach it: the entry points, the instance,
   the chosen queues and the cached properties later allocation decisions read.

   Like the loader it is single shot: a failed create() leaves the object permanently dead
   and the caller starts over with a fresh one. GPU support either comes up or it does not;
   there is nothing sensible to retry with the same object. */
class VSVulkanDevice {
private:
    /* Declared before the public reference below so vk can bind to it in the initializer list. */
    VSVulkanLoader loader;

public:
    VSVulkanDevice() : vk(loader.functions()) {}
    ~VSVulkanDevice();
    VSVulkanDevice(const VSVulkanDevice &) = delete;
    VSVulkanDevice &operator=(const VSVulkanDevice &) = delete;

    /* Every Vulkan call goes through here, as dev->vk.vkCmdDispatch(...). */
    const VSVulkanFunctions &vk;

    /* Opens the platform loader, creates an instance and picks a physical device: the given index
       into the enumeration order, or with -1 the first suitable discrete GPU falling back to any
       suitable device. enableValidation asks for the Khronos validation layer and a debug
       messenger that writes to stderr (see debugMessengerTrampoline), degrading with a
       warning when the layer is not installed since it is a development tool that may
       legitimately be absent. That warning, and the one for a messenger that could not be
       created, are also kept for takeSetupWarnings, for an owner that calls this under a lock
       and so has to report them after releasing it. */
    bool create(int physicalDeviceIndex, bool enableValidation, std::string &errorMessage);

    /* What create() warned about itself, handed over once. */
    std::vector<std::string> takeSetupWarnings() {
        std::vector<std::string> taken;
        taken.swap(setupWarnings);
        return taken;
    }

    /* Lists every physical device the loader can see, usable or not, for frontends that let the
       user pick. Self-contained: uses its own temporary instance. */
    static bool enumerateDevices(std::vector<VSVulkanDeviceInfo> &devices, std::string &errorMessage);

    VkInstance instance() const { return instanceHandle; }
    VkPhysicalDevice physicalDevice() const { return physicalDeviceHandle; }
    VkDevice device() const { return deviceHandle; }
    PFN_vkGetInstanceProcAddr getInstanceProcAddr() const { return loader.getInstanceProcAddr(); }

    /* GPU frames may legally outlive the core, the same contract CPU frames have through
       MemoryUse: the core holds one reference and every GPU resident plane holds another, so
       the device and its allocator stay up until the last surviving plane returns its buffer.
       The counting is opt-in — direct ownership (stack objects in the test harnesses, the
       unique_ptr during core setup) keeps working because nothing calls release() on those. */
    void addRef() {
        refs.fetch_add(1, std::memory_order_relaxed);
    }
    void release() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this;
    }
    /* Called from the core destructor only, after every pool and the transfer machinery are
       gone, so every submission on a pool's timeline has completed by now. Surviving planes
       still wait their producer at destruction, before and after this alike: the timeline a
       plane names is counted and alive for as long as the plane holds it (invariant I24). */
    void onCoreFreed() {
        release();
    }

    /* Only meaningful once create() has succeeded. */
    const VkPhysicalDeviceProperties &properties() const { return props; }

    /* The driver as it reports itself, worth having beyond the device name because two drivers
       for one Apple GPU report identical device names: the name alone does not say which one
       the selection landed on, so the setup line prints both. Neither is what the selection
       itself reads -- that runs before vkCreateDevice, off the driver ID. driverInfo is the
       free form version string a driver chooses to print, "Mesa 26.2.6" or "1.4.2", and is
       deliberately not called driverVersion: VkPhysicalDeviceProperties::driverVersion is a
       different field, a packed number, reachable through properties() with the rest of it. */
    const char *driverName() const { return driverNameStr; }
    const char *driverInfo() const { return driverInfoStr; }
    const VkPhysicalDeviceMemoryProperties &memoryProperties() const { return memProps; }

    VSVulkanQueue &computeQueue() { return computeQ; }
    /* The transfer family's first queue; without a transfer family, the compute family's second
       queue where it has one, so transfers stay out of the queue every filter submits to; and
       only failing both the same object as computeQueue(), which keeps locking correct without
       the caller caring which case it is in. Published as vqTransfer in every case. */
    VSVulkanQueue &transferQueue() { return *transferPtr; }
    /* Whether the transfer queue belongs to a transfer family, which is what decides whether
       buffers must be shared between two families; the compute family's second queue needs no
       sharing. */
    bool hasTransferFamily() const { return transferPtr == &transferQ; }
    bool hasSecondComputeQueue() const { return transferPtr == &computeQ2; }
    /* What decided the layout, for the device line: a transfer family set aside by
       setIgnoreTransferFamily, and how many queues the compute family offers. */
    bool transferFamilyIgnored() const { return transferFamilySkipped; }
    uint32_t computeFamilyQueueCount() const { return computeFamilyQueues; }
    /* Where frame downloads are submitted: the transfer family's second queue when it has one,
       so the two PCIe directions run on two DMA engines at once (measured 51 GB/s aggregate
       against 28 on one queue), otherwise the same object as transferQueue(). Internal to the
       core and never handed out. */
    VSVulkanQueue &downloadQueue() { return *downloadPtr; }
    /* Where planes a foreign API wrote are acquired back: a compute family queue nothing else
       submits to where the family has one to spare, since each acquire waits on foreign work and
       a queue does not start what was submitted behind a pending wait. Otherwise the same object
       as computeQueue(). Internal to the core and never handed out. */
    VSVulkanQueue &handoffQueue() { return *handoffPtr; }
    bool hasHandoffQueue() const { return handoffPtr == &handoffQ; }
    /* Guards every plane's hand-off state (VSVulkanPlane::handOff) while a take-back moves it
       from Foreign to Acquiring and on, and nothing else; the condition variable wakes take-backs
       waiting for another's acquire of a plane they share. A leaf: held across the state changes
       and the wait only, never across the acquire in between, since submitting runs release
       callbacks, which the protocol promises run under no core lock. */
    std::mutex &handOffMutex() { return handOffLock; }
    std::condition_variable &handOffCv() { return handOffCond; }
    /* Testing hooks, called before create(). The limit caps how many compute family queues the
       core takes: 1 keeps transfers on the compute queue where there is no transfer family, as
       they were before they took a second compute queue, and hand-offs on it everywhere.
       Ignoring the transfer family brings about that case on any device, so it can be exercised
       and measured where it does not occur. */
    void setComputeQueueLimit(uint32_t limit) { computeQueueLimit = limit < 1 ? 1 : limit; }
    void setIgnoreTransferFamily(bool ignore) { ignoreTransferFamily = ignore; }

    /* Whether the device's memory is the host's memory. Integrated and software devices
       carve their heaps out of system RAM, so a VRAM limit and the host memory limit are
       two claims on the same bytes and cannot be sized independently. Taken from the device
       type rather than from the heaps: a discrete card with resizable BAR also reports a
       host visible device local heap, which would make any heap based test say yes. */
    bool unifiedMemory() const { return unifiedMemoryFlag; }

    /* Whether a host visible device local memory type sits on a heap that is the card, or most
       of it, rather than a BAR window: resizable BAR in the loose sense. Without ReBAR, or with
       it gated off per application as NVIDIA's Windows driver can, drivers expose the same type on
       the classic 256 MiB window (246 MiB on NVIDIA), which holds a few small buffers and no
       frames. findMemoryType never lets a preference land on such a window, only a requirement,
       and the transfer stages uploads through VRAM only when this is set. */
    bool hasResizableBar() const { return resizableBarFlag; }

    /* Whether exporting a plane would cost it its host visibility: a buffer shaped like a plane
       may bind to a host visible device local type when plain, and to none once it is created
       exportable. AMD's Windows driver does this on its discrete and integrated devices alike;
       RADV, NVIDIA and MoltenVK do not, so on a discrete card the core does it for them
       (createBufferPooled), since NVIDIA's Windows driver backs exportable host visible memory
       with something the card reaches at bus speed. Unified memory narrows only where the
       driver does. Probed at creation where there is such a type to lose. */
    bool exportNarrowsHostVisible() const { return exportNarrowsFlag; }

    /* Whether this is a unified memory device whose frame planes actually land in a host
       visible, coherent device local memory type (exportable when export is available, plain
       when it is not, as on macOS). Probed at creation on a plane shaped buffer so scratch and
       staging buffers can match the planes' type and exportability to share their blocks. */
    bool unifiedHostVisiblePlanes() const { return unifiedHostVisiblePlanesFlag; }

    /* Whether the frames GPUUpload writes are allocated plain, wherever export narrows host
       visibility, so the upload writes them directly instead of staging. They lose nothing but
       getExportableFrameFilter's in place hand-over, which copies them instead; frames filters
       create stay exportable. The setter, called before create() like the testing hooks above
       (VS_VULKAN_EXPORTABLE_UPLOADS), keeps upload targets exportable so the two can be
       measured against each other. */
    bool plainUploadTargets() const { return exportNarrowsFlag && !exportableUploads; }
    void setExportableUploads(bool exportable) { exportableUploads = exportable; }

    /* The opaque handle type pooled memory can be exported as (OPAQUE_WIN32 or OPAQUE_FD),
       or 0 when the platform extension is absent or export of our buffer shape is not
       possible. When nonzero, pooled buffers created exportable land in exportable blocks:
       every frame plane but the upload targets plainUploadTargets exempts, and the buffers
       createGPUBuffer makes in device local memory (plus non-cached host visible buffers where
       unifiedHostVisiblePlanes holds), which nothing exports but which share the planes' blocks
       that way -- all but one that prefers host visibility where export would rule it out.
       Elsewhere a request that requires host visible memory never is, because external memory
       info restricts a buffer's compatible memory types and drivers may not offer exportable
       host visible ones at all. */
    VkExternalMemoryHandleTypeFlagBits exportHandleType() const { return exportType; }

    /* Wins a new handle to the memory's underlying allocation. On Windows that may happen only
       once per memory object (VUID-VkMemoryGetWin32HandleInfoKHR-handleType-00663), so pooled
       blocks are exported through exportPooledBlock, which keeps the one handle and hands out
       duplicates. Ownership rules differ per platform and are documented at the public API. */
    bool exportMemory(VkDeviceMemory memory, intptr_t &handle, std::string &errorMessage);

    /* A new handle to a pooled block's memory, owned by the caller. Every call returns a fresh
       handle to the same memory; callers dedup by Block::exportId, never by handle value. */
    bool exportPooledBlock(VSVulkanAllocator::Block *block, intptr_t &handle, std::string &errorMessage);

    /* The opaque handle type timeline semaphores can be exported as, or 0. When nonzero
       every exec pool timeline is created exportable, so the producer pairs of core produced
       frames can be imported by CUDA and other Vulkan devices for device side waits; plugin
       timelines opt in themselves at creation. Kept separate from memory export since driver
       support for the two differs. */
    VkExternalSemaphoreHandleTypeFlagBits semaphoreExportHandleType() const { return semaphoreExportType; }

    /* Wins a new handle to the semaphore's payload on every call. On Windows that may happen
       only once per semaphore, the same rule as exportMemory's, so the core's own timelines are
       exported through exportTimelineSemaphore. The semaphore must have been created exportable
       or the driver rejects the call. */
    bool exportSemaphore(VkSemaphore semaphore, intptr_t &handle, std::string &errorMessage);

    /* A new handle to a semaphore for exportGPUSemaphore, owned by the caller. On Windows a
       timeline the core created (VSVulkanTimeline) is exported at the first call for it, and
       every call duplicates that handle. A filter's own semaphore is exported anew each time:
       the core cannot know when it is destroyed, and a later semaphore may reuse its handle
       value, so exporting it once is left to the filter. */
    bool exportTimelineSemaphore(VkSemaphore semaphore, intptr_t &handle, std::string &errorMessage);

    /* Called by VSVulkanTimeline as it creates and destroys its semaphore, so
       exportTimelineSemaphore can tell the core's timelines from a filter's own semaphores.
       Adding is a no-op off Windows and on devices without semaphore export; removing erases
       whatever adding recorded and closes the kept export handle, if any. */
    void addExportableTimeline(VkSemaphore semaphore);
    void removeExportableTimeline(VkSemaphore semaphore);

    /* One wait policy for everything that has to establish GPU completion before recycling
       or destroying what a submission still uses. vkWaitSemaphores fails in two very different
       ways and the difference decides what the caller may do next: a device reset, recognised
       and recorded here, after which nothing is executing and retirement is safe; or a host or
       device allocation failure inside the wait itself, which establishes nothing at all --
       releasing a retention on that basis hands a region back to the allocator while the GPU
       may still be reading it, and destroying a command pool with a pending buffer is invalid
       usage outright. An allocation failure is worth retrying, since a wait needs very little
       and the shortage may pass, but only for a bounded while: a wait that cannot allocate
       will not be fixed by waiting longer, and every caller has a safe fallback for giving up.

       Returns true only when completion is established. Deliberately takes no error string:
       the callers that most need it are destructors, where composing a message is one more
       allocation that can fail. */
    bool waitTimelines(const VkSemaphore *semaphores, const uint64_t *values, uint32_t count);

    /* Whether a command pool a completed submission named may only be destroyed once its queue
       has been drained, which is true of MoltenVK and of nothing else here; waitQueueIdle below
       is that drain and explains the bug. Worth gating on rather than simply doing, because the
       drain holds the queue lock until the GPU is idle: with no transfer family every filter
       shares one queue, so freeing one pool would stall every other filter's submissions for
       the length of their own in flight work. */
    bool queueIdleBeforePoolDestroy() const { return queueIdleBeforePoolDestroyFlag; }

    /* Drains the driver's own bookkeeping for a queue, which reaching a timeline value does not.
       The spec says it should: a signal operation completes after everything before it in the
       batch, so once the host sees the value the batch's command buffers are no longer pending
       and their command pool may be destroyed. MoltenVK does not honour that -- it hands the
       Metal command buffer's completion handler to a dispatch queue, and the handler returns an
       internal allocation to a pool inside the MVKCommandPool, so destroying the command pool
       between the signal and the handler aborts the process inside
       MVKMTLBufferAllocationPool::returnAllocation. A queue wait does drain it, because Metal
       does not report a command buffer completed until its handlers have run.

       Only where Vulkan objects a submission named are destroyed, never where memory is merely
       recycled: a frame's buffers go back to the allocator on the timeline wait alone, hundreds
       of times a second, and serialising a queue for each of those would cost far more than it
       could protect. Takes the queue's lock, which vkQueueWaitIdle requires and which this is
       never called holding, and keeps it until the GPU is idle -- hence the gate above, which
       every caller tests first. */
    void waitQueueIdle(VSVulkanQueue &queue);

    /* Makes writes available outside the device's own domain: one tiny submission that
       device-waits the given timeline pairs, then executes an ALL_COMMANDS/MEMORY_WRITE to
       HOST/HOST_READ barrier, host waited. The spec does not grant cross device availability
       implicitly, so this is what keeps foreign reads of exported memory defined rather than
       driver-behaviour. The waits must belong to THIS submission: an availability operation
       covers only writes in its first synchronization scope, so producer work on other queues
       has to be chained in by them. Serialized internally, and costs a submission round trip.
       AMD happened not to need it in testing; it exists for the drivers that will. */
    bool flushDeviceWrites(const VkSemaphore *waitSemaphores, const uint64_t *waitValues, uint32_t waitCount,
        std::string &errorMessage);

    /* Identity for CUDA and friends, from VkPhysicalDeviceIDProperties. */
    const uint8_t *deviceUUID() const { return uuid; }
    const uint8_t *deviceLUID() const { return luid; }
    uint32_t deviceNodeMask() const { return nodeMask; }
    bool deviceLUIDValid() const { return luidValid; }

    /* First pass wants required plus preferred, second pass settles for required. Returns
       UINT32_MAX when nothing qualifies. */
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const;

    /* How createBufferPooled handles external memory export. Required (used by frame planes)
       always makes the buffer exportable when exportHandleType() is nonzero and never silently
       downgrades it to plain; Optional (used by createGPUBuffer solely to share frame-plane
       blocks) checks that the buffer's usage supports non-dedicated export and falls back to
       plain if it would require dedicated memory or fail to land in a plane-compatible type. */
    enum class ExportMode { None, Optional, Required };

    /* Creation, backing allocation and binding in one step. Resources are shared concurrently
       between the compute and transfer families when those differ, trading a sliver of
       throughput for never having to record queue family ownership transfers.

       The plain form gives the buffer its own vkAllocateMemory, right for the few big
       staging buffers, and accounts it by the memory type it landed in (see
       setAllocationCallback); the pooled form sub allocates from the block allocator and is
       what every frame plane uses. Its exportMode asks for external memory info on the buffer
       and an exportable block under it, which may narrow the memory types it can bind to
       (exportNarrowsHostVisible); ignored where the device cannot export, and for a request
       that requires host visible memory unless unifiedHostVisiblePlanes holds (in which case
       Optional falls back to plain if the usage cannot share a plane-compatible type).
       destroyBuffer handles both. */
    bool createBuffer(VSVulkanBuffer &buffer, VkDeviceSize size, VkBufferUsageFlags usage,
        VkMemoryPropertyFlags requiredFlags, VkMemoryPropertyFlags preferredFlags, std::string &errorMessage);
    bool createBufferPooled(VSVulkanBuffer &buffer, VkDeviceSize size, VkBufferUsageFlags usage,
        VkMemoryPropertyFlags requiredFlags, VkMemoryPropertyFlags preferredFlags, ExportMode exportMode,
        std::string &errorMessage);

    /* What a frame plane's buffer is created for; the export probe at creation asks about
       buffers of the same shape. */
    static constexpr VkBufferUsageFlags planeBufferUsage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    void destroyBuffer(VSVulkanBuffer &buffer);

    /* A pooled region with no resource wrapped around it: what createBufferPooled uses
       underneath and what allocateGPUMemory hands out. Non-exportable on the public path, the
       caller's resource carrying no external memory info; poolAllowsMixedResourceTypes says
       whether images may share these blocks with buffers at all. */
    bool allocatePooled(const VkMemoryRequirements &req, VkMemoryPropertyFlags requiredFlags,
        VkMemoryPropertyFlags preferredFlags, bool exportable, VSVulkanPooledRegion &region,
        std::string &errorMessage);
    void freePooled(const VSVulkanPooledRegion &region);
    bool poolAllowsMixedResourceTypes() const;

    VSVulkanAllocatorStats allocatorStats() const { return allocator.stats(); }

    VkDeviceSize trimAllocator() { return allocator.trim(*this); }

    /* Block grants and returns are reported here with signed byte deltas, which is how the
       core's MemoryUse sees VRAM without this layer depending on it. Blocks rather than the
       regions carved out of them because the budget is measured against what the driver has
       committed. Standalone buffers -- the transfer rings' staging -- report their
       requirement size the same way: to the device callback when their memory is device
       local, to the host callback when the driver placed them in system RAM, which is where
       a discrete card's host cached staging lives. The core routes the latter into its host
       pool, so the frame cache yields to it like to any other RAM in use. Set before any
       allocation happens. */
    typedef void (*VSVulkanAccountFn)(int64_t delta, void *userData);
    void setAllocationCallback(VSVulkanAccountFn deviceCallback, VSVulkanAccountFn hostCallback,
        VSVulkanAccountFn callCallback, void *userData) {
        accountFn = deviceCallback;
        hostAccountFn = hostCallback;
        callAccountFn = callCallback;
        accountUserData = userData;
    }

    void accountAllocation(int64_t delta) const {
        if (accountFn)
            accountFn(delta, accountUserData);
    }

    /* Region granular and per call, unlike the two above: this is what a filter call
       actually carved and released, which is the number admission control needs. Called from
       inside the allocator's mutex, which is safe because the other end takes no lock. */
    void trackCallAllocation(int64_t delta) const {
        if (callAccountFn)
            callAccountFn(delta, accountUserData);
    }

    void accountHostAllocation(int64_t delta) const {
        if (hostAccountFn)
            hostAccountFn(delta, accountUserData);
    }

    /* Exec pools register so the memory pressure paths can reclaim their completed but
       unswept retentions — the scratch and source frames of submissions that finished but
       whose context was never acquired again. See VSVulkanExecPool::sweepCompleted.

       Every batch of releases run on a pool's behalf -- by the device sweep, by the pool's
       own sweep from submit or waitAll, or by acquire reaping a context's last submission,
       registered from the moment the claim is won since the retentions are unreachable by
       any sweep from then on -- is registered here for as long as it runs, with the thread
       running it and a sequence number. Unregistering waits until no other thread still
       holds such a batch for the pool, so once it returns every release callback the pool
       registered has run; waitExecReleases is that wait alone, for gpuExecPoolWaitIdle's
       promise of the same. waitForeignExecReleases waits for the batches other threads
       held when it was called -- not for ones started later, which under load would never
       let it return -- which is what an allocation that failed at the driver needs before
       concluding the device is really full.

       A release callback may only free. A thread that is running a batch of releases may
       not acquire a context, allocate GPU memory, or create, free or wait on a pool: every
       one of those checks the registry for a batch on the calling thread and fails fatally
       (failIfRunningReleases). That is what makes the waits above safe to leave unbounded --
       nothing a batch can do waits on another batch, so no cycle exists -- and what keeps a
       batch's remaining releases from running against a pool that is gone. The running
       thread's own batches are still left out of every wait, which costs nothing and keeps
       the waits well defined even where the checks above cannot see a violation. */
    void registerExecPool(VSVulkanExecPool *pool);
    void unregisterExecPool(VSVulkanExecPool *pool);
    /* Detaches one pool's completed retentions and registers the batch that now owns them
       without dropping the registry lock in between, which is what keeps them from being
       invisible: a sweeper or a waiter looking at any moment finds them either still on the
       contexts or already named by a batch. Returns false when there was nothing to detach,
       in which case no batch exists and endExecReleases must not be called. The device-wide
       sweep does the same for every pool at once. */
    bool detachExecReleases(VSVulkanExecPool *pool, std::vector<VSVulkanExecRetained> &out);
    void beginExecReleases(VSVulkanExecPool *pool);
    void endExecReleases(VSVulkanExecPool *pool);
    void waitExecReleases(VSVulkanExecPool *pool);
    void waitForeignExecReleases();
    void failIfRunningReleases(const char *what);
    /* Fatal when the calling thread holds a context of any pool other than `self`. Two threads
       each holding one pool's context and waiting for the other's, with both rings full, is
       the one way the exec pools can deadlock among themselves, and holding two buys nothing:
       a dependency between pools travels as a timeline value, so one recording is submitted
       and released before the next is acquired. Called from acquire's slow path only -- the
       fast path never waits, and this walk costs the registry lock. */
    void failIfHoldingForeignContext(const VSVulkanExecPool *self, const char *what);
    void sweepExecPools();

    /* The in-flight retention budget. Per pool contextCount caps multiply across a graph's
       nodes while the GPU executes submissions far behind their recording, so nothing else
       bounds how much queued work pins. acquire() blocks while the total exceeds the budget,
       sweeping and sleeping on the queues' progress timelines until any of them advances. The
       total counts submitted work only, so it always drains without the gated thread's help.
       Zero disables the gate; the core sets a quarter of the VRAM limit. */
    void setExecRetainedBudget(uint64_t bytes) { execRetainedBudget.store(bytes, std::memory_order_relaxed); }
    void addExecRetained(uint64_t bytes) { execRetainedBytes.fetch_add(bytes, std::memory_order_relaxed); }
    void subExecRetained(uint64_t bytes) { execRetainedBytes.fetch_sub(bytes, std::memory_order_relaxed); }
    void execAdmissionGate();
    /* Creates the queue's progress timeline on first use; false when it cannot, in which case
       the pools on that queue meter nothing. */
    bool ensureQueueProgress(VSVulkanQueue &queue);

    friend class VSVulkanExecPool;

    /* Called when a pooled allocation fails at the driver, before the retry: the core hooks
       this to evict cached GPU frames, which the allocator cannot reach on its own. Cleared
       by the core before teardown, since the device may outlive it. */
    typedef void (*VSVulkanPressureFn)(void *userData);
    void setPressureCallback(VSVulkanPressureFn callback, void *userData) {
        /* Install stores the function last and clearing stores it first, so a reader that
           observed a function always loads the userData that belongs to it. */
        if (callback) {
            pressureUserData.store(userData);
            pressureFn.store(callback);
        } else {
            pressureFn.store(nullptr);
            pressureUserData.store(nullptr);
            /* Consistent is not the same as alive, which is what this waits for: the pair is
               read from the allocation ladder, on any thread that allocates GPU memory, and a
               reader that took it before the stores above is holding a pointer to the core that
               is about to be destroyed. Sequential consistency puts the stores and the counting
               in one order, so a reader that counts itself in after them loads a null function
               and calls nothing, while one that counted itself in before is waited for here. */
            drainCallbacks(pressureReaders);
        }
    }

    /* A GPU reset does not have to announce itself. Windows' TDR force-signals every
       timeline to UINT64_MAX so the waiters are released, then hands back a device whose
       vkCreateSemaphore, vkDeviceWaitIdle and counter queries all answer VK_SUCCESS --
       measured on an AMD driver, where nothing ever returns VK_ERROR_DEVICE_LOST. That force
       signal is therefore the only observable there is, and it cannot be confused with
       legitimate use: a pool would need 2^64 submissions to reach it.

       So the sweeps recognise it and set this, and from then on acquire, submit and every
       wait fail with a named error rather than pretending. Before that the counter check in
       detachCompleted called it a protocol violation and terminated the process, which meant
       any GPU hang on the machine -- another application's, not necessarily ours, since a TDR
       resets every context -- killed every running core. A lost pool stops being reaped; what
       it retains is released by its destructor, which is safe because after a reset nothing is
       reading it. The flag is one way: a reset device is never usable again. */
    static constexpr uint64_t resetTimelineValue = UINT64_MAX;
    void markDeviceLost() { deviceLostFlag.store(true, std::memory_order_release); }
    bool deviceLost() const { return deviceLostFlag.load(std::memory_order_acquire); }
    /* One wording wherever it surfaces, so a script sees the same sentence from a filter, a
       transfer and a pool wait alike. */
    static const char *deviceLostMessage() {
        return "the GPU device was reset (a driver timeout or a device loss), so no further "
            "GPU work can run on this core";
    }

    /* How much device local memory this process can reasonably use right now. Uses the
       driver's live budget when VK_EXT_memory_budget is present, which subtracts what other
       processes already hold, and falls back to the raw heap size otherwise. */
    VkDeviceSize memoryBudget() const;

private:
    enum class State { Unused, Ready, Failed };

    struct CallbackReader {
        explicit CallbackReader(std::atomic<int> &counter) : counter(counter) { counter.fetch_add(1); }
        ~CallbackReader() { counter.fetch_sub(1); }
        CallbackReader(const CallbackReader &) = delete;
        CallbackReader &operator=(const CallbackReader &) = delete;
        std::atomic<int> &counter;
    };

    /* Waits out the readers a retraction did not stop. Sleeps rather than yields: the common
       case never enters the loop at all, and the uncommon one is bounded by somebody else's
       callback, which is no reason to spin a core against it. */
    static void drainCallbacks(const std::atomic<int> &counter) {
        while (counter.load())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void teardown();
    void warnDuringCreate(const char *message);
    static VKAPI_ATTR VkBool32 VKAPI_CALL debugMessengerTrampoline(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types,
        const VkDebugUtilsMessengerCallbackDataEXT *callbackData, void *userData);

    State state = State::Unused;
    std::atomic<long> refs{1};
    VkInstance instanceHandle = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDeviceHandle = VK_NULL_HANDLE;
    VkDevice deviceHandle = VK_NULL_HANDLE;
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props = {};
    char driverNameStr[VK_MAX_DRIVER_NAME_SIZE] = {};
    char driverInfoStr[VK_MAX_DRIVER_INFO_SIZE] = {};
    /* See queueIdleBeforePoolDestroy; set from the driver ID in create. */
    bool queueIdleBeforePoolDestroyFlag = false;
    VkPhysicalDeviceMemoryProperties memProps = {};
    VSVulkanQueue computeQ;
    VSVulkanQueue computeQ2;
    VSVulkanQueue transferQ;
    VSVulkanQueue downloadQ;
    VSVulkanQueue handoffQ;
    VSVulkanQueue *transferPtr = &computeQ;
    VSVulkanQueue *downloadPtr = &computeQ;
    VSVulkanQueue *handoffPtr = &computeQ;
    std::mutex handOffLock;
    std::condition_variable handOffCond;
    /* Every queue object, used or not; one never brought up has no progress timeline and is
       skipped by everything that walks this. */
    static constexpr size_t queueObjectCount = 5;
    VSVulkanQueue *const allQueues[queueObjectCount] = { &computeQ, &computeQ2, &transferQ, &downloadQ, &handoffQ };
    uint32_t computeQueueLimit = 3;
    bool ignoreTransferFamily = false;
    bool transferFamilySkipped = false;
    uint32_t computeFamilyQueues = 0;
    VSVulkanAllocator allocator;
    bool unifiedMemoryFlag = false;
    bool memoryBudgetFlag = false;
    bool resizableBarFlag = false;
    bool exportNarrowsFlag = false;
    bool unifiedHostVisiblePlanesFlag = false;
    bool exportableUploads = false;
    VkDeviceSize largestDeviceLocalHeapSize = 0;
    /* A device local, host visible type whose heap is under half the largest device local one:
       the BAR window of a card without resizable BAR. See hasResizableBar. */
    bool smallBarWindow(uint32_t typeIndex) const;
    /* Whether a buffer with the given usage supports non-dedicated export as exportType,
       queried via vkGetPhysicalDeviceExternalBufferProperties so optional export never passes
       an unsupported handle type to vkCreateBuffer. */
    bool supportsPooledExport(VkBufferUsageFlags usage) const;
    VkExternalMemoryHandleTypeFlagBits exportType = static_cast<VkExternalMemoryHandleTypeFlagBits>(0);
    VkExternalSemaphoreHandleTypeFlagBits semaphoreExportType = static_cast<VkExternalSemaphoreHandleTypeFlagBits>(0);
    /* PFN_vkGetMemoryWin32HandleKHR/PFN_vkGetMemoryFdKHR and the semaphore equivalents;
       typed at the single use site so this header stays free of the platform Vulkan
       headers. */
    PFN_vkVoidFunction exportMemoryFn = nullptr;
    PFN_vkVoidFunction exportSemaphoreFn = nullptr;
    /* vkGetPhysicalDeviceExternalBufferProperties and vkQueueWaitIdle, resolved privately: the
       frozen function table plugins share cannot gain entries, and nothing outside the core
       needs them. */
    PFN_vkVoidFunction externalBufferPropsFn = nullptr;
    PFN_vkVoidFunction queueWaitIdleFn = nullptr;
    /* Windows, on a device that can export semaphores: the semaphores of every live
       VSVulkanTimeline, each with its one exported NT handle once exportGPUSemaphore has asked
       for it (0 until then) -- an NT handle may be exported only once per semaphore
       (VkSemaphoreGetWin32HandleInfoKHR), so every call gets a duplicate. A leaf: nothing else
       is locked while it is held. */
    std::mutex exportableTimelinesMutex;
    std::map<VkSemaphore, intptr_t> exportableTimelines;
    std::mutex flushMutex;
    VkCommandPool flushPool = VK_NULL_HANDLE;
    VkCommandBuffer flushCmd = VK_NULL_HANDLE;
    VkSemaphore flushTimeline = VK_NULL_HANDLE;
    uint64_t flushValue = 0;
    /* Whether flushValue names a submission the GPU may still be running. A failed wait leaves
       one behind, and the next caller may not reset the shared command buffer until it is
       settled. */
    bool flushPending = false;
    uint8_t uuid[VK_UUID_SIZE] = {};
    uint8_t luid[VK_LUID_SIZE] = {};
    uint32_t nodeMask = 0;
    bool luidValid = false;
    /* Written by create() alone; see takeSetupWarnings. */
    std::vector<std::string> setupWarnings;
    /* Readers currently inside the pressure callback, so its retraction can wait out the ones
       that captured the pair first.

       Scoped rather than counted by hand: the count has to come back even if the callback
       throws, because the drain spins on it, so a count left behind is not a leak but a hang,
       which is worse than the race the counting exists to close. */
    std::atomic<int> pressureReaders{0};
    VSVulkanAccountFn accountFn = nullptr;
    VSVulkanAccountFn hostAccountFn = nullptr;
    VSVulkanAccountFn callAccountFn = nullptr;
    void *accountUserData = nullptr;
    std::atomic<VSVulkanPressureFn> pressureFn{nullptr};
    std::atomic<void *> pressureUserData{nullptr};
    std::atomic<bool> deviceLostFlag{false};
    /* Held for the walk of a sweep, so after unregistration no sweep can see the pool. The
       release callbacks a sweep collects run after it is dropped, since they may register
       or sweep themselves. The batches of releases in flight, one entry per batch with the
       thread running it, live under the same mutex, and the condition variable is how the
       waits above learn that one finished. */
    std::mutex execPoolsMutex;
    std::condition_variable execReleaseCv;
    std::vector<VSVulkanExecPool *> execPools;
    struct ExecReleaseBatch {
        VSVulkanExecPool *pool;
        std::thread::id thread;
        uint64_t id;
    };
    std::vector<ExecReleaseBatch> execReleasesInFlight;
    uint64_t nextExecReleaseBatch = 1;
    /* Lock held. A null pool means any pool; only batches numbered below `before` count, so a
       waiter can name the ones that existed when it started. */
    bool execReleasesPending(const VSVulkanExecPool *pool, uint64_t before) const;
    /* Lock held. Fails fatally when the calling thread is running a batch of releases,
       naming the call that a release callback made and may not. */
    void failIfRunningReleasesLocked(const char *what) const;
    /* Lock held. Removes the given thread's newest batch for the pool; the caller notifies. */
    void endExecReleasesLocked(VSVulkanExecPool *pool, std::thread::id thread);
    std::atomic<uint64_t> execRetainedBytes{0};
    std::atomic<uint64_t> execRetainedBudget{0};
};

/* The counted timeline behind VSGPUTimeline, whose contract VSVulkan4.h states: every plane
   naming it holds a reference, so the last one to let go destroys the semaphore and a producer
   pair is never dangling.

   The device reference is held for the same reason VSPlaneData holds one: the last release may
   come after the core is gone, and the semaphore still needs a live device to be destroyed
   through. */
struct VSVulkanTimeline {
public:
    /* Exportable whenever the device can, since a producer pair a foreign API can wait on
       device side beats one that forces a host stall, and registered with the device so that
       on Windows exportGPUSemaphore exports it at most once, at the first request
       (VSVulkanDevice::exportTimelineSemaphore). Returns null with the error set. poolOwned
       marks an exec pool's timeline, whose values only its submits may publish. */
    static VSVulkanTimeline *create(VSVulkanDevice &device, std::string &errorMessage, bool poolOwned = false);

    VkSemaphore semaphore() const { return sem; }
    /* The device this timeline belongs to, for the public host wait: a timeline holds a
       counted reference to it, so this is valid for as long as the timeline is. */
    VSVulkanDevice &device() const { return *dev; }

    /* For a pool's timeline, the newest value the pool submitted, recorded under its queue
       lock; a producer pair naming the timeline may not exceed it (invariant I23). A timeline
       a filter signals itself has no such bound. */
    bool isPoolOwned() const { return poolOwned; }
    uint64_t lastSubmitted() const { return submitted.load(std::memory_order_acquire); }
    void noteSubmitted(uint64_t value) { submitted.store(value, std::memory_order_release); }

    void addRef() {
        refs.fetch_add(1, std::memory_order_relaxed);
    }
    void release() {
        if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
            delete this;
    }

private:
    VSVulkanTimeline(VSVulkanDevice &device, VkSemaphore semaphore, bool poolOwned) : dev(&device), sem(semaphore), poolOwned(poolOwned) {
        dev->addRef();
    }
    ~VSVulkanTimeline();
    VSVulkanTimeline(const VSVulkanTimeline &) = delete;
    VSVulkanTimeline &operator=(const VSVulkanTimeline &) = delete;

    VSVulkanDevice *dev;
    VkSemaphore sem;
    const bool poolOwned;
    std::atomic<uint64_t> submitted{0};
    std::atomic<long> refs{1};
};

#endif
