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

#ifdef VS_TARGET_OS_WINDOWS
#    ifndef WIN32_LEAN_AND_MEAN
#        define WIN32_LEAN_AND_MEAN
#    endif
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

#include "vsvulkan.h"
#include "lockorder.h"
#include "vsvulkanexec.h"

/* The opaque handle export path; the win32 structs live outside vulkan_core.h. */
#ifdef VS_TARGET_OS_WINDOWS
#    include <vulkan/vulkan_win32.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <exception>
#include <tuple>

namespace {

std::string versionToString(uint32_t version) {
    return std::to_string(VK_API_VERSION_MAJOR(version)) + "." +
        std::to_string(VK_API_VERSION_MINOR(version)) + "." +
        std::to_string(VK_API_VERSION_PATCH(version));
}

/* The queried and the enabled features travel through the same chain layout; only which side
   fills in the booleans differs. f10 aliases the plain feature block inside f2 so the X macro
   can reach every Vulkan version the same way. */
struct VSVulkanFeatureChain {
    VkPhysicalDeviceFeatures2 f2 = {};
    VkPhysicalDeviceVulkan11Features f11 = {};
    VkPhysicalDeviceVulkan12Features f12 = {};
    VkPhysicalDeviceVulkan13Features f13 = {};
    VkPhysicalDeviceVulkan14Features f14 = {};
    VkPhysicalDeviceFeatures &f10 = f2.features;

    VSVulkanFeatureChain() {
        f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        f14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
        f2.pNext = &f11;
        f11.pNext = &f12;
        f12.pNext = &f13;
        f13.pNext = &f14;
    }
};

/* The version and feature gate shared by device selection and enumeration. The reason
   is phrased to continue a sentence beginning with the device name.

   maybe_unused here and on the four helpers below: a VS_NO_GPU_SUPPORT build compiles out the
   bodies of create and enumerateDevices, which are between them the only callers of all five,
   and the one build this gate exists to produce should not be the one build that warns. */
[[maybe_unused]] bool deviceSuitable(const VSVulkanFunctions &vkf, VkPhysicalDevice dev, uint32_t &apiVersion, std::string &reason) {
    VkPhysicalDeviceProperties2 props = {};
    props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    vkf.vkGetPhysicalDeviceProperties2(dev, &props);
    apiVersion = props.properties.apiVersion;

    if (apiVersion < VS_VULKAN_API_VERSION) {
        reason = "reports Vulkan " + versionToString(apiVersion) + " but 1.4 is required";
        return false;
    }

    VSVulkanFeatureChain chain;
    vkf.vkGetPhysicalDeviceFeatures2(dev, &chain.f2);
#define VS_VK_CHECK_FEATURE(ver, member, req) \
    if (req == VS_VK_REQUIRED && !chain.f##ver.member) { \
        reason = "does not support the " #member " feature"; \
        return false; \
    }
    VS_VK_FEATURE_LIST(VS_VK_CHECK_FEATURE)
#undef VS_VK_CHECK_FEATURE

    return true;
}

[[maybe_unused]] VkDeviceSize largestDeviceLocalHeap(const VSVulkanFunctions &vkf, VkPhysicalDevice dev) {
    VkPhysicalDeviceMemoryProperties2 memProps = {};
    memProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    vkf.vkGetPhysicalDeviceMemoryProperties2(dev, &memProps);
    VkDeviceSize best = 0;
    for (uint32_t i = 0; i < memProps.memoryProperties.memoryHeapCount; i++) {
        if (memProps.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            best = std::max(best, memProps.memoryProperties.memoryHeaps[i].size);
    }
    return best;
}

[[maybe_unused]] bool deviceExtensionAvailable(const VSVulkanFunctions &vkf, VkPhysicalDevice dev, const char *extensionName) {
    uint32_t count = 0;
    if (vkf.vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, nullptr) != VK_SUCCESS)
        return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkf.vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, extensions.data()) != VK_SUCCESS)
        return false;
    for (const auto &ext : extensions) {
        if (!strcmp(ext.extensionName, extensionName))
            return true;
    }
    return false;
}

/* The extensions the core enables whenever the device offers them, each with exactly the feature
   bits the device reports. VSVulkan4.h lists them for plugins. They only add things a shader or a
   pipeline has to ask for, so whatever doesn't use them pays nothing.

   The order matters twice. An extension comes after the one it builds on. And when no device can
   be created with all of them they are given up from the end, so the ones plugins have been able
   to count on the longest come first. */
class OptionalExtensions {
    struct Extension {
        const char *name;
        void *features;              /* its feature structure below */
        const char *needs = nullptr; /* the extension it builds on, if any */
    };

    VkPhysicalDeviceShaderAtomicFloatFeaturesEXT atomicFloat = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT };
    VkPhysicalDeviceShaderAtomicFloat2FeaturesEXT atomicFloat2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_2_FEATURES_EXT };
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipelineExecutableProperties = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
    VkPhysicalDeviceWorkgroupMemoryExplicitLayoutFeaturesKHR workgroupMemoryExplicitLayout = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_FEATURES_KHR };
    VkPhysicalDeviceShaderSubgroupUniformControlFlowFeaturesKHR subgroupUniformControlFlow = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_FEATURES_KHR };
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR maximalReconvergence = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR };
    VkPhysicalDeviceShaderReplicatedCompositesFeaturesEXT replicatedComposites = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_REPLICATED_COMPOSITES_FEATURES_EXT };
    VkPhysicalDeviceShaderLongVectorFeaturesEXT longVector = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_LONG_VECTOR_FEATURES_EXT };
    VkPhysicalDeviceShaderMixedFloatDotProductFeaturesVALVE mixedFloatDotProduct = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MIXED_FLOAT_DOT_PRODUCT_FEATURES_VALVE };
    VkPhysicalDeviceCooperativeVectorFeaturesEXT cooperativeVector = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_VECTOR_FEATURES_EXT };
    VkPhysicalDeviceCooperativeVectorFeaturesNV cooperativeVectorNV = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_VECTOR_FEATURES_NV };
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR cooperativeMatrix = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR };
    VkPhysicalDeviceCooperativeMatrixMaintenance1FeaturesEXT cooperativeMatrixMaintenance1 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_MAINTENANCE_1_FEATURES_EXT };
    VkPhysicalDeviceShaderBfloat16FeaturesKHR bfloat16 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_BFLOAT16_FEATURES_KHR };
    VkPhysicalDeviceShaderFloat8FeaturesEXT float8 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT };
    VkPhysicalDeviceCooperativeMatrix2FeaturesNV cooperativeMatrix2NV = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_2_FEATURES_NV };
    VkPhysicalDeviceCooperativeMatrixDecodeVectorFeaturesNV cooperativeMatrixDecodeVectorNV = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_DECODE_VECTOR_FEATURES_NV };

    std::vector<Extension> extensions = {
        { VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME, &atomicFloat },
        { VK_EXT_SHADER_ATOMIC_FLOAT_2_EXTENSION_NAME, &atomicFloat2, VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME },
        /* Costs nothing until a pipeline is created with its capture flags. Measured on AMD's
           Windows driver, capturing statistics is free and capturing internal representations
           adds about 3% to compile time; RADV has never done anything for the bare enable. */
        { VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME, &pipelineExecutableProperties },
        { VK_KHR_WORKGROUP_MEMORY_EXPLICIT_LAYOUT_EXTENSION_NAME, &workgroupMemoryExplicitLayout },
        { VK_KHR_SHADER_SUBGROUP_UNIFORM_CONTROL_FLOW_EXTENSION_NAME, &subgroupUniformControlFlow },
        { VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME, &maximalReconvergence },
        /* glslang needs it to fill a VK_NV_cooperative_vector vector with one value, or a long
           vector sized by a specialization constant. */
        { VK_EXT_SHADER_REPLICATED_COMPOSITES_EXTENSION_NAME, &replicatedComposites },
        /* VK_EXT_cooperative_vector takes ordinary vectors, which only this one makes longer
           than four components. */
        { VK_EXT_SHADER_LONG_VECTOR_EXTENSION_NAME, &longVector },
        { VK_VALVE_SHADER_MIXED_FLOAT_DOT_PRODUCT_EXTENSION_NAME, &mixedFloatDotProduct },
        /* The EXT version replaces the NV one, but each has its own SPIR-V capabilities, so
           kernels written for the NV one still need that. */
        { VK_EXT_COOPERATIVE_VECTOR_EXTENSION_NAME, &cooperativeVector },
        { VK_NV_COOPERATIVE_VECTOR_EXTENSION_NAME, &cooperativeVectorNV },
        /* After the vectors, which don't depend on it and stay when a driver can't create a device
           with this one, as NVIDIA's couldn't on an RTX 5080 (Linux, 595.80 and 610.43). */
        { VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME, &cooperativeMatrix },
        { VK_EXT_COOPERATIVE_MATRIX_MAINTENANCE_1_EXTENSION_NAME, &cooperativeMatrixMaintenance1, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME },
        /* The two number formats have a feature bit for matrices of them, so they come after
           cooperative matrix although they don't need it. */
        { VK_KHR_SHADER_BFLOAT16_EXTENSION_NAME, &bfloat16 },
        { VK_EXT_SHADER_FLOAT8_EXTENSION_NAME, &float8 },
        { VK_NV_COOPERATIVE_MATRIX_2_EXTENSION_NAME, &cooperativeMatrix2NV, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME },
        { VK_NV_COOPERATIVE_MATRIX_DECODE_VECTOR_EXTENSION_NAME, &cooperativeMatrixDecodeVectorNV, VK_NV_COOPERATIVE_MATRIX_2_EXTENSION_NAME },
    };
public:
    /* Keeps the ones the device offers and fills in their feature bits. */
    OptionalExtensions(const VSVulkanFunctions &vkf, VkPhysicalDevice dev) {
        std::vector<Extension> offered;
        for (const Extension &ext : extensions) {
            const bool hasNeeded = !ext.needs || std::any_of(offered.begin(), offered.end(), [&](const Extension &other) { return !strcmp(other.name, ext.needs); });
            if (hasNeeded && deviceExtensionAvailable(vkf, dev, ext.name))
                offered.push_back(ext);
        }
        extensions = std::move(offered);

        VkPhysicalDeviceFeatures2 features = {};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = chainFeatures();
        vkf.vkGetPhysicalDeviceFeatures2(dev, &features);
    }

    OptionalExtensions(const OptionalExtensions &) = delete;
    OptionalExtensions &operator=(const OptionalExtensions &) = delete;

    /* Links their feature structures into a chain and returns its start, null without any. */
    void *chainFeatures() {
        void *next = nullptr;
        for (auto ext = extensions.rbegin(); ext != extensions.rend(); ++ext) {
            static_cast<VkBaseOutStructure *>(ext->features)->pNext = static_cast<VkBaseOutStructure *>(next);
            next = ext->features;
        }
        return next;
    }

    void addNames(std::vector<const char *> &names) const {
        for (const Extension &ext : extensions)
            names.push_back(ext.name);
    }

    /* Gives up the last one and returns its name, null when there is none left. */
    const char *dropLast() {
        if (extensions.empty())
            return nullptr;
        const char *name = extensions.back().name;
        extensions.pop_back();
        return name;
    }
};

[[maybe_unused]] bool instanceLayerAvailable(const VSVulkanFunctions &vkf, const char *layerName) {
    uint32_t count = 0;
    if (vkf.vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS)
        return false;
    std::vector<VkLayerProperties> layers(count);
    if (vkf.vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS)
        return false;
    for (const auto &layer : layers) {
        if (!strcmp(layer.layerName, layerName))
            return true;
    }
    return false;
}

bool instanceExtensionAvailable(const VSVulkanFunctions &vkf, const char *layerName, const char *extensionName) {
    uint32_t count = 0;
    if (vkf.vkEnumerateInstanceExtensionProperties(layerName, &count, nullptr) != VK_SUCCESS)
        return false;
    std::vector<VkExtensionProperties> extensions(count);
    if (vkf.vkEnumerateInstanceExtensionProperties(layerName, &count, extensions.data()) != VK_SUCCESS)
        return false;
    for (const auto &ext : extensions) {
        if (!strcmp(ext.extensionName, extensionName))
            return true;
    }
    return false;
}

/* Portability drivers -- MoltenVK is the one that matters -- are not reported by
   vkEnumeratePhysicalDevices unless the instance opts in, and since loader 1.3.216 an
   instance whose only driver is one of them fails outright with
   VK_ERROR_INCOMPATIBLE_DRIVER. Asked for whenever the loader offers the extension, which
   costs nothing on the platforms where no such driver can exist. Both instance creation
   paths go through here, so device enumeration for a frontend sees the same devices the
   core would use.

   Opting in only makes the device visible; it still has to pass the same 1.4 version and
   feature gate as everything else, and is reported as unusable with a reason when it does
   not. */
[[maybe_unused]] VkResult createBareInstance(const VSVulkanFunctions &vkf, uint32_t layerCount, const char *const *layers,
    uint32_t extensionCount, const char *const *extensions, VkInstance &instance) {
    VkApplicationInfo app = {};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "VapourSynth";
    app.apiVersion = VS_VULKAN_API_VERSION;

    std::vector<const char *> instanceExtensions;
    instanceExtensions.reserve(extensionCount + 1);
    for (uint32_t i = 0; i < extensionCount; i++)
        instanceExtensions.push_back(extensions[i]);

    VkInstanceCreateFlags createFlags = 0;
    if (instanceExtensionAvailable(vkf, nullptr, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        instanceExtensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        createFlags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    VkInstanceCreateInfo create = {};
    create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create.flags = createFlags;
    create.pApplicationInfo = &app;
    create.enabledLayerCount = layerCount;
    create.ppEnabledLayerNames = layers;
    create.enabledExtensionCount = static_cast<uint32_t>(instanceExtensions.size());
    create.ppEnabledExtensionNames = instanceExtensions.empty() ? nullptr : instanceExtensions.data();

    return vkf.vkCreateInstance(&create, nullptr, &instance);
}

} // namespace

namespace {

/* One descriptor per entry point. The name is not stored here: the names live end to end in a
   single string so that the table needs no relocation per entry, which is the same reason ffmpeg
   does it, and the offsets into that string are walked in step with this array. */
struct VSVulkanLoadInfo {
    VSVulkanLevel level;
    VSVulkanRequirement requirement;
    uint16_t structOffset;
};

const VSVulkanLoadInfo vsVulkanLoadInfo[] = {
#define VS_VK_LOAD_INFO(level, req, name) \
    { level, req, static_cast<uint16_t>(offsetof(VSVulkanFunctions, vk##name)) },
    VS_VK_FUNCTION_LIST(VS_VK_LOAD_INFO)
#undef VS_VK_LOAD_INFO
};

/* "vkCreateInstance\0vkDestroyInstance\0..." walked in lockstep with the table above. */
const char vsVulkanNames[] =
#define VS_VK_NAME(level, req, name) "vk" #name "\0"
    VS_VK_FUNCTION_LIST(VS_VK_NAME)
#undef VS_VK_NAME
    ;

constexpr size_t vsVulkanFunctionCount = sizeof(vsVulkanLoadInfo) / sizeof(vsVulkanLoadInfo[0]);

PFN_vkVoidFunction *functionSlot(VSVulkanFunctions &vk, uint16_t structOffset) {
    return reinterpret_cast<PFN_vkVoidFunction *>(reinterpret_cast<char *>(&vk) + structOffset);
}

/* Resolves every entry point belonging to one level. Instance and device handles are both passed
   because a device level lookup needs the instance level vkGetDeviceProcAddr to have been found
   first, and that in turn came from the instance. */
bool loadLevel(VSVulkanFunctions &vk, VSVulkanLevel level, PFN_vkGetInstanceProcAddr getInstanceProcAddr,
    VkInstance instance, VkDevice device, std::string &errorMessage) {
    const char *name = vsVulkanNames;

    for (size_t i = 0; i < vsVulkanFunctionCount; name += strlen(name) + 1, i++) {
        const VSVulkanLoadInfo &info = vsVulkanLoadInfo[i];
        if (info.level != level)
            continue;

        PFN_vkVoidFunction fn = nullptr;
        if (level == VS_VK_DEVICE)
            fn = vk.vkGetDeviceProcAddr(device, name);
        else
            fn = getInstanceProcAddr(level == VS_VK_GLOBAL ? VK_NULL_HANDLE : instance, name);

        if (!fn && info.requirement == VS_VK_REQUIRED) {
            if (level == VS_VK_DEVICE)
                errorMessage = std::string("Vulkan entry point ") + name + " is missing, which should "
                    "not be possible on a device reporting 1.4 support";
            else
                errorMessage = std::string("Vulkan entry point ") + name + " is missing from the " +
                    (level == VS_VK_GLOBAL ? "loader" : "instance") + ", which likely predates 1.4";
            return false;
        }

        *functionSlot(vk, info.structOffset) = fn;
    }

    return true;
}

} // namespace

VSVulkanLoader::~VSVulkanLoader() {
    closeLibrary();
}

void VSVulkanLoader::closeLibrary() {
    if (library) {
#ifdef VS_TARGET_OS_WINDOWS
        FreeLibrary(static_cast<HMODULE>(library));
#else
        dlclose(library);
#endif
        library = nullptr;
    }
}

bool VSVulkanLoader::initialize(std::string &errorMessage) {
    if (getInstanceProcAddrFn || library) {
        errorMessage = "Vulkan loader is already initialized";
        return false;
    }

    /* Loaded by name rather than linked, so that a build with Vulkan compiled in still starts on a
       machine without a driver and can report that cleanly instead of failing to load at all. */
#ifdef VS_TARGET_OS_WINDOWS
    const char *libraryName = "vulkan-1.dll";
    library = LoadLibraryA(libraryName);

    if (!library) {
        errorMessage = std::string("Failed to load the Vulkan loader (") + libraryName + ")";
        return false;
    }
#else
    /* A leaf name is resolved against a search path the *host process* decides, which on macOS
       decides whether this works at all: nothing installs a Vulkan loader in /usr/lib, so a
       bare name is found only via DYLD_LIBRARY_PATH or an LC_RPATH someone happened to link in.
       Homebrew's Python framework carries LC_RPATH /opt/homebrew/lib and finds the loader by
       accident where vspipe, carrying none, does not. Hence the explicit list: the leaf name
       first so DYLD_LIBRARY_PATH and any rpath still win, then VULKAN_SDK, then the prefixes
       macOS package managers install into. Linux keeps the bare soname, ldconfig making it
       findable for everyone. */
    std::vector<std::string> candidates;
#ifdef __APPLE__
    static const char *const stems[] = { "libvulkan.1.dylib", "libMoltenVK.dylib" };
    static const char *const prefixes[] = {
        "@executable_path/../Frameworks/", /* app bundles shipping their own loader */
        "/opt/homebrew/lib/",              /* Homebrew on Apple Silicon */
        "/usr/local/lib/",                 /* Homebrew on Intel, and manual installs */
        "/opt/local/lib/",                 /* MacPorts */
    };
    const char *vulkanSdk = std::getenv("VULKAN_SDK");
    for (const char *stem : stems) {
        candidates.push_back(stem);
        if (vulkanSdk && *vulkanSdk)
            candidates.push_back(std::string(vulkanSdk) + "/lib/" + stem);
        for (const char *prefix : prefixes)
            candidates.push_back(std::string(prefix) + stem);
    }
#else
    candidates.push_back("libvulkan.so.1");
#endif

    for (const std::string &candidate : candidates) {
        library = dlopen(candidate.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (library)
            break;
    }

    if (!library) {
        errorMessage = "Failed to load the Vulkan loader, tried: ";
        for (size_t i = 0; i < candidates.size(); i++)
            errorMessage += (i ? ", " : "") + candidates[i];
        return false;
    }
#endif

#ifdef VS_TARGET_OS_WINDOWS
    PFN_vkGetInstanceProcAddr entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(library), "vkGetInstanceProcAddr")));
#else
    PFN_vkGetInstanceProcAddr entry = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        dlsym(library, "vkGetInstanceProcAddr"));
#endif

    if (!entry) {
        closeLibrary();
        errorMessage = "The Vulkan loader does not export vkGetInstanceProcAddr";
        return false;
    }

    getInstanceProcAddrFn = entry;
    if (!loadLevel(vk, VS_VK_GLOBAL, getInstanceProcAddrFn, VK_NULL_HANDLE, VK_NULL_HANDLE, errorMessage)) {
        /* Everything resolved so far points into the library about to be unloaded, so a failure
           has to put the whole object back to its unused state or a later call would sail past
           the initialization guards and jump through freed memory. */
        vk = {};
        getInstanceProcAddrFn = nullptr;
        closeLibrary();
        return false;
    }

    return true;
}

bool VSVulkanLoader::initialize(PFN_vkGetInstanceProcAddr getInstanceProcAddr, std::string &errorMessage) {
    if (getInstanceProcAddrFn || library) {
        errorMessage = "Vulkan loader is already initialized";
        return false;
    }

    if (!getInstanceProcAddr) {
        errorMessage = "No vkGetInstanceProcAddr supplied";
        return false;
    }

    /* Nothing to close later: the caller owns whatever this came from and will outlive us. */
    getInstanceProcAddrFn = getInstanceProcAddr;
    if (!loadLevel(vk, VS_VK_GLOBAL, getInstanceProcAddrFn, VK_NULL_HANDLE, VK_NULL_HANDLE, errorMessage)) {
        vk = {};
        getInstanceProcAddrFn = nullptr;
        return false;
    }

    return true;
}

bool VSVulkanLoader::loadInstance(VkInstance instance, std::string &errorMessage) {
    if (!getInstanceProcAddrFn) {
        errorMessage = "Vulkan loader used before it was initialized";
        return false;
    }

    return loadLevel(vk, VS_VK_INSTANCE, getInstanceProcAddrFn, instance, VK_NULL_HANDLE, errorMessage);
}

bool VSVulkanLoader::loadDevice(VkDevice device, std::string &errorMessage) {
    if (!vk.vkGetDeviceProcAddr) {
        errorMessage = "Vulkan device entry points requested before the instance ones were loaded";
        return false;
    }

    return loadLevel(vk, VS_VK_DEVICE, getInstanceProcAddrFn, VK_NULL_HANDLE, device, errorMessage);
}

bool VSVulkanLoader::checkInstanceVersion(uint32_t required, uint32_t &found, std::string &errorMessage) const {
    if (!vk.vkEnumerateInstanceVersion) {
        errorMessage = "Vulkan loader used before it was initialized";
        return false;
    }

    found = 0;
    VkResult res = vk.vkEnumerateInstanceVersion(&found);
    if (res != VK_SUCCESS) {
        errorMessage = "Failed to query the Vulkan instance version";
        return false;
    }

    if (found < required) {
        errorMessage = "The Vulkan loader supports " + std::to_string(VK_API_VERSION_MAJOR(found)) + "." +
            std::to_string(VK_API_VERSION_MINOR(found)) + " but " +
            std::to_string(VK_API_VERSION_MAJOR(required)) + "." +
            std::to_string(VK_API_VERSION_MINOR(required)) + " is required";
        return false;
    }

    return true;
}

VSVulkanDevice::~VSVulkanDevice() {
    /* Allocator blocks must be gone before the device is. */
    if (deviceHandle && vk.vkFreeMemory)
        allocator.destroy(*this);
    teardown();
}

void VSVulkanDevice::teardown() {
    /* The wait comes first: a flush whose host wait failed (device loss on another queue,
       say) returns with flushCmd still pending and a signal outstanding on flushTimeline,
       and destroying either while in flight is invalid however dead the device is. */
    if (deviceHandle && vk.vkDeviceWaitIdle)
        vk.vkDeviceWaitIdle(deviceHandle);
    /* Null checks on the entry points as well as the handles: a failure partway through loading
       leaves the table filled only up to the missing function. */
    if (flushTimeline && vk.vkDestroySemaphore)
        vk.vkDestroySemaphore(deviceHandle, flushTimeline, nullptr);
    for (VSVulkanQueue *queue : allQueues) {
        VkSemaphore progressSem = queue->progress.load(std::memory_order_relaxed);
        if (progressSem && vk.vkDestroySemaphore)
            vk.vkDestroySemaphore(deviceHandle, progressSem, nullptr);
        queue->progress.store(VK_NULL_HANDLE, std::memory_order_relaxed);
    }
    if (flushPool && vk.vkDestroyCommandPool)
        vk.vkDestroyCommandPool(deviceHandle, flushPool, nullptr);
    flushTimeline = VK_NULL_HANDLE;
    flushPool = VK_NULL_HANDLE;
    if (deviceHandle && vk.vkDestroyDevice)
        vk.vkDestroyDevice(deviceHandle, nullptr);
    if (messenger && vk.vkDestroyDebugUtilsMessengerEXT)
        vk.vkDestroyDebugUtilsMessengerEXT(instanceHandle, messenger, nullptr);
    if (instanceHandle && vk.vkDestroyInstance)
        vk.vkDestroyInstance(instanceHandle, nullptr);
    deviceHandle = VK_NULL_HANDLE;
    messenger = VK_NULL_HANDLE;
    instanceHandle = VK_NULL_HANDLE;
    physicalDeviceHandle = VK_NULL_HANDLE;
}

void VSVulkanDevice::warnDuringCreate(const char *message) {
    setupWarnings.emplace_back(message);
}

VKAPI_ATTR VkBool32 VKAPI_CALL VSVulkanDevice::debugMessengerTrampoline(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT *callbackData, void *) {
    const char *level = "info";
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        level = "error";
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        level = "warning";
    const char *message = (callbackData && callbackData->pMessage) ? callbackData->pMessage : "";
    /* Straight to stderr and never to a log handler, on purpose: the messenger runs inside
       driver calls, on whichever thread made the call and under whatever GPU locks it holds,
       so what it calls must never block on another thread -- a handler taking the GIL did,
       and deadlocked against a binding waiting on those locks (section 2 of
       vsvulkanexec_protocol.md). One fprintf per message keeps reports from several threads
       whole lines. */
    std::fprintf(stderr, "Vulkan %s: %s\n", level, message);
    /* Never abort the offending call; that choice belongs to the validation layer settings. */
    return VK_FALSE;
}

/* Builds with GPU support compiled out, which on macOS means everything but Apple silicon:
   there is no device and no enumeration, so a GPU filter reports the same thing it reports on a
   machine with no Vulkan driver. See the meson.build comment for why Intel Macs are excluded
   rather than carried. */
#ifdef VS_NO_GPU_SUPPORT
static const char *noGPUSupportMessage() {
    return "GPU support is not available in this build";
}
#endif

bool VSVulkanDevice::create(int physicalDeviceIndex, bool enableValidation, std::string &errorMessage) {
#ifdef VS_NO_GPU_SUPPORT
    (void)physicalDeviceIndex;
    (void)enableValidation;
    state = State::Failed;
    errorMessage = noGPUSupportMessage();
    return false;
#else
    if (state != State::Unused) {
        errorMessage = "VSVulkanDevice cannot be reused after a previous create";
        return false;
    }
    /* Flipped to Ready only at the very end so every failure return leaves the object dead. */
    state = State::Failed;

    if (!loader.initialize(errorMessage))
        return false;

    uint32_t loaderVersion = 0;
    if (!loader.checkInstanceVersion(VS_VULKAN_API_VERSION, loaderVersion, errorMessage))
        return false;

    /* Tooling is best effort. The validation layer is a development install, so asking for it
       when it is missing warns rather than fails; debug utils goes in whenever present because
       labels are free and make captures readable. */
    const char *layers[1] = {};
    uint32_t layerCount = 0;
    if (enableValidation) {
        if (instanceLayerAvailable(vk, "VK_LAYER_KHRONOS_validation")) {
            layers[layerCount++] = "VK_LAYER_KHRONOS_validation";
        } else {
            warnDuringCreate("Vulkan validation requested but VK_LAYER_KHRONOS_validation is not installed");
        }
    }

    const char *extensions[1] = {};
    uint32_t extensionCount = 0;
    bool wantMessenger = false;
    if (instanceExtensionAvailable(vk, nullptr, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) ||
        (layerCount && instanceExtensionAvailable(vk, layers[0], VK_EXT_DEBUG_UTILS_EXTENSION_NAME))) {
        extensions[extensionCount++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        wantMessenger = enableValidation;
    }

    VkResult res = createBareInstance(vk, layerCount, layers, extensionCount, extensions, instanceHandle);
    if (res != VK_SUCCESS) {
        errorMessage = "vkCreateInstance failed (VkResult " + std::to_string(res) + ")";
        return false;
    }

    if (!loader.loadInstance(instanceHandle, errorMessage)) {
        teardown();
        return false;
    }

    if (wantMessenger && vk.vkCreateDebugUtilsMessengerEXT) {
        VkDebugUtilsMessengerCreateInfoEXT mci = {};
        mci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mci.pfnUserCallback = &debugMessengerTrampoline;
        mci.pUserData = this;
        if (vk.vkCreateDebugUtilsMessengerEXT(instanceHandle, &mci, nullptr, &messenger) != VK_SUCCESS) {
            messenger = VK_NULL_HANDLE;
            warnDuringCreate("Failed to create the Vulkan debug messenger, validation output will be lost");
        }
    }

    uint32_t deviceCount = 0;
    res = vk.vkEnumeratePhysicalDevices(instanceHandle, &deviceCount, nullptr);
    if (res != VK_SUCCESS || deviceCount == 0) {
        errorMessage = "No Vulkan devices found";
        teardown();
        return false;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    res = vk.vkEnumeratePhysicalDevices(instanceHandle, &deviceCount, devices.data());
    if (res != VK_SUCCESS) {
        errorMessage = "vkEnumeratePhysicalDevices failed (VkResult " + std::to_string(res) + ")";
        teardown();
        return false;
    }

    if (physicalDeviceIndex >= 0) {
        if (static_cast<uint32_t>(physicalDeviceIndex) >= deviceCount) {
            errorMessage = "Vulkan device " + std::to_string(physicalDeviceIndex) + " requested but only " +
                std::to_string(deviceCount) + " present";
            teardown();
            return false;
        }
        uint32_t apiVersion = 0;
        std::string reason;
        VkPhysicalDeviceProperties2 p2 = {};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        vk.vkGetPhysicalDeviceProperties2(devices[physicalDeviceIndex], &p2);
        if (!deviceSuitable(vk, devices[physicalDeviceIndex], apiVersion, reason)) {
            errorMessage = "Vulkan device " + std::to_string(physicalDeviceIndex) + " (" +
                p2.properties.deviceName + ") " + reason;
            teardown();
            return false;
        }
        physicalDeviceHandle = devices[physicalDeviceIndex];
    } else {
        /* Most powerful wins: discrete before integrated before anything else, and among
           equals the one with the most VRAM, which is the best power proxy available without
           benchmarking. The reasons of every rejected device end up in the error so a refusal
           is diagnosable from the message alone.

           A tie on both goes to the driver, which on an Apple silicon Mac with both Metal
           drivers installed is the whole decision: the two report the same GPU, the same device
           type and the same heap, so without this the pick fell out of enumeration order.
           Anything that is not MoltenVK is preferred. Khronos deprecated it in 2026 and now
           recommends KosmicKrisp on Apple silicon, which is also the driver without the command
           buffer completion bug VSVulkanDevice::waitQueueIdle exists to absorb. Phrased as "not
           MoltenVK" rather than "KosmicKrisp" on purpose: VK_DRIVER_ID_MOLTENVK has been in the
           headers since 1.2 while VK_DRIVER_ID_MESA_KOSMICKRISP may postdate the bundled header
           fallback, and the rule should hold for whatever replaces either. */
        int pick = -1;
        int bestRank = -1;
        VkDeviceSize bestHeap = 0;
        int bestDriver = 0;
        std::string reasons;
        for (uint32_t i = 0; i < deviceCount; i++) {
            /* Chained onto the properties this loop asks for anyway, so the tie break below
               costs no query of its own. */
            VkPhysicalDeviceDriverProperties driverProps = {};
            driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            VkPhysicalDeviceProperties2 p2 = {};
            p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            p2.pNext = &driverProps;
            vk.vkGetPhysicalDeviceProperties2(devices[i], &p2);
            uint32_t apiVersion = 0;
            std::string reason;
            if (!deviceSuitable(vk, devices[i], apiVersion, reason)) {
                reasons += std::string(reasons.empty() ? "" : "; ") + p2.properties.deviceName + " " + reason;
                continue;
            }
            int rank = 0;
            if (p2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
                rank = 2;
            else if (p2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
                rank = 1;
            VkDeviceSize heap = largestDeviceLocalHeap(vk, devices[i]);
            /* Largest wins through the whole key; bestRank starting at -1 is what makes the
               first suitable device take the slot whatever the rest of its key says. */
            int driver = driverProps.driverID == VK_DRIVER_ID_MOLTENVK ? 0 : 1;
            if (std::tie(rank, heap, driver) > std::tie(bestRank, bestHeap, bestDriver)) {
                pick = static_cast<int>(i);
                bestRank = rank;
                bestHeap = heap;
                bestDriver = driver;
            }
        }
        if (pick < 0) {
            errorMessage = "No usable Vulkan device found" + (reasons.empty() ? std::string() : " (" + reasons + ")");
            teardown();
            return false;
        }
        physicalDeviceHandle = devices[pick];
    }

    /* Physical device level functionality of a supported device extension needs no enabling,
       so the live budget query is usable the moment the extension shows up in the list. */
    memoryBudgetFlag = deviceExtensionAvailable(vk, physicalDeviceHandle, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);

    /* Memory and semaphore export: pooled allocations become exportable as opaque handles so
       CUDA and other Vulkan devices can wrap frame planes zero copy, and timeline semaphores
       likewise so producer pairs can be waited device side across the boundary. Each is gated
       on its platform extension being present and on the driver reporting the capability;
       memory additionally must not demand dedicated allocations, which would be incompatible
       with the block sub-allocator. */
#ifdef VS_TARGET_OS_WINDOWS
    const VkExternalMemoryHandleTypeFlagBits wantedExportType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    const char *exportExtensionName = "VK_KHR_external_memory_win32";
    const VkExternalSemaphoreHandleTypeFlagBits wantedSemExportType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    const char *semExportExtensionName = "VK_KHR_external_semaphore_win32";
#else
    const VkExternalMemoryHandleTypeFlagBits wantedExportType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
    const char *exportExtensionName = "VK_KHR_external_memory_fd";
    const VkExternalSemaphoreHandleTypeFlagBits wantedSemExportType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    const char *semExportExtensionName = "VK_KHR_external_semaphore_fd";
#endif
    if (deviceExtensionAvailable(vk, physicalDeviceHandle, exportExtensionName)) {
        /* Core 1.1, but outside the frozen function table; resolved privately since plugins
           never call it. */
        auto externalBufferProps = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalBufferProperties>(
            loader.getInstanceProcAddr()(instanceHandle, "vkGetPhysicalDeviceExternalBufferProperties"));
        if (externalBufferProps) {
            VkPhysicalDeviceExternalBufferInfo externalInfo = {};
            externalInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
            externalInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
            externalInfo.handleType = wantedExportType;
            VkExternalBufferProperties externalProps = {};
            externalProps.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
            externalBufferProps(physicalDeviceHandle, &externalInfo, &externalProps);
            const VkExternalMemoryFeatureFlags feats = externalProps.externalMemoryProperties.externalMemoryFeatures;
            if ((feats & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT) &&
                !(feats & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT))
                exportType = wantedExportType;
        }
    }
    if (deviceExtensionAvailable(vk, physicalDeviceHandle, semExportExtensionName)) {
        auto externalSemProps = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
            loader.getInstanceProcAddr()(instanceHandle, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
        if (externalSemProps) {
            /* The type chain matters: timeline exportability is queried separately from
               binary and differs on real drivers. */
            VkSemaphoreTypeCreateInfo typeInfo = {};
            typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
            typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkPhysicalDeviceExternalSemaphoreInfo semInfo = {};
            semInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
            semInfo.pNext = &typeInfo;
            semInfo.handleType = wantedSemExportType;
            VkExternalSemaphoreProperties semProps = {};
            semProps.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
            externalSemProps(physicalDeviceHandle, &semInfo, &semProps);
            if (semProps.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT)
                semaphoreExportType = wantedSemExportType;
        }
    }

    /* A compute family without graphics maps to the async compute engines on both major vendors
       and keeps filter work out of the way of whatever rendering the process may also be doing;
       a family that is neither compute nor graphics but can transfer is the DMA engine, which
       copies without occupying the compute units at all. */
    uint32_t familyCount = 0;
    vk.vkGetPhysicalDeviceQueueFamilyProperties2(physicalDeviceHandle, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties2> families(familyCount);
    for (auto &f : families) {
        f = {};
        f.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
    }
    vk.vkGetPhysicalDeviceQueueFamilyProperties2(physicalDeviceHandle, &familyCount, families.data());

    uint32_t computeFamily = UINT32_MAX;
    uint32_t transferFamily = UINT32_MAX;
    for (uint32_t i = 0; i < familyCount; i++) {
        VkQueueFlags flags = families[i].queueFamilyProperties.queueFlags;
        if ((flags & VK_QUEUE_COMPUTE_BIT) && !(flags & VK_QUEUE_GRAPHICS_BIT)) {
            computeFamily = i;
            break;
        }
    }
    for (uint32_t i = 0; i < familyCount && computeFamily == UINT32_MAX; i++) {
        if (families[i].queueFamilyProperties.queueFlags & VK_QUEUE_COMPUTE_BIT)
            computeFamily = i;
    }
    if (computeFamily == UINT32_MAX) {
        errorMessage = "The selected Vulkan device has no compute capable queue family";
        teardown();
        return false;
    }
    for (uint32_t i = 0; i < familyCount; i++) {
        VkQueueFlags flags = families[i].queueFamilyProperties.queueFlags;
        if ((flags & VK_QUEUE_TRANSFER_BIT) && !(flags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT))) {
            transferFamily = i;
            break;
        }
    }
    if (ignoreTransferFamily && transferFamily != UINT32_MAX) {
        transferFamilySkipped = true;
        transferFamily = UINT32_MAX;
    }
    computeFamilyQueues = families[computeFamily].queueFamilyProperties.queueCount;

    float priorities[3] = { 1.0f, 1.0f, 1.0f };
    VkDeviceQueueCreateInfo queueCreate[2] = {};
    uint32_t queueCreateCount = 0;
    /* Without a transfer family, a second compute queue where the family has one, so the core's
       uploads and downloads stay out of the queue every filter submits to. A queue of the same
       family, so buffers need no sharing between families. */
    const uint32_t computeQueueCount = transferFamily == UINT32_MAX ?
        std::min(computeQueueLimit, std::min(2u, families[computeFamily].queueFamilyProperties.queueCount)) : 1;
    /* And one more of the family for acquiring back what foreign APIs wrote, where it has one to
       spare; see handoffQueue(). */
    const bool spareHandoffQueue = computeQueueCount < computeQueueLimit &&
        computeQueueCount < families[computeFamily].queueFamilyProperties.queueCount;
    queueCreate[queueCreateCount].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueCreate[queueCreateCount].queueFamilyIndex = computeFamily;
    queueCreate[queueCreateCount].queueCount = computeQueueCount + (spareHandoffQueue ? 1 : 0);
    queueCreate[queueCreateCount].pQueuePriorities = priorities;
    queueCreateCount++;
    /* Two queues of the transfer family when it has them: uploads on one, downloads on the
       other, so the two PCIe directions run on two DMA engines at once. One engine already
       saturates one direction, so a third queue would buy nothing: measured on an RX 6900 XT,
       28 GB/s per direction and 28 GB/s aggregate with both directions on one queue, 51 GB/s
       aggregate with the download on the second, and 28.7 for two uploads on two queues. */
    uint32_t transferQueueCount = 0;
    if (transferFamily != UINT32_MAX) {
        transferQueueCount = std::min(2u, families[transferFamily].queueFamilyProperties.queueCount);
        queueCreate[queueCreateCount].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueCreate[queueCreateCount].queueFamilyIndex = transferFamily;
        queueCreate[queueCreateCount].queueCount = transferQueueCount;
        queueCreate[queueCreateCount].pQueuePriorities = priorities;
        queueCreateCount++;
    }

    /* Only what VS_VK_FEATURE_LIST names is enabled rather than echoing back everything the
       device offers; drivers specialize on disabled features and there is no reason to pay for
       paths nothing uses. Optional features are enabled when the device has them, which is what
       the earlier suitability check deliberately did not insist on. Device extensions follow
       the same philosophy: the core itself never depends on any. Enabled are the platform's opaque
       handle export pair when export is possible, and OptionalExtensions. */
    VSVulkanFeatureChain queried;
    vk.vkGetPhysicalDeviceFeatures2(physicalDeviceHandle, &queried.f2);
    VSVulkanFeatureChain enabled;
#define VS_VK_ENABLE_FEATURE(ver, member, req) \
    enabled.f##ver.member = (req == VS_VK_REQUIRED) ? VK_TRUE : queried.f##ver.member;
    VS_VK_FEATURE_LIST(VS_VK_ENABLE_FEATURE)
#undef VS_VK_ENABLE_FEATURE

    OptionalExtensions optionalExtensions(vk, physicalDeviceHandle);

    /* The one extension that is not a choice: a device advertising VK_KHR_portability_subset
       is invalid to create without it enabled, so a portability implementation is refused at
       vkCreateDevice otherwise. Spelled out rather than taken from the header macro, which
       lives in vulkan_beta.h behind VK_ENABLE_BETA_EXTENSIONS and would drag the provisional
       header into a build that wants nothing else from it. */
    const char *portabilitySubsetName = "VK_KHR_portability_subset";
    const bool portabilitySubset = deviceExtensionAvailable(vk, physicalDeviceHandle, portabilitySubsetName);

    for (;;) {
        extensionNames.clear();
        if (exportType)
            extensionNames.push_back(exportExtensionName);
        if (semaphoreExportType)
            extensionNames.push_back(semExportExtensionName);
        if (portabilitySubset)
            extensionNames.push_back(portabilitySubsetName);
        optionalExtensions.addNames(extensionNames);
        enabled.f14.pNext = optionalExtensions.chainFeatures();

        VkDeviceCreateInfo deviceCreate = {};
        deviceCreate.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        deviceCreate.pNext = &enabled.f2;
        deviceCreate.queueCreateInfoCount = queueCreateCount;
        deviceCreate.pQueueCreateInfos = queueCreate;
        deviceCreate.enabledExtensionCount = static_cast<uint32_t>(extensionNames.size());
        deviceCreate.ppEnabledExtensionNames = extensionNames.empty() ? nullptr : extensionNames.data();

        res = vk.vkCreateDevice(physicalDeviceHandle, &deviceCreate, nullptr, &deviceHandle);
        if (res == VK_SUCCESS)
            break;

        /* Some drivers offer an extension and then can't create a device with it. Going without it
           beats having no GPU, so the extensions are given up one at a time. That can't help
           against the errors named here, which have other causes. */
        const bool otherCause = res == VK_ERROR_OUT_OF_HOST_MEMORY || res == VK_ERROR_OUT_OF_DEVICE_MEMORY
            || res == VK_ERROR_TOO_MANY_OBJECTS || res == VK_ERROR_DEVICE_LOST;
        const char *givenUp = otherCause ? nullptr : optionalExtensions.dropLast();
        if (!givenUp) {
            errorMessage = "vkCreateDevice failed (VkResult " + std::to_string(res) + ")";
            deviceHandle = VK_NULL_HANDLE;
            teardown();
            return false;
        }
        givenUpExtensionNames.insert(givenUpExtensionNames.begin(), givenUp);
    }
    extensionNames.push_back(nullptr);

    if (!loader.loadDevice(deviceHandle, errorMessage)) {
        teardown();
        return false;
    }

    VkDeviceQueueInfo2 queueInfo = {};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
    queueInfo.queueFamilyIndex = computeFamily;
    queueInfo.queueIndex = 0;
    vk.vkGetDeviceQueue2(deviceHandle, &queueInfo, &computeQ.queue);
    computeQ.family = computeFamily;
    computeQ.index = 0;
    if (computeQueueCount >= 2) {
        /* The transfer queue, public one included: vqTransfer resolves here, and the core's
           uploads and downloads both run here, as they share the one transfer queue of a
           transfer family that has only one. */
        queueInfo.queueIndex = 1;
        vk.vkGetDeviceQueue2(deviceHandle, &queueInfo, &computeQ2.queue);
        computeQ2.family = computeFamily;
        computeQ2.index = 1;
        transferPtr = &computeQ2;
        downloadPtr = &computeQ2;
        queueInfo.queueIndex = 0;
    }
    if (spareHandoffQueue) {
        queueInfo.queueIndex = computeQueueCount;
        vk.vkGetDeviceQueue2(deviceHandle, &queueInfo, &handoffQ.queue);
        handoffQ.family = computeFamily;
        handoffQ.index = computeQueueCount;
        handoffPtr = &handoffQ;
        queueInfo.queueIndex = 0;
    }
    if (transferFamily != UINT32_MAX) {
        queueInfo.queueFamilyIndex = transferFamily;
        vk.vkGetDeviceQueue2(deviceHandle, &queueInfo, &transferQ.queue);
        transferQ.family = transferFamily;
        transferQ.index = 0;
        transferPtr = &transferQ;
        downloadPtr = &transferQ;
        if (transferQueueCount >= 2) {
            queueInfo.queueIndex = 1;
            vk.vkGetDeviceQueue2(deviceHandle, &queueInfo, &downloadQ.queue);
            downloadQ.family = transferFamily;
            downloadQ.index = 1;
            downloadPtr = &downloadQ;
        }
    }

    VkPhysicalDeviceIDProperties idProps = {};
    idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    VkPhysicalDeviceDriverProperties driverProps = {};
    driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    idProps.pNext = &driverProps;
    VkPhysicalDeviceProperties2 props2 = {};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &idProps;
    vk.vkGetPhysicalDeviceProperties2(physicalDeviceHandle, &props2);
    props = props2.properties;
    memcpy(driverNameStr, driverProps.driverName, sizeof(driverNameStr));
    memcpy(driverInfoStr, driverProps.driverInfo, sizeof(driverInfoStr));
    driverNameStr[sizeof(driverNameStr) - 1] = 0;
    driverInfoStr[sizeof(driverInfoStr) - 1] = 0;
    /* Off the driver ID rather than the name just copied, which is free form. See
       queueIdleBeforePoolDestroy for what this gates and why it is not done unconditionally. */
    queueIdleBeforePoolDestroyFlag = driverProps.driverID == VK_DRIVER_ID_MOLTENVK;
    unifiedMemoryFlag = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
                        props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    memcpy(uuid, idProps.deviceUUID, VK_UUID_SIZE);
    memcpy(luid, idProps.deviceLUID, VK_LUID_SIZE);
    nodeMask = idProps.deviceNodeMask;
    luidValid = idProps.deviceLUIDValid != 0;
    VkPhysicalDeviceMemoryProperties2 memProps2 = {};
    memProps2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    vk.vkGetPhysicalDeviceMemoryProperties2(physicalDeviceHandle, &memProps2);
    memProps = memProps2.memoryProperties;
    for (uint32_t i = 0; i < memProps.memoryHeapCount; i++) {
        if (memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            largestDeviceLocalHeapSize = std::max(largestDeviceLocalHeapSize, memProps.memoryHeaps[i].size);
    }
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if ((memProps.memoryTypes[i].propertyFlags & wanted) == wanted && !smallBarWindow(i))
            resizableBarFlag = true;
    }

    if (exportType) {
#ifdef VS_TARGET_OS_WINDOWS
        exportMemoryFn = vk.vkGetDeviceProcAddr(deviceHandle, "vkGetMemoryWin32HandleKHR");
#else
        exportMemoryFn = vk.vkGetDeviceProcAddr(deviceHandle, "vkGetMemoryFdKHR");
#endif
        if (!exportMemoryFn)
            exportType = static_cast<VkExternalMemoryHandleTypeFlagBits>(0);
    }
    if (semaphoreExportType) {
#ifdef VS_TARGET_OS_WINDOWS
        exportSemaphoreFn = vk.vkGetDeviceProcAddr(deviceHandle, "vkGetSemaphoreWin32HandleKHR");
#else
        exportSemaphoreFn = vk.vkGetDeviceProcAddr(deviceHandle, "vkGetSemaphoreFdKHR");
#endif
        if (!exportSemaphoreFn)
            semaphoreExportType = static_cast<VkExternalSemaphoreHandleTypeFlagBits>(0);
    }
    queueWaitIdleFn = vk.vkGetDeviceProcAddr(deviceHandle, "vkQueueWaitIdle");

    /* The memory types a plane may bind to, asked of a buffer made the way createBufferPooled
       makes one, plain and exportable: whether any of them is a host visible device local type
       an upload could write across the bus. */
    if (exportType && resizableBarFlag) {
        const auto allowsHostVisible = [&](bool exportable) {
            uint32_t families[2] = { computeQ.family, transferQ.family };
            VkExternalMemoryBufferCreateInfo externalInfo = {};
            externalInfo.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
            externalInfo.handleTypes = exportType;
            VkBufferCreateInfo bufferInfo = {};
            bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
            bufferInfo.pNext = exportable ? &externalInfo : nullptr;
            bufferInfo.size = 1 << 20;
            bufferInfo.usage = planeBufferUsage;
            if (hasTransferFamily()) {
                bufferInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
                bufferInfo.queueFamilyIndexCount = 2;
                bufferInfo.pQueueFamilyIndices = families;
            } else {
                bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            }
            VkBuffer probe = VK_NULL_HANDLE;
            if (vk.vkCreateBuffer(deviceHandle, &bufferInfo, nullptr, &probe) != VK_SUCCESS)
                return false;
            VkBufferMemoryRequirementsInfo2 reqInfo = {};
            reqInfo.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
            reqInfo.buffer = probe;
            VkMemoryRequirements2 req = {};
            req.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
            vk.vkGetBufferMemoryRequirements2(deviceHandle, &reqInfo, &req);
            vk.vkDestroyBuffer(deviceHandle, probe, nullptr);
            const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
                if ((req.memoryRequirements.memoryTypeBits & (1u << i)) &&
                        (memProps.memoryTypes[i].propertyFlags & wanted) == wanted && !smallBarWindow(i))
                    return true;
            }
            return false;
        };
        /* A discrete card counts as narrowing whether or not its driver does: NVIDIA's Windows
           driver lets an exportable buffer bind to its host visible device local type and then
           backs it with memory the card reaches at bus speed. A 1080p float box blur pass took
           1.0 to 1.6 ms there against 0.02 for the same type plain or device local memory
           exportable, on an RTX 4060 Ti, and every frame plane landed in it. Unified memory
           has no bus to lose, so there the driver alone decides. */
        exportNarrowsFlag = allowsHostVisible(false) && (!unifiedMemoryFlag || !allowsHostVisible(true));
    }

    state = State::Ready;
    return true;
#endif
}

void VSVulkanDevice::waitQueueIdle(VSVulkanQueue &queue) {
    if (!queueWaitIdleFn || !queue.handle() || deviceLost())
        return;
    std::lock_guard<VSVulkanQueue> lock(queue);
    VS_LOCK_HELD(vsLockQueue);
    /* Nothing to report: the caller fixed its decision about retiring its objects before
       calling, from waitAll and deviceLost, and a failure here is device loss -- already one of
       those two, so a result could change nothing. */
    reinterpret_cast<PFN_vkQueueWaitIdle>(queueWaitIdleFn)(queue.handle());
}

bool VSVulkanDevice::exportSemaphore(VkSemaphore semaphore, intptr_t &handle, std::string &errorMessage) {
    if (!semaphoreExportType || !exportSemaphoreFn) {
        errorMessage = "Semaphore export is not available on this device";
        return false;
    }
#ifdef VS_TARGET_OS_WINDOWS
    VkSemaphoreGetWin32HandleInfoKHR getInfo = {};
    getInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR;
    getInfo.semaphore = semaphore;
    getInfo.handleType = semaphoreExportType;
    HANDLE h = nullptr;
    VkResult res = reinterpret_cast<PFN_vkGetSemaphoreWin32HandleKHR>(exportSemaphoreFn)(deviceHandle, &getInfo, &h);
    if (res != VK_SUCCESS) {
        errorMessage = "vkGetSemaphoreWin32HandleKHR failed (VkResult " + std::to_string(res) +
            "); the semaphore was probably not created exportable";
        return false;
    }
    handle = reinterpret_cast<intptr_t>(h);
#else
    VkSemaphoreGetFdInfoKHR getInfo = {};
    getInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
    getInfo.semaphore = semaphore;
    getInfo.handleType = semaphoreExportType;
    int fd = -1;
    VkResult res = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(exportSemaphoreFn)(deviceHandle, &getInfo, &fd);
    if (res != VK_SUCCESS) {
        errorMessage = "vkGetSemaphoreFdKHR failed (VkResult " + std::to_string(res) +
            "); the semaphore was probably not created exportable";
        return false;
    }
    handle = static_cast<intptr_t>(fd);
#endif
    return true;
}

bool VSVulkanDevice::exportTimelineSemaphore(VkSemaphore semaphore, intptr_t &handle, std::string &errorMessage) {
#ifdef VS_TARGET_OS_WINDOWS
    {
        /* Under the mutex so that threads exporting one timeline make a single handle between
           them, and so the timeline's destruction cannot close it mid duplication. */
        std::lock_guard<std::mutex> lock(exportableTimelinesMutex);
        auto timeline = exportableTimelines.find(semaphore);
        if (timeline != exportableTimelines.end()) {
            if (!timeline->second && !exportSemaphore(semaphore, timeline->second, errorMessage))
                return false;
            HANDLE duplicate = nullptr;
            if (!DuplicateHandle(GetCurrentProcess(), reinterpret_cast<HANDLE>(timeline->second), GetCurrentProcess(),
                    &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                errorMessage = "DuplicateHandle failed for an exported timeline semaphore (error " +
                    std::to_string(GetLastError()) + ")";
                return false;
            }
            handle = reinterpret_cast<intptr_t>(duplicate);
            return true;
        }
    }
#endif
    return exportSemaphore(semaphore, handle, errorMessage);
}

void VSVulkanDevice::addExportableTimeline(VkSemaphore semaphore) {
#ifdef VS_TARGET_OS_WINDOWS
    if (!semaphoreExportType)
        return;
    std::lock_guard<std::mutex> lock(exportableTimelinesMutex);
    exportableTimelines.emplace(semaphore, 0);
#else
    (void)semaphore;
#endif
}

void VSVulkanDevice::removeExportableTimeline(VkSemaphore semaphore) {
#ifdef VS_TARGET_OS_WINDOWS
    /* Not gated on semaphoreExportType like adding: the map itself says whether this timeline
       was recorded, so the two pair up however the device's export support was settled. */
    std::lock_guard<std::mutex> lock(exportableTimelinesMutex);
    auto timeline = exportableTimelines.find(semaphore);
    if (timeline == exportableTimelines.end())
        return;
    if (timeline->second)
        CloseHandle(reinterpret_cast<HANDLE>(timeline->second));
    exportableTimelines.erase(timeline);
#else
    (void)semaphore;
#endif
}

bool VSVulkanDevice::waitTimelines(const VkSemaphore *semaphores, const uint64_t *values, uint32_t count) {
    if (!count)
        return true;
    VS_LOCK_GPU_WAIT();
    if (deviceLost())
        return false;
    VkSemaphoreWaitInfo waitInfo = {};
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    waitInfo.semaphoreCount = count;
    waitInfo.pSemaphores = semaphores;
    waitInfo.pValues = values;
    for (int attempt = 0; attempt < 16; attempt++) {
        VkResult res = vk.vkWaitSemaphores(deviceHandle, &waitInfo, UINT64_MAX);
        if (res == VK_ERROR_DEVICE_LOST) {
            markDeviceLost();
            return false;
        }
        if (res == VK_SUCCESS) {
            /* Returning is not proof the work ran. A reset can force-signal every timeline
               past everything, so a wait on one is satisfied at once by a value no submission
               produced -- which is how a wait could report a frame complete that the GPU
               abandoned. Ask what value actually satisfied it: one counter query per
               semaphore, nothing against the ~0.2 ms a submission costs, at the one point
               where "the GPU finished" becomes a fact the caller acts on.

               This catches the reset behaviours that are observable at all. One is not: a
               driver that answers a reset by signalling exactly the values the abandoned
               submissions were going to signal passes every check here, and this then does
               report work complete that never ran. Measured on Linux/RADV, recorded in
               section 2a of vsvulkanexec_protocol.md, and left as it is because no Vulkan
               call separates that case from a real completion.

               Each of the query's three outcomes means something different, and folding them
               into one condition lost the most important: a query answering DEVICE_LOST is the
               loss reported outright, and treating that as "not the sentinel, carry on" made
               this return established completion on a device that had just said it was gone.
               An allocation failure in the query establishes nothing either way, so it retries
               with the wait rather than being read as a pass. */
            bool verified = true;
            for (uint32_t i = 0; i < count; i++) {
                uint64_t reached = 0;
                const VkResult counterRes = vk.vkGetSemaphoreCounterValue(deviceHandle, semaphores[i], &reached);
                if (counterRes == VK_ERROR_DEVICE_LOST || (counterRes == VK_SUCCESS && reached >= resetTimelineValue)) {
                    markDeviceLost();
                    return false;
                }
                if (counterRes != VK_SUCCESS) {
                    verified = false;
                    break;
                }
            }
            if (verified) {
                /* One last look at the flag, because another thread may have latched the loss
                   while this one sat in the wait above. The checks in this function all speak
                   for the calling thread alone: a wait entered before the reset asks its own
                   counter, gets an ordinary value, and would report completion for work the
                   reset abandoned -- while a sibling worker that submitted a moment later has
                   already been told the device is gone. With several workers in flight that is
                   the ordinary shape of a reset, not an edge case, and every one of those
                   frames would otherwise be handed out as good. Erring towards failure costs
                   nothing real: once the flag is set the core is finished either way, and a
                   frame that genuinely completed just before the reset is not worth the risk of
                   passing off one that did not. */
                if (deviceLost())
                    return false;
                return true;
            }
        }
        /* Out of host or device memory, the only other result either call has. Give the
           allocator a moment rather than spinning on it. */
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

bool VSVulkanDevice::flushDeviceWrites(const VkSemaphore *waitSemaphores, const uint64_t *waitValues, uint32_t waitCount,
    std::string &errorMessage) {
    std::lock_guard<std::mutex> lock(flushMutex);
    VS_LOCK_HELD(vsLockFlush);
    if (deviceLost()) {
        errorMessage = deviceLostMessage();
        return false;
    }

    /* Waits become device side dependencies of the availability submission; dropping one
       would let the barrier run before a producer finished, so too many is a hard error
       exactly like the exec pool's submit. */
    constexpr uint32_t maxFlushWaits = 8;
    if (waitCount > maxFlushWaits) {
        errorMessage = "flushDeviceWrites cannot wait on more than " + std::to_string(maxFlushWaits) +
            " distinct timelines";
        return false;
    }

    if (!flushPool) {
        VkCommandPoolCreateInfo poolInfo = {};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        poolInfo.queueFamilyIndex = computeQ.family;
        if (vk.vkCreateCommandPool(deviceHandle, &poolInfo, nullptr, &flushPool) != VK_SUCCESS) {
            errorMessage = "vkCreateCommandPool failed for the flush context";
            return false;
        }
        VkCommandBufferAllocateInfo allocInfo = {};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = flushPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        if (vk.vkAllocateCommandBuffers(deviceHandle, &allocInfo, &flushCmd) != VK_SUCCESS) {
            vk.vkDestroyCommandPool(deviceHandle, flushPool, nullptr);
            flushPool = VK_NULL_HANDLE;
            flushCmd = VK_NULL_HANDLE;
            errorMessage = "vkAllocateCommandBuffers failed for the flush context";
            return false;
        }
        VkSemaphoreTypeCreateInfo typeInfo = {};
        typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo semInfo = {};
        semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        semInfo.pNext = &typeInfo;
        if (vk.vkCreateSemaphore(deviceHandle, &semInfo, nullptr, &flushTimeline) != VK_SUCCESS) {
            /* All or nothing: leaving the pool behind would make the next call skip this
               block and submit against a null timeline. */
            vk.vkDestroyCommandPool(deviceHandle, flushPool, nullptr);
            flushPool = VK_NULL_HANDLE;
            flushCmd = VK_NULL_HANDLE;
            flushTimeline = VK_NULL_HANDLE;
            errorMessage = "vkCreateSemaphore failed for the flush context";
            return false;
        }
    }

    /* The one flush context is shared by every caller, and a failed wait leaves its command
       buffer pending: the submission was accepted and the GPU may still be executing it, so
       resetting it for the next caller is invalid usage. Settle that first, and refuse rather
       than reset if it cannot be settled -- the caller gets an error, and the next one tries
       again, which is what a transient allocation failure deserves. */
    if (flushPending) {
        if (!waitTimelines(&flushTimeline, &flushValue, 1)) {
            errorMessage = deviceLost() ? deviceLostMessage()
                : "the previous flush submission is still pending and waiting for it failed";
            return false;
        }
        flushPending = false;
    }

    if (vk.vkResetCommandBuffer(flushCmd, 0) != VK_SUCCESS) {
        errorMessage = "vkResetCommandBuffer failed for the flush";
        return false;
    }
    VkCommandBufferBeginInfo begin = {};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vk.vkBeginCommandBuffer(flushCmd, &begin) != VK_SUCCESS) {
        errorMessage = "vkBeginCommandBuffer failed for the flush";
        return false;
    }
    VkMemoryBarrier2 barrier = {};
    barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2;
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep = {};
    dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &barrier;
    vk.vkCmdPipelineBarrier2(flushCmd, &dep);
    if (vk.vkEndCommandBuffer(flushCmd) != VK_SUCCESS) {
        errorMessage = "vkEndCommandBuffer failed for the flush";
        return false;
    }

    VkCommandBufferSubmitInfo cmdInfo = {};
    cmdInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdInfo.commandBuffer = flushCmd;
    VkSemaphoreSubmitInfo waits[maxFlushWaits] = {};
    const uint32_t usedWaits = waitCount;
    for (uint32_t i = 0; i < usedWaits; i++) {
        waits[i].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
        waits[i].semaphore = waitSemaphores[i];
        waits[i].value = waitValues[i];
        waits[i].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
    VkSemaphoreSubmitInfo signal = {};
    signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signal.semaphore = flushTimeline;
    signal.value = ++flushValue;
    signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 submit = {};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submit.waitSemaphoreInfoCount = usedWaits;
    submit.pWaitSemaphoreInfos = usedWaits ? waits : nullptr;
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cmdInfo;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos = &signal;
    VkResult res;
    {
        std::lock_guard<VSVulkanQueue> queueLock(computeQ);
        VS_LOCK_HELD(vsLockQueue);
        res = vk.vkQueueSubmit2(computeQ.queue, 1, &submit, VK_NULL_HANDLE);
    }
    if (res != VK_SUCCESS) {
        /* The same record the exec pool's submit keeps: on a driver that does report the loss
           this is where the flush hears it, and without it the rest of the core would carry on
           submitting -- and the next flush would reset a command buffer whose state after a
           lost submit is undefined. */
        if (res == VK_ERROR_DEVICE_LOST)
            markDeviceLost();
        errorMessage = "vkQueueSubmit2 failed for the flush (VkResult " + std::to_string(res) + ")";
        return false;
    }
    /* Accepted, so from here the command buffer is the GPU's until this value is reached.
       A failed submit signals nothing and leaves the value burned, which is harmless: gaps
       are legal on a timeline and the next call signals a higher one. */
    flushPending = true;

    if (!waitTimelines(&flushTimeline, &flushValue, 1)) {
        errorMessage = deviceLost() ? deviceLostMessage() : "waiting for the flush submission failed";
        return false;
    }
    flushPending = false;
    return true;
}

bool VSVulkanDevice::exportMemory(VkDeviceMemory memory, intptr_t &handle, std::string &errorMessage) {
    if (!exportType || !exportMemoryFn) {
        errorMessage = "Memory export is not available on this device";
        return false;
    }
#ifdef VS_TARGET_OS_WINDOWS
    VkMemoryGetWin32HandleInfoKHR getInfo = {};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR;
    getInfo.memory = memory;
    getInfo.handleType = exportType;
    HANDLE h = nullptr;
    VkResult res = reinterpret_cast<PFN_vkGetMemoryWin32HandleKHR>(exportMemoryFn)(deviceHandle, &getInfo, &h);
    if (res != VK_SUCCESS) {
        errorMessage = "vkGetMemoryWin32HandleKHR failed (VkResult " + std::to_string(res) + ")";
        return false;
    }
    handle = reinterpret_cast<intptr_t>(h);
#else
    VkMemoryGetFdInfoKHR getInfo = {};
    getInfo.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    getInfo.memory = memory;
    getInfo.handleType = exportType;
    int fd = -1;
    VkResult res = reinterpret_cast<PFN_vkGetMemoryFdKHR>(exportMemoryFn)(deviceHandle, &getInfo, &fd);
    if (res != VK_SUCCESS) {
        errorMessage = "vkGetMemoryFdKHR failed (VkResult " + std::to_string(res) + ")";
        return false;
    }
    handle = static_cast<intptr_t>(fd);
#endif
    return true;
}

VkDeviceSize VSVulkanDevice::memoryBudget() const {
    uint32_t bestHeap = UINT32_MAX;
    VkDeviceSize bestSize = 0;
    for (uint32_t i = 0; i < memProps.memoryHeapCount; i++) {
        if ((memProps.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) && memProps.memoryHeaps[i].size > bestSize) {
            bestHeap = i;
            bestSize = memProps.memoryHeaps[i].size;
        }
    }

    if (memoryBudgetFlag && bestHeap != UINT32_MAX) {
        VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {};
        budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
        VkPhysicalDeviceMemoryProperties2 props = {};
        props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        props.pNext = &budget;
        vk.vkGetPhysicalDeviceMemoryProperties2(physicalDeviceHandle, &props);
        if (budget.heapBudget[bestHeap])
            return budget.heapBudget[bestHeap];
    }

    return bestSize;
}

void VSVulkanDevice::registerExecPool(VSVulkanExecPool *pool) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    failIfRunningReleasesLocked("createGPUExecPool");
    execPools.push_back(pool);
}

void vulkanFatal(const char *message) {
    fprintf(stderr, "VapourSynth encountered a fatal error: %s\n", message);
    std::terminate();
}

bool VSVulkanDevice::execReleasesPending(const VSVulkanExecPool *pool, uint64_t before) const {
    const std::thread::id me = std::this_thread::get_id();
    for (const ExecReleaseBatch &batch : execReleasesInFlight) {
        if ((!pool || batch.pool == pool) && batch.thread != me && batch.id < before)
            return true;
    }
    return false;
}

void VSVulkanDevice::failIfRunningReleasesLocked(const char *what) const {
    const std::thread::id me = std::this_thread::get_id();
    for (const ExecReleaseBatch &batch : execReleasesInFlight) {
        if (batch.thread == me) {
            std::string message = std::string(what) + " called from a release callback, which may only free";
            vulkanFatal(message.c_str());
        }
    }
}

void VSVulkanDevice::failIfHoldingForeignContext(const VSVulkanExecPool *self, const char *what) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    for (const VSVulkanExecPool *pool : execPools) {
        if (pool == self || !pool->holdsContextOwnedByThisThread())
            continue;
        std::string message = std::string(what) +
            " called by a thread already holding a context of another pool; hold one at a time and let a timeline value carry the dependency";
        vulkanFatal(message.c_str());
    }
}

void VSVulkanDevice::failIfRunningReleases(const char *what) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    failIfRunningReleasesLocked(what);
}

void VSVulkanDevice::unregisterExecPool(VSVulkanExecPool *pool) {
    std::unique_lock<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    failIfRunningReleasesLocked("freeGPUExecPool");
    execPools.erase(std::remove(execPools.begin(), execPools.end(), pool), execPools.end());
    /* Off the list, no sweep can detach anything more; what one already detached is still
       being released on its thread, and the pool's owner is about to free the objects those
       releases hand back to, so this returns only when that thread is done with them. The
       entry is removed and the wake-up sent under this mutex, so the releasing thread is
       finished with the pool before the caller can destroy it. */
    execReleaseCv.wait(lock, [this, pool]() { return !execReleasesPending(pool, UINT64_MAX); });
}

bool VSVulkanDevice::detachExecReleases(VSVulkanExecPool *pool, std::vector<VSVulkanExecRetained> &out) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    const size_t before = out.size();
    pool->detachCompleted(out);
    if (out.size() == before)
        return false;
    execReleasesInFlight.push_back({ pool, std::this_thread::get_id(), nextExecReleaseBatch++ });
    return true;
}

void VSVulkanDevice::beginExecReleases(VSVulkanExecPool *pool) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    execReleasesInFlight.push_back({ pool, std::this_thread::get_id(), nextExecReleaseBatch++ });
}

void VSVulkanDevice::endExecReleasesLocked(VSVulkanExecPool *pool, std::thread::id thread) {
    for (auto it = execReleasesInFlight.end(); it != execReleasesInFlight.begin();) {
        --it;
        if (it->pool == pool && it->thread == thread) {
            execReleasesInFlight.erase(it);
            return;
        }
    }
}

void VSVulkanDevice::endExecReleases(VSVulkanExecPool *pool) {
    /* Notified under the mutex: a waiter woken by this must not find the pool gone before
       the entry was removed, and this thread must be done with the pool before the waiter
       can free it. */
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    endExecReleasesLocked(pool, std::this_thread::get_id());
    execReleaseCv.notify_all();
}

void VSVulkanDevice::waitExecReleases(VSVulkanExecPool *pool) {
    std::unique_lock<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    execReleaseCv.wait(lock, [this, pool]() { return !execReleasesPending(pool, UINT64_MAX); });
}

void VSVulkanDevice::waitForeignExecReleases() {
    /* Only the batches that exist now: these are the ones that can hand back the memory the
       caller just failed to get, while batches started later would keep the wait going under
       any sustained load. Unbounded, because a batch cannot wait on anything this thread
       holds: a release callback may only free, and a batch registered by an acquire covers
       the acquirer's GPU wait, which completes on its own. A release that never returns is a
       broken plugin, and hangs freeGPUExecPool exactly the same way. */
    std::unique_lock<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    const uint64_t before = nextExecReleaseBatch;
    execReleaseCv.wait(lock, [this, before]() { return !execReleasesPending(nullptr, before); });
}

void VSVulkanDevice::sweepExecPools() {
    /* The registry lock covers the walk only. The releases are collected under it and run
       once it is dropped: they are plugin code, which may take its own locks and must never
       run under a core lock. Every pool that handed something over is registered as a batch
       in flight until its releases have run, which is what its unregistration waits for; a
       release callback may only free, and the calls that could wait on a batch -- acquire,
       allocation, creating, freeing or waiting on a pool -- fail fatally from inside one. */
    std::vector<VSVulkanExecRetained> detached;
    std::vector<VSVulkanExecPool *> inFlight;
    {
        std::lock_guard<std::mutex> lock(execPoolsMutex);
        VS_LOCK_HELD(vsLockExecPools);
        const std::thread::id me = std::this_thread::get_id();
        for (VSVulkanExecPool *pool : execPools) {
            const size_t before = detached.size();
            pool->detachCompleted(detached);
            if (detached.size() != before) {
                execReleasesInFlight.push_back({ pool, me, nextExecReleaseBatch++ });
                inFlight.push_back(pool);
            }
        }
    }
    if (inFlight.empty())
        return;
    VSVulkanExecPool::runReleases(detached);
    {
        /* One lock and one wake-up for the whole sweep, taken under the mutex for the same
           reason endExecReleases does it: a waiter woken here finds its pool's entry gone
           and this thread finished with the pool. */
        std::lock_guard<std::mutex> lock(execPoolsMutex);
        VS_LOCK_HELD(vsLockExecPools);
        const std::thread::id me = std::this_thread::get_id();
        for (VSVulkanExecPool *pool : inFlight)
            endExecReleasesLocked(pool, me);
        execReleaseCv.notify_all();
    }
}

bool VSVulkanDevice::ensureQueueProgress(VSVulkanQueue &queue) {
    std::lock_guard<std::mutex> lock(execPoolsMutex);
    VS_LOCK_HELD(vsLockExecPools);
    if (queue.progress.load(std::memory_order_relaxed))
        return true;
    VkSemaphoreTypeCreateInfo typeInfo = {};
    typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo semaphoreInfo = {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphoreInfo.pNext = &typeInfo;
    /* Created into a local and published afterwards: the driver writes the handle through
       the pointer it is given, which an atomic cannot hand out. */
    VkSemaphore created = VK_NULL_HANDLE;
    if (vk.vkCreateSemaphore(deviceHandle, &semaphoreInfo, nullptr, &created) != VK_SUCCESS)
        return false;
    queue.progress.store(created, std::memory_order_release);
    return true;
}

void VSVulkanDevice::execAdmissionGate() {
    for (;;) {
        /* Read every round rather than once before the loop. setMaxVRAMUse moves this budget,
           and a thread already asleep here has to see the new one: with a snapshot, raising
           the limit let new arrivals straight through while an older waiter kept testing the
           threshold it had entered on, sleeping out its poll for room it already had. Zero
           disables the gate, so that is tested here too rather than only on the way in. */
        const uint64_t budget = execRetainedBudget.load(std::memory_order_relaxed);
        if (!budget || execRetainedBytes.load(std::memory_order_relaxed) <= budget)
            return;
        /* Nothing will complete again, and the bytes belong to submissions that never will,
           so waiting for them is waiting forever. */
        if (deviceLost())
            return;
        /* The progress counters are sampled before the sweep, so a completion landing between
           the two is either reaped by the sweep or still ahead of the wait target below, and
           the wait then returns at once. Sampled after, a counter would already include that
           completion while the sweep had missed its bytes, and the wait would sleep out its
           whole timeout on an idle device. Each handle is loaded once and used throughout the
           round: a pool created underneath us may publish one at any point, and the wait has
           to name the semaphore its counter was read from. */
        VkSemaphore progressSems[queueObjectCount];
        uint64_t targets[queueObjectCount];
        uint32_t waitCount = 0;
        for (VSVulkanQueue *queue : allQueues) {
            VkSemaphore progressSem = queue->progress.load(std::memory_order_acquire);
            uint64_t counter = 0;
            if (!progressSem || vk.vkGetSemaphoreCounterValue(deviceHandle, progressSem, &counter) != VK_SUCCESS)
                continue;
            /* A progress timeline is force-signalled by a reset like every other, and the
               target below is counter + 1, which wraps to zero and is therefore already
               reached: without this the gate would spin at full speed sweeping pools that can
               never complete. */
            if (counter >= resetTimelineValue) {
                markDeviceLost();
                return;
            }
            progressSems[waitCount] = progressSem;
            targets[waitCount] = counter + 1;
            waitCount++;
        }
        /* Reap everything already completed — a gated thread must collect for itself, since
           the case where every worker stands here is exactly the one where nobody else is
           left to sweep. */
        sweepExecPools();
        if (execRetainedBytes.load(std::memory_order_relaxed) <= budget)
            return;
        if (!waitCount)
            return; /* no wakeup available: running past the budget beats spinning */
        /* Sleep until a submission on any queue completes. The bound is not decorative: a
           completed context that an acquirer claimed first settles its bytes on the host,
           and nothing signals these semaphores for that, so the poll is what covers it until
           there is a host-signalled wake-up. Every counted byte does belong to a submission
           whose completion signals one of them, since a pool meters only once its queue has
           a progress timeline. */
        VkSemaphoreWaitInfo waitInfo = {};
        waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        waitInfo.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
        waitInfo.semaphoreCount = waitCount;
        waitInfo.pSemaphores = progressSems;
        waitInfo.pValues = targets;
        /* Any error, not just device loss: a failing wait returns immediately, so looping
           on it would busy-spin with no pacing left. Same policy as the counter read above:
           running past the budget beats spinning. */
        VkResult waitRes = vk.vkWaitSemaphores(deviceHandle, &waitInfo, 50000000ull);
        /* Device loss is latched where it is heard (I29), and this wait can be the first to
           hear it: L21 parked every worker here behind a submission the reset could not
           complete while the driver had deferred the submit that would otherwise have
           reported, so the loss reached the core through this wait and nothing else. */
        if (waitRes == VK_ERROR_DEVICE_LOST)
            markDeviceLost();
        if (waitRes != VK_SUCCESS && waitRes != VK_TIMEOUT)
            return;
    }
}

bool VSVulkanDevice::smallBarWindow(uint32_t typeIndex) const {
    const VkMemoryPropertyFlags flags = memProps.memoryTypes[typeIndex].propertyFlags;
    if (!(flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) || !(flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        return false;
    return memProps.memoryHeaps[memProps.memoryTypes[typeIndex].heapIndex].size < largestDeviceLocalHeapSize / 2;
}

uint32_t VSVulkanDevice::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) const {
    VkMemoryPropertyFlags both = required | preferred;
    /* A preference never lands on a BAR window: the type is there on every discrete card, but
       without resizable BAR its heap is 256 MiB, and pooling frames into it by preference would
       run it dry and fail the allocation with the ladder unable to help. The second loop still
       honours a caller that requires the combination outright. */
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & both) == both && !smallBarWindow(i))
            return i;
    }
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((typeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & required) == required)
            return i;
    }
    return UINT32_MAX;
}

bool VSVulkanDevice::createBuffer(VSVulkanBuffer &buffer, VkDeviceSize size, VkBufferUsageFlags usage,
    VkMemoryPropertyFlags requiredFlags, VkMemoryPropertyFlags preferredFlags, std::string &errorMessage) {
    buffer = {};

    uint32_t families[2] = { computeQ.family, transferQ.family };
    VkBufferCreateInfo bufferInfo = {};
    bufferInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufferInfo.size = size;
    bufferInfo.usage = usage;
    if (hasTransferFamily()) {
        bufferInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
        bufferInfo.queueFamilyIndexCount = 2;
        bufferInfo.pQueueFamilyIndices = families;
    } else {
        bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    VkResult res = vk.vkCreateBuffer(deviceHandle, &bufferInfo, nullptr, &buffer.buffer);
    if (res != VK_SUCCESS) {
        errorMessage = "vkCreateBuffer failed (VkResult " + std::to_string(res) + ")";
        return false;
    }

    VkBufferMemoryRequirementsInfo2 reqInfo = {};
    reqInfo.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
    reqInfo.buffer = buffer.buffer;
    VkMemoryRequirements2 req = {};
    req.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    vk.vkGetBufferMemoryRequirements2(deviceHandle, &reqInfo, &req);

    uint32_t typeIndex = findMemoryType(req.memoryRequirements.memoryTypeBits, requiredFlags, preferredFlags);
    if (typeIndex == UINT32_MAX) {
        errorMessage = "No memory type provides the requested properties for this buffer";
        destroyBuffer(buffer);
        return false;
    }

    /* Device addresses need opting in on the allocation as well as the buffer. */
    VkMemoryAllocateFlagsInfo allocFlags = {};
    allocFlags.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    allocFlags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo allocInfo = {};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
        allocInfo.pNext = &allocFlags;
    allocInfo.allocationSize = req.memoryRequirements.size;
    allocInfo.memoryTypeIndex = typeIndex;

    res = vk.vkAllocateMemory(deviceHandle, &allocInfo, nullptr, &buffer.memory);
    if (res != VK_SUCCESS) {
        errorMessage = "vkAllocateMemory failed for a buffer of " + std::to_string(size) + " bytes (VkResult " +
            std::to_string(res) + ")";
        destroyBuffer(buffer);
        return false;
    }

    VkBindBufferMemoryInfo bindInfo = {};
    bindInfo.sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
    bindInfo.buffer = buffer.buffer;
    bindInfo.memory = buffer.memory;
    res = vk.vkBindBufferMemory2(deviceHandle, 1, &bindInfo);
    if (res != VK_SUCCESS) {
        errorMessage = "vkBindBufferMemory2 failed (VkResult " + std::to_string(res) + ")";
        destroyBuffer(buffer);
        return false;
    }

    buffer.size = size;
    buffer.memoryFlags = memProps.memoryTypes[typeIndex].propertyFlags;

    /* Accounted as the driver committed it -- the requirement size, not the request -- and
       to the pool the memory actually came from: device local into the VRAM pool, anything
       else (a discrete card's host cached staging is system RAM) into the host pool.
       Recorded on the buffer so destroyBuffer returns exactly what was reported. */
    const bool deviceLocal = (buffer.memoryFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
    if (deviceLocal ? accountFn != nullptr : hostAccountFn != nullptr) {
        buffer.accountedBytes = req.memoryRequirements.size;
        buffer.accountedHost = !deviceLocal;
        if (deviceLocal)
            accountAllocation(static_cast<int64_t>(buffer.accountedBytes));
        else
            accountHostAllocation(static_cast<int64_t>(buffer.accountedBytes));
    }

    if (buffer.memoryFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        VkMemoryMapInfo mapInfo = {};
        mapInfo.sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO;
        mapInfo.memory = buffer.memory;
        mapInfo.size = VK_WHOLE_SIZE;
        res = vk.vkMapMemory2(deviceHandle, &mapInfo, &buffer.mapped);
        if (res != VK_SUCCESS) {
            errorMessage = "vkMapMemory2 failed (VkResult " + std::to_string(res) + ")";
            destroyBuffer(buffer);
            return false;
        }
    }

    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfo addressInfo = {};
        addressInfo.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        addressInfo.buffer = buffer.buffer;
        buffer.address = vk.vkGetBufferDeviceAddress(deviceHandle, &addressInfo);
    }

    return true;
}

void VSVulkanDevice::destroyBuffer(VSVulkanBuffer &buffer) {
    if (buffer.poolBlock) {
        /* The block owns the memory and its mapping; only the buffer object and the region go. */
        if (buffer.buffer)
            vk.vkDestroyBuffer(deviceHandle, buffer.buffer, nullptr);
        allocator.free(*this, buffer.poolBlock, buffer.poolOffset, buffer.poolSize);
        buffer = {};
        return;
    }
    if (buffer.mapped) {
        VkMemoryUnmapInfo unmapInfo = {};
        unmapInfo.sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO;
        unmapInfo.memory = buffer.memory;
        vk.vkUnmapMemory2(deviceHandle, &unmapInfo);
    }
    if (buffer.buffer)
        vk.vkDestroyBuffer(deviceHandle, buffer.buffer, nullptr);
    if (buffer.memory)
        vk.vkFreeMemory(deviceHandle, buffer.memory, nullptr);
    if (buffer.accountedBytes) {
        if (buffer.accountedHost)
            accountHostAllocation(-static_cast<int64_t>(buffer.accountedBytes));
        else
            accountAllocation(-static_cast<int64_t>(buffer.accountedBytes));
    }
    buffer = {};
}

bool VSVulkanDevice::enumerateDevices(std::vector<VSVulkanDeviceInfo> &devices, std::string &errorMessage) {
    devices.clear();
#ifdef VS_NO_GPU_SUPPORT
    errorMessage = noGPUSupportMessage();
    return false;
#else

    VSVulkanLoader loader;
    if (!loader.initialize(errorMessage))
        return false;
    uint32_t loaderVersion = 0;
    if (!loader.checkInstanceVersion(VS_VULKAN_API_VERSION, loaderVersion, errorMessage))
        return false;
    const VSVulkanFunctions &vkf = loader.functions();

    VkInstance instance = VK_NULL_HANDLE;
    VkResult res = createBareInstance(vkf, 0, nullptr, 0, nullptr, instance);
    if (res != VK_SUCCESS) {
        errorMessage = "vkCreateInstance failed (VkResult " + std::to_string(res) + ")";
        return false;
    }
    if (!loader.loadInstance(instance, errorMessage)) {
        if (vkf.vkDestroyInstance)
            vkf.vkDestroyInstance(instance, nullptr);
        return false;
    }

    uint32_t deviceCount = 0;
    res = vkf.vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);
    if (res != VK_SUCCESS) {
        errorMessage = "vkEnumeratePhysicalDevices failed (VkResult " + std::to_string(res) + ")";
        vkf.vkDestroyInstance(instance, nullptr);
        return false;
    }
    std::vector<VkPhysicalDevice> handles(deviceCount);
    if (deviceCount) {
        res = vkf.vkEnumeratePhysicalDevices(instance, &deviceCount, handles.data());
        /* VK_INCOMPLETE only means the list moved between the two calls; deviceCount holds
           how many handles were actually written either way. */
        if (res != VK_SUCCESS && res != VK_INCOMPLETE) {
            errorMessage = "vkEnumeratePhysicalDevices failed (VkResult " + std::to_string(res) + ")";
            vkf.vkDestroyInstance(instance, nullptr);
            return false;
        }
    }

    for (uint32_t i = 0; i < deviceCount; i++) {
        VSVulkanDeviceInfo info;

        VkPhysicalDeviceIDProperties idProps = {};
        idProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 p2 = {};
        p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        p2.pNext = &idProps;
        vkf.vkGetPhysicalDeviceProperties2(handles[i], &p2);
        info.name = p2.properties.deviceName;
        info.type = p2.properties.deviceType;
        memcpy(info.uuid, idProps.deviceUUID, VK_UUID_SIZE);
        memcpy(info.luid, idProps.deviceLUID, VK_LUID_SIZE);
        info.nodeMask = idProps.deviceNodeMask;
        info.luidValid = idProps.deviceLUIDValid != 0;

        info.deviceLocalMemory = largestDeviceLocalHeap(vkf, handles[i]);
        info.usable = deviceSuitable(vkf, handles[i], info.apiVersion, info.reason);
        devices.push_back(std::move(info));
    }

    vkf.vkDestroyInstance(instance, nullptr);
    return true;
#endif
}

/* The one place a producer timeline is made, so the export opt-in, its registration for
   exportGPUSemaphore and the value semantics are decided once for core exec pools and third
   party filters alike. */
VSVulkanTimeline *VSVulkanTimeline::create(VSVulkanDevice &device, std::string &errorMessage, bool poolOwned) {
    VkExportSemaphoreCreateInfo exportInfo = {};
    exportInfo.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
    exportInfo.handleTypes = device.semaphoreExportHandleType();
    VkSemaphoreTypeCreateInfo typeInfo = {};
    typeInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    typeInfo.pNext = device.semaphoreExportHandleType() ? &exportInfo : nullptr;
    typeInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    typeInfo.initialValue = 0;
    VkSemaphoreCreateInfo semaphoreInfo = {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    semaphoreInfo.pNext = &typeInfo;

    VkSemaphore semaphore = VK_NULL_HANDLE;
    VkResult res = device.vk.vkCreateSemaphore(device.device(), &semaphoreInfo, nullptr, &semaphore);
    if (res != VK_SUCCESS) {
        errorMessage = "vkCreateSemaphore failed for a producer timeline (VkResult " + std::to_string(res) + ")";
        return nullptr;
    }
    device.addExportableTimeline(semaphore);
    return new VSVulkanTimeline(device, semaphore, poolOwned);
}

/* Semaphore before device, like VSPlaneData destroys its buffer before releasing the device:
   the reference taken at construction is what guarantees there is still a device to destroy
   the semaphore through, however long after the core the last plane let go. The registration
   goes first, closing the kept export handle, so a semaphore created later with the same handle
   value is never taken for this one. */
VSVulkanTimeline::~VSVulkanTimeline() {
    dev->removeExportableTimeline(sem);
    dev->vk.vkDestroySemaphore(dev->device(), sem, nullptr);
    dev->release();
}
