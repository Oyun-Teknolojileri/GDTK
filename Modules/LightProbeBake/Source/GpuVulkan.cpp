/*
 * Copyright (c) 2019-2026 OtSoftware
 * This code is licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
 * For more information, including options for a more permissive commercial license,
 * please visit [otsoftware.tr] or contact us at [info@otsoftare.tr].
 */

/**
 * @file GpuVulkan.cpp
 *
 * Vulkan compute device of the GPU tracer, and the choice of the GPU it runs on. OpenGL takes
 * whatever GPU the driver hands out, which on a desktop is the one drawing the screen, so a bake
 * stalls the desktop and the game for every dispatch. Vulkan lists every GPU, so this file picks
 * one that is free.
 *
 * The loader is opened at run time: a machine without Vulkan still starts, and the bake falls back
 * to OpenGL. The shaders are Shaders/GpuTrace.comp compiled to SPIR-V by the build.
 */

#include "GpuTraceDevice.h"

#ifdef TK_GPUBAKE_VULKAN

  #define VK_NO_PROTOTYPES
  #include <SDL.h>
  #include <vulkan/vulkan.h>

  #ifdef _WIN32
    #ifndef WIN32_LEAN_AND_MEAN
      #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
      #define NOMINMAX
    #endif
    #include <dxgi.h>
    #include <pdh.h>
    #include <windows.h>
  #endif

  #include <algorithm>
  #include <array>
  #include <cctype>
  #include <chrono>
  #include <cstdio>
  #include <cstring>
  #include <thread>

  #include <DebugNew.h>

namespace ToolKit
{
  namespace LightProbeBake
  {
    namespace
    {
      const uint32_t ValiditySpirv[] =
  #include "GpuTraceValidity.spv.inc"
          ;

      const uint32_t TraceSpirv[] =
  #include "GpuTraceTrace.spv.inc"
          ;

      const uint32_t ProbeSpirv[] =
  #include "GpuTraceProbe.spv.inc"
          ;

      // RAY_QUERY 1: the same kernels casting hardware rays.
      const uint32_t ValidityRqSpirv[] =
  #include "GpuTraceValidityRq.spv.inc"
          ;

      const uint32_t TraceRqSpirv[] =
  #include "GpuTraceTraceRq.spv.inc"
          ;

      const uint32_t ProbeRqSpirv[] =
  #include "GpuTraceProbeRq.spv.inc"
          ;

      /** Scene buffer slots, the shader's binding points; SceneParams is the uniform block. */
      enum VulkanBinding : uint32_t
      {
        VkNodeBinding     = 0,
        VkTriangleBinding = 1,
        VkNormalBinding   = 2,
        VkMaterialBinding = 3,
        VkLightBinding    = 4,
        VkSkyBinding      = 5,
        VkTexelBinding    = 6,
        VkAccumBinding    = 7,
        VkShBinding       = 8,
        VkStorageCount    = 9,
        VkParamsBinding   = 9,
        VkSceneBinding    = 10,
        VkSlotBinding     = 11,
        VkBindingCount    = 12
      };

      /** Values that change per dispatch, the shader's DispatchParams push constant block. */
      struct DispatchParams
      {
        uint32_t texelCount  = 0;
        uint32_t sampleBase  = 0;
        uint32_t sampleCount = 0;
      };

      /** The shader's std140 SceneParams block. */
      struct SceneParams
      {
        Vec4 skyRotation[3];
        Vec3 skyTop;
        float skyExponent;
        Vec3 skyMiddle;
        int bounces;
        Vec3 skyBottom;
        int skyMode;
        int hdriSize[2];
        uint32_t lightCount;
        uint32_t materialCount;
        uint32_t nodeCount;
        int validityRays;
        float backfaceThreshold;
        uint32_t coefficientCount;
      };

      static_assert(sizeof(SceneParams) == 128, "SceneParams must match the shader's std140 block.");

      /** Smallest store a buffer gets, so an empty scene array still binds. */
      constexpr VkDeviceSize MinBufferBytes      = 64;

      /** Host visible buffer every upload and readback passes through, in pieces of this size. */
      constexpr VkDeviceSize StagingBytes        = 32ull << 20;

      /** Longest wait for one submit. A hung GPU is reset by the OS well before this. */
      constexpr uint64_t FenceTimeoutNanoseconds = 30ull * 1000000000ull;

      /** How long the GPU load is sampled before the choice. */
      constexpr int LoadSampleMilliseconds       = 250;

      /** Loads are compared in steps of this many percent, so sampling noise does not decide. */
      constexpr double LoadStepPercent           = 10.0;

      constexpr double BytesPerGigabyte          = 1024.0 * 1024.0 * 1024.0;

      /** Device types in the order of their capability; a CPU device is never taken. */
      int CapabilityTier(VkPhysicalDeviceType type)
      {
        switch (type)
        {
          case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return 3;
          case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return 2;
          case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
          case VK_PHYSICAL_DEVICE_TYPE_OTHER:
            return 1;
          default:
            return 0;
        }
      }

      const char* TypeName(VkPhysicalDeviceType type)
      {
        switch (type)
        {
          case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return "discrete";
          case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
            return "integrated";
          case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
            return "virtual";
          case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return "cpu";
          default:
            return "other";
        }
      }

      String ResultText(VkResult result)
      {
        switch (result)
        {
          case VK_ERROR_OUT_OF_HOST_MEMORY:
            return "out of host memory";
          case VK_ERROR_OUT_OF_DEVICE_MEMORY:
            return "out of device memory";
          case VK_ERROR_DEVICE_LOST:
            return "device lost";
          case VK_ERROR_INITIALIZATION_FAILED:
            return "initialization failed";
          case VK_ERROR_INCOMPATIBLE_DRIVER:
            return "incompatible driver";
          case VK_TIMEOUT:
            return "timeout";
          default:
            return "VkResult " + std::to_string((int) result);
        }
      }

      String Lower(String text)
      {
        std::transform(text.begin(),
                       text.end(),
                       text.begin(),
                       [](char c) -> char { return (char) std::tolower((unsigned char) c); });
        return text;
      }

      /** What the choice knows about the GPUs, by the adapter LUID Windows and Vulkan share. */
      struct AdapterState
      {
        bool known         = false;
        bool drivesDisplay = false;
        double loadPercent = -1.0;
      };

  #ifdef _WIN32
      uint64_t LuidKey(uint32_t low, int32_t high) { return ((uint64_t) (uint32_t) high << 32) | (uint64_t) low; }

      /** LUIDs of the adapters with an output attached to the desktop. */
      std::vector<uint64_t> DisplayAdapters()
      {
        std::vector<uint64_t> luids;
        IDXGIFactory1* factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**) &factory)) || factory == nullptr)
        {
          return luids;
        }

        IDXGIAdapter1* adapter = nullptr;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
        {
          DXGI_ADAPTER_DESC1 desc {};
          adapter->GetDesc1(&desc);

          bool attached       = false;
          IDXGIOutput* output = nullptr;
          for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
          {
            DXGI_OUTPUT_DESC outputDesc {};
            if (SUCCEEDED(output->GetDesc(&outputDesc)) && outputDesc.AttachedToDesktop)
            {
              attached = true;
            }
            output->Release();
          }

          if (attached)
          {
            luids.push_back(LuidKey(desc.AdapterLuid.LowPart, desc.AdapterLuid.HighPart));
          }
          adapter->Release();
        }

        factory->Release();
        return luids;
      }

      /**
       * Load of every adapter in percent, from the "GPU Engine" counters Task Manager shows. An
       * instance is one engine of one process; the processes of an engine are summed and the
       * busiest engine is the adapter's load.
       */
      std::unordered_map<uint64_t, double> AdapterLoads()
      {
        std::unordered_map<uint64_t, double> loads;
        PDH_HQUERY query = nullptr;
        if (PdhOpenQueryA(nullptr, 0, &query) != ERROR_SUCCESS)
        {
          return loads;
        }

        PDH_HCOUNTER counter = nullptr;
        if (PdhAddEnglishCounterA(query, "\\GPU Engine(*)\\Utilization Percentage", 0, &counter) != ERROR_SUCCESS ||
            PdhCollectQueryData(query) != ERROR_SUCCESS)
        {
          PdhCloseQuery(query);
          return loads;
        }

        // A utilization is a rate, so it takes two samples some time apart.
        std::this_thread::sleep_for(std::chrono::milliseconds(LoadSampleMilliseconds));
        if (PdhCollectQueryData(query) != ERROR_SUCCESS)
        {
          PdhCloseQuery(query);
          return loads;
        }

        DWORD bytes = 0;
        DWORD count = 0;
        PdhGetFormattedCounterArrayA(counter, PDH_FMT_DOUBLE, &bytes, &count, nullptr);
        std::vector<char> buffer(bytes);
        if (bytes == 0 || PdhGetFormattedCounterArrayA(counter,
                                                       PDH_FMT_DOUBLE,
                                                       &bytes,
                                                       &count,
                                                       (PDH_FMT_COUNTERVALUE_ITEM_A*) buffer.data()) != ERROR_SUCCESS)
        {
          PdhCloseQuery(query);
          return loads;
        }

        // Instance names read pid_<pid>_luid_0x<high>_0x<low>_phys_<n>_eng_<n>_engtype_<type>.
        std::unordered_map<String, double> engines;
        const PDH_FMT_COUNTERVALUE_ITEM_A* items = (const PDH_FMT_COUNTERVALUE_ITEM_A*) buffer.data();
        for (DWORD i = 0; i < count; ++i)
        {
          const char* name = items[i].szName;
          const char* luid = name != nullptr ? std::strstr(name, "luid_") : nullptr;
          if (luid == nullptr || items[i].FmtValue.CStatus != ERROR_SUCCESS)
          {
            continue;
          }
          engines[String(luid)] += items[i].FmtValue.doubleValue;
        }

        for (const auto& engine : engines)
        {
          unsigned long high = 0;
          unsigned long low  = 0;
          if (std::sscanf(engine.first.c_str(), "luid_0x%lx_0x%lx", &high, &low) != 2)
          {
            continue;
          }
          double& load = loads[LuidKey((uint32_t) low, (int32_t) high)];
          load         = glm::max(load, glm::min(engine.second, 100.0));
        }

        PdhCloseQuery(query);
        return loads;
      }
  #endif

      /** Entry points the choice and the instance need. */
      struct InstanceApi
      {
        PFN_vkGetInstanceProcAddr getInstanceProcAddr                                       = nullptr;
        PFN_vkCreateInstance createInstance                                                 = nullptr;
        PFN_vkEnumerateInstanceVersion enumerateInstanceVersion                             = nullptr;
        PFN_vkDestroyInstance destroyInstance                                               = nullptr;
        PFN_vkEnumeratePhysicalDevices enumeratePhysicalDevices                             = nullptr;
        PFN_vkGetPhysicalDeviceProperties getPhysicalDeviceProperties                       = nullptr;
        PFN_vkGetPhysicalDeviceProperties2 getPhysicalDeviceProperties2                     = nullptr;
        PFN_vkGetPhysicalDeviceMemoryProperties getPhysicalDeviceMemoryProperties           = nullptr;
        PFN_vkGetPhysicalDeviceMemoryProperties2 getPhysicalDeviceMemoryProperties2         = nullptr;
        PFN_vkGetPhysicalDeviceQueueFamilyProperties getPhysicalDeviceQueueFamilyProperties = nullptr;
        PFN_vkEnumerateDeviceExtensionProperties enumerateDeviceExtensionProperties         = nullptr;
        PFN_vkCreateDevice createDevice                                                     = nullptr;
        PFN_vkGetDeviceProcAddr getDeviceProcAddr                                           = nullptr;
        PFN_vkGetPhysicalDeviceFeatures2 getPhysicalDeviceFeatures2                         = nullptr;
      };

      template <typename T>
      bool LoadInstanceFunction(const InstanceApi& api,
                                VkInstance instance,
                                T& function,
                                const char* name,
                                String& error)
      {
        function = (T) api.getInstanceProcAddr(instance, name);
        if (function == nullptr)
        {
          error = String("the Vulkan loader has no ") + name;
          return false;
        }
        return true;
      }
    } // namespace

    /** The loaded Vulkan library, its instance and the GPU the choice took. */
    struct VulkanRuntime
    {
      void* library                = nullptr;
      VkInstance instance          = VK_NULL_HANDLE;
      VkPhysicalDevice physical    = VK_NULL_HANDLE;
      uint32_t queueFamily         = 0;
      uint32_t timestampBits       = 0;
      float timestampPeriod        = 0.0f;
      VkDeviceSize maxStorageRange = 0;
      bool drivesDisplay           = false;

      /** The GPU casts hardware rays (VK_KHR_ray_query); the kernels then skip the BVH walk. */
      bool rayQuery                 = false;

      /** VkPhysicalDeviceAccelerationStructurePropertiesKHR::minAccelerationStructureScratchOffsetAlignment. */
      VkDeviceSize scratchAlignment = 0;
      String name;
      InstanceApi api;

      ~VulkanRuntime()
      {
        if (instance != VK_NULL_HANDLE && api.destroyInstance != nullptr)
        {
          api.destroyInstance(instance, nullptr);
        }
        if (library != nullptr)
        {
          SDL_UnloadObject(library);
        }
      }
    };

    namespace
    {
      /** One GPU the choice may take. */
      struct Candidate
      {
        VkPhysicalDevice device = VK_NULL_HANDLE;
        VkPhysicalDeviceProperties properties {};
        uint32_t queueFamily   = 0;
        uint32_t timestampBits = 0;
        int tier               = 0;
        bool drivesDisplay     = false;
        double loadPercent     = -1.0;
        double totalGigabytes  = 0.0;
        double freeGigabytes   = -1.0;
        uint64_t luid          = 0;
        bool luidValid         = false;
        bool rayQuery          = false;
        int index              = 0;
      };

      /**
       * True when `a` is the better pick. Capability first: a discrete GPU over an integrated one.
       * Among those, the least busy: a GPU with no display, because every dispatch on a display GPU
       * holds the screen; then one with ray tracing hardware; then the lower load; then the larger,
       * and last the emptier, memory.
       */
      bool Better(const Candidate& a, const Candidate& b)
      {
        if (a.tier != b.tier)
        {
          return a.tier > b.tier;
        }
        if (a.drivesDisplay != b.drivesDisplay)
        {
          return !a.drivesDisplay;
        }
        if (a.rayQuery != b.rayQuery)
        {
          return a.rayQuery;
        }

        const int loadA = (int) (glm::max(a.loadPercent, 0.0) / LoadStepPercent);
        const int loadB = (int) (glm::max(b.loadPercent, 0.0) / LoadStepPercent);
        if (loadA != loadB)
        {
          return loadA < loadB;
        }

        const int memoryA = (int) a.totalGigabytes;
        const int memoryB = (int) b.totalGigabytes;
        if (memoryA != memoryB)
        {
          return memoryA > memoryB;
        }
        return a.freeGigabytes > b.freeGigabytes;
      }

      String Describe(const Candidate& candidate)
      {
        String text  = Format("[%d] %s, %s",
                              candidate.index,
                              candidate.properties.deviceName,
                              TypeName(candidate.properties.deviceType));
        text        += candidate.drivesDisplay ? ", drives a display" : ", no display";
        text         += candidate.rayQuery ? ", ray tracing" : "";
        if (candidate.loadPercent >= 0.0)
        {
          text += Format(", %.0f%% busy", candidate.loadPercent);
        }
        if (candidate.freeGigabytes >= 0.0)
        {
          text += Format(", %.1f of %.1f GB free", candidate.freeGigabytes, candidate.totalGigabytes);
        }
        else
        {
          text += Format(", %.1f GB", candidate.totalGigabytes);
        }
        return text;
      }

      bool HasExtension(const std::vector<VkExtensionProperties>& extensions, const char* name)
      {
        for (const VkExtensionProperties& extension : extensions)
        {
          if (std::strcmp(extension.extensionName, name) == 0)
          {
            return true;
          }
        }
        return false;
      }

      /** Device extensions the ray query variant enables. */
      const char* const RayQueryExtensions[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                                                VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                                VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};

      /**
       * True when the GPU can cast hardware rays from a compute shader: Vulkan 1.2 on both ends, the
       * ray query and acceleration structure extensions and their features, and buffer addresses.
       * TK_GPUBAKE_RT=0 turns it off, which traces with the BVH walk for a comparison.
       */
      bool SupportsRayQuery(const VulkanRuntime& runtime, uint32_t instanceVersion, const Candidate& candidate)
      {
        const char* disabled = SDL_getenv("TK_GPUBAKE_RT");
        if (disabled != nullptr && std::strcmp(disabled, "0") == 0)
        {
          return false;
        }

        if (instanceVersion < VK_API_VERSION_1_2 || candidate.properties.apiVersion < VK_API_VERSION_1_2)
        {
          return false;
        }

        uint32_t extensionCount = 0;
        runtime.api.enumerateDeviceExtensionProperties(candidate.device, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> extensions(extensionCount);
        runtime.api.enumerateDeviceExtensionProperties(candidate.device, nullptr, &extensionCount, extensions.data());
        for (const char* name : RayQueryExtensions)
        {
          if (!HasExtension(extensions, name))
          {
            return false;
          }
        }

        VkPhysicalDeviceRayQueryFeaturesKHR rayQuery {};
        rayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        VkPhysicalDeviceAccelerationStructureFeaturesKHR structures {};
        structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        structures.pNext = &rayQuery;
        VkPhysicalDeviceVulkan12Features vulkan12 {};
        vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        vulkan12.pNext = &structures;
        VkPhysicalDeviceFeatures2 features {};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &vulkan12;
        runtime.api.getPhysicalDeviceFeatures2(candidate.device, &features);

        return rayQuery.rayQuery && structures.accelerationStructure && vulkan12.bufferDeviceAddress;
      }

      /** Fills the memory sizes; the free size needs VK_EXT_memory_budget. */
      void ReadMemory(const VulkanRuntime& runtime, Candidate& candidate)
      {
        uint32_t extensionCount = 0;
        runtime.api.enumerateDeviceExtensionProperties(candidate.device, nullptr, &extensionCount, nullptr);
        std::vector<VkExtensionProperties> extensions(extensionCount);
        runtime.api.enumerateDeviceExtensionProperties(candidate.device, nullptr, &extensionCount, extensions.data());
        bool budget = false;
        for (const VkExtensionProperties& extension : extensions)
        {
          if (std::strcmp(extension.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0)
          {
            budget = true;
          }
        }

        VkPhysicalDeviceMemoryBudgetPropertiesEXT budgets {};
        budgets.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
        VkPhysicalDeviceMemoryProperties2 memory {};
        memory.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
        memory.pNext = budget ? &budgets : nullptr;
        runtime.api.getPhysicalDeviceMemoryProperties2(candidate.device, &memory);

        VkDeviceSize total = 0;
        VkDeviceSize free  = 0;
        for (uint32_t heap = 0; heap < memory.memoryProperties.memoryHeapCount; ++heap)
        {
          if ((memory.memoryProperties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0)
          {
            continue;
          }
          total += memory.memoryProperties.memoryHeaps[heap].size;
          if (budget && budgets.heapBudget[heap] > budgets.heapUsage[heap])
          {
            free += budgets.heapBudget[heap] - budgets.heapUsage[heap];
          }
        }

        candidate.totalGigabytes = (double) total / BytesPerGigabyte;
        candidate.freeGigabytes  = budget ? (double) free / BytesPerGigabyte : -1.0;
      }

      /**
       * The queue family to trace on. A compute only family is taken over the graphics one when the
       * GPU has it: on a GPU that also draws, its work interleaves with the frames instead of
       * queueing behind them.
       */
      bool PickQueueFamily(const VulkanRuntime& runtime, Candidate& candidate)
      {
        uint32_t familyCount = 0;
        runtime.api.getPhysicalDeviceQueueFamilyProperties(candidate.device, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        runtime.api.getPhysicalDeviceQueueFamilyProperties(candidate.device, &familyCount, families.data());

        int best = -1;
        for (uint32_t family = 0; family < familyCount; ++family)
        {
          const VkQueueFlags flags = families[family].queueFlags;
          if ((flags & VK_QUEUE_COMPUTE_BIT) == 0 || families[family].queueCount == 0)
          {
            continue;
          }

          const bool computeOnly = (flags & VK_QUEUE_GRAPHICS_BIT) == 0;
          if (best < 0 || (computeOnly && (families[best].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0))
          {
            best = (int) family;
          }
        }

        if (best < 0)
        {
          return false;
        }
        candidate.queueFamily   = (uint32_t) best;
        candidate.timestampBits = families[best].timestampValidBits;
        return true;
      }
    } // namespace

    std::shared_ptr<VulkanRuntime> CreateVulkanRuntime(String& description, String& error)
    {
      std::shared_ptr<VulkanRuntime> runtime = std::make_shared<VulkanRuntime>();
      InstanceApi& api                       = runtime->api;

  #if defined(_WIN32)
      const char* libraryName = "vulkan-1.dll";
  #elif defined(__APPLE__)
      const char* libraryName = "libvulkan.1.dylib";
  #else
      const char* libraryName = "libvulkan.so.1";
  #endif

      runtime->library = SDL_LoadObject(libraryName);
      if (runtime->library == nullptr)
      {
        error = String("no Vulkan loader (") + libraryName + ")";
        return nullptr;
      }

      api.getInstanceProcAddr = (PFN_vkGetInstanceProcAddr) SDL_LoadFunction(runtime->library, "vkGetInstanceProcAddr");
      if (api.getInstanceProcAddr == nullptr)
      {
        error = "the Vulkan loader has no vkGetInstanceProcAddr";
        return nullptr;
      }

      if (!LoadInstanceFunction(api, VK_NULL_HANDLE, api.createInstance, "vkCreateInstance", error))
      {
        return nullptr;
      }

      // Version 1.0 loaders lack vkEnumerateInstanceVersion; the tracer needs 1.1.
      api.enumerateInstanceVersion =
          (PFN_vkEnumerateInstanceVersion) api.getInstanceProcAddr(VK_NULL_HANDLE, "vkEnumerateInstanceVersion");
      uint32_t loaderVersion = VK_API_VERSION_1_0;
      if (api.enumerateInstanceVersion != nullptr)
      {
        api.enumerateInstanceVersion(&loaderVersion);
      }
      if (loaderVersion < VK_API_VERSION_1_1)
      {
        error = "the Vulkan loader is older than 1.1";
        return nullptr;
      }

      VkApplicationInfo application {};
      application.sType            = VK_STRUCTURE_TYPE_APPLICATION_INFO;
      application.pApplicationName = "ToolKit GPU bake";
      application.pEngineName      = "ToolKit";
      const uint32_t instanceVersion = loaderVersion >= VK_API_VERSION_1_2 ? VK_API_VERSION_1_2 : VK_API_VERSION_1_1;
      application.apiVersion         = instanceVersion;

      VkInstanceCreateInfo instanceInfo {};
      instanceInfo.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
      instanceInfo.pApplicationInfo = &application;

      VkResult result               = api.createInstance(&instanceInfo, nullptr, &runtime->instance);
      if (result != VK_SUCCESS)
      {
        runtime->instance = VK_NULL_HANDLE;
        error             = "vkCreateInstance failed: " + ResultText(result);
        return nullptr;
      }

      const VkInstance instance = runtime->instance;
      if (!LoadInstanceFunction(api, instance, api.destroyInstance, "vkDestroyInstance", error) ||
          !LoadInstanceFunction(api, instance, api.enumeratePhysicalDevices, "vkEnumeratePhysicalDevices", error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.getPhysicalDeviceProperties,
                                "vkGetPhysicalDeviceProperties",
                                error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.getPhysicalDeviceProperties2,
                                "vkGetPhysicalDeviceProperties2",
                                error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.getPhysicalDeviceMemoryProperties,
                                "vkGetPhysicalDeviceMemoryProperties",
                                error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.getPhysicalDeviceMemoryProperties2,
                                "vkGetPhysicalDeviceMemoryProperties2",
                                error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.getPhysicalDeviceQueueFamilyProperties,
                                "vkGetPhysicalDeviceQueueFamilyProperties",
                                error) ||
          !LoadInstanceFunction(api,
                                instance,
                                api.enumerateDeviceExtensionProperties,
                                "vkEnumerateDeviceExtensionProperties",
                                error) ||
          !LoadInstanceFunction(api, instance, api.createDevice, "vkCreateDevice", error) ||
          !LoadInstanceFunction(api, instance, api.getDeviceProcAddr, "vkGetDeviceProcAddr", error) ||
          !LoadInstanceFunction(api, instance, api.getPhysicalDeviceFeatures2, "vkGetPhysicalDeviceFeatures2", error))
      {
        return nullptr;
      }

      uint32_t deviceCount = 0;
      api.enumeratePhysicalDevices(instance, &deviceCount, nullptr);
      std::vector<VkPhysicalDevice> devices(deviceCount);
      api.enumeratePhysicalDevices(instance, &deviceCount, devices.data());

      std::vector<Candidate> candidates;

      // One entry per physical GPU. Layers and capture tools (OBS among them) can enumerate the same
      // card more than once, each copy under an adapter LUID of its own, and a copy that reports no
      // display wins the choice below although it is not a device the driver serves for real: the
      // bake traced there while the editor's OpenGL context went missing. The first entry of a
      // device UUID is the one the loader lists for the driver itself, so the later ones are dropped.
      std::vector<std::array<uint8_t, VK_UUID_SIZE>> seenDevices;
      for (uint32_t i = 0; i < deviceCount; ++i)
      {
        Candidate candidate;
        candidate.device = devices[i];
        candidate.index  = (int) i;

        VkPhysicalDeviceIDProperties ids {};
        ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
        VkPhysicalDeviceProperties2 properties {};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &ids;
        api.getPhysicalDeviceProperties2(devices[i], &properties);
        candidate.properties = properties.properties;
        candidate.tier       = CapabilityTier(candidate.properties.deviceType);

        std::array<uint8_t, VK_UUID_SIZE> uuid {};
        std::memcpy(uuid.data(), ids.deviceUUID, VK_UUID_SIZE);
        auto seen = std::find(seenDevices.begin(), seenDevices.end(), uuid);
        if (seen != seenDevices.end())
        {
          TK_LOG("GPU bake: [%d] %s skipped (the same GPU as an earlier entry, listed again by a layer).",
                 candidate.index,
                 candidate.properties.deviceName);
          continue;
        }
        seenDevices.push_back(uuid);

        if (candidate.properties.apiVersion < VK_API_VERSION_1_1 || candidate.tier == 0)
        {
          TK_LOG("GPU bake: [%d] %s skipped (%s).",
                 candidate.index,
                 candidate.properties.deviceName,
                 candidate.tier == 0 ? "a CPU device" : "Vulkan 1.1 is required");
          continue;
        }

        if (!PickQueueFamily(*runtime, candidate))
        {
          TK_LOG("GPU bake: [%d] %s skipped (no compute queue).", candidate.index, candidate.properties.deviceName);
          continue;
        }

  #ifdef _WIN32
        if (ids.deviceLUIDValid)
        {
          LUID luid {};
          std::memcpy(&luid, ids.deviceLUID, sizeof(luid));
          candidate.luid      = LuidKey(luid.LowPart, luid.HighPart);
          candidate.luidValid = true;
        }
  #endif

        ReadMemory(*runtime, candidate);
        candidate.rayQuery = SupportsRayQuery(*runtime, instanceVersion, candidate);
        candidates.push_back(candidate);
      }

      if (candidates.empty())
      {
        error = deviceCount == 0 ? "no Vulkan device" : "no Vulkan device can trace";
        return nullptr;
      }

  #ifdef _WIN32
      // Displays and loads only matter when there is a choice to make.
      if (candidates.size() > 1)
      {
        const std::vector<uint64_t> displays             = DisplayAdapters();
        const std::unordered_map<uint64_t, double> loads = AdapterLoads();
        for (Candidate& candidate : candidates)
        {
          if (!candidate.luidValid)
          {
            continue;
          }
          candidate.drivesDisplay = std::find(displays.begin(), displays.end(), candidate.luid) != displays.end();
          auto load               = loads.find(candidate.luid);
          if (load != loads.end())
          {
            candidate.loadPercent = load->second;
          }
        }
      }
      else
      {
        // A lone GPU is the display's, unless there is no display at all.
        candidates[0].drivesDisplay = true;
      }
  #else
      // No way to tell here; assume the worst for the dispatch length.
      for (Candidate& candidate : candidates)
      {
        candidate.drivesDisplay = true;
      }
  #endif

      for (const Candidate& candidate : candidates)
      {
        TK_LOG("GPU bake: %s.", Describe(candidate).c_str());
      }

      const Candidate* chosen = &candidates[0];
      for (const Candidate& candidate : candidates)
      {
        if (Better(candidate, *chosen))
        {
          chosen = &candidate;
        }
      }

      String reason = "the most capable and least busy";
      if (const char* wanted = SDL_getenv("TK_GPUBAKE_DEVICE"))
      {
        const String needle = Lower(wanted);
        bool found          = false;
        for (const Candidate& candidate : candidates)
        {
          if (Lower(candidate.properties.deviceName).find(needle) != String::npos ||
              std::to_string(candidate.index) == needle)
          {
            chosen = &candidate;
            found  = true;
            reason = "TK_GPUBAKE_DEVICE";
            break;
          }
        }
        if (!found)
        {
          TK_WRN("GPU bake: TK_GPUBAKE_DEVICE=%s matches no device, choosing on my own.", wanted);
        }
      }

      VkPhysicalDeviceProperties properties {};
      api.getPhysicalDeviceProperties(chosen->device, &properties);

      runtime->physical        = chosen->device;
      runtime->queueFamily     = chosen->queueFamily;
      runtime->timestampBits   = chosen->timestampBits;
      runtime->timestampPeriod = properties.limits.timestampPeriod;
      runtime->maxStorageRange = properties.limits.maxStorageBufferRange;
      runtime->drivesDisplay   = chosen->drivesDisplay;
      runtime->rayQuery        = chosen->rayQuery;
      if (runtime->rayQuery)
      {
        VkPhysicalDeviceAccelerationStructurePropertiesKHR structures {};
        structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 properties2 {};
        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties2.pNext = &structures;
        api.getPhysicalDeviceProperties2(chosen->device, &properties2);
        runtime->scratchAlignment =
            glm::max<VkDeviceSize>(structures.minAccelerationStructureScratchOffsetAlignment, 1);
      }
      runtime->name            = chosen->properties.deviceName;

      description              = Format("%s (Vulkan%s, %s, %s)",
                                        chosen->properties.deviceName,
                                        chosen->rayQuery ? ", ray tracing" : "",
                                        chosen->drivesDisplay ? "drives a display" : "no display",
                                        reason.c_str());
      TK_LOG("GPU bake: tracing on [%d] %s.", chosen->index, description.c_str());
      return runtime;
    }

    namespace
    {
      /** Entry points of the logical device. */
      struct DeviceApi
      {
        PFN_vkDestroyDevice destroyDevice                             = nullptr;
        PFN_vkGetDeviceQueue getDeviceQueue                           = nullptr;
        PFN_vkCreateBuffer createBuffer                               = nullptr;
        PFN_vkDestroyBuffer destroyBuffer                             = nullptr;
        PFN_vkGetBufferMemoryRequirements getBufferMemoryRequirements = nullptr;
        PFN_vkAllocateMemory allocateMemory                           = nullptr;
        PFN_vkFreeMemory freeMemory                                   = nullptr;
        PFN_vkBindBufferMemory bindBufferMemory                       = nullptr;
        PFN_vkMapMemory mapMemory                                     = nullptr;
        PFN_vkUnmapMemory unmapMemory                                 = nullptr;
        PFN_vkCreateShaderModule createShaderModule                   = nullptr;
        PFN_vkDestroyShaderModule destroyShaderModule                 = nullptr;
        PFN_vkCreateDescriptorSetLayout createDescriptorSetLayout     = nullptr;
        PFN_vkDestroyDescriptorSetLayout destroyDescriptorSetLayout   = nullptr;
        PFN_vkCreatePipelineLayout createPipelineLayout               = nullptr;
        PFN_vkDestroyPipelineLayout destroyPipelineLayout             = nullptr;
        PFN_vkCreateComputePipelines createComputePipelines           = nullptr;
        PFN_vkDestroyPipeline destroyPipeline                         = nullptr;
        PFN_vkCreateDescriptorPool createDescriptorPool               = nullptr;
        PFN_vkDestroyDescriptorPool destroyDescriptorPool             = nullptr;
        PFN_vkAllocateDescriptorSets allocateDescriptorSets           = nullptr;
        PFN_vkUpdateDescriptorSets updateDescriptorSets               = nullptr;
        PFN_vkCreateCommandPool createCommandPool                     = nullptr;
        PFN_vkDestroyCommandPool destroyCommandPool                   = nullptr;
        PFN_vkAllocateCommandBuffers allocateCommandBuffers           = nullptr;
        PFN_vkBeginCommandBuffer beginCommandBuffer                   = nullptr;
        PFN_vkEndCommandBuffer endCommandBuffer                       = nullptr;
        PFN_vkResetCommandBuffer resetCommandBuffer                   = nullptr;
        PFN_vkCmdBindPipeline cmdBindPipeline                         = nullptr;
        PFN_vkCmdBindDescriptorSets cmdBindDescriptorSets             = nullptr;
        PFN_vkCmdPushConstants cmdPushConstants                       = nullptr;
        PFN_vkCmdDispatch cmdDispatch                                 = nullptr;
        PFN_vkCmdPipelineBarrier cmdPipelineBarrier                   = nullptr;
        PFN_vkCmdCopyBuffer cmdCopyBuffer                             = nullptr;
        PFN_vkCmdResetQueryPool cmdResetQueryPool                     = nullptr;
        PFN_vkCmdWriteTimestamp cmdWriteTimestamp                     = nullptr;
        PFN_vkCreateQueryPool createQueryPool                         = nullptr;
        PFN_vkDestroyQueryPool destroyQueryPool                       = nullptr;
        PFN_vkGetQueryPoolResults getQueryPoolResults                 = nullptr;
        PFN_vkCreateFence createFence                                 = nullptr;
        PFN_vkDestroyFence destroyFence                               = nullptr;
        PFN_vkResetFences resetFences                                 = nullptr;
        PFN_vkWaitForFences waitForFences                             = nullptr;
        PFN_vkQueueSubmit queueSubmit                                 = nullptr;
        PFN_vkDeviceWaitIdle deviceWaitIdle                           = nullptr;

        // Ray query path only.
        PFN_vkGetBufferDeviceAddress getBufferDeviceAddress                                  = nullptr;
        PFN_vkCreateAccelerationStructureKHR createAccelerationStructure                     = nullptr;
        PFN_vkDestroyAccelerationStructureKHR destroyAccelerationStructure                   = nullptr;
        PFN_vkGetAccelerationStructureBuildSizesKHR getAccelerationStructureBuildSizes       = nullptr;
        PFN_vkCmdBuildAccelerationStructuresKHR cmdBuildAccelerationStructures               = nullptr;
        PFN_vkGetAccelerationStructureDeviceAddressKHR getAccelerationStructureDeviceAddress = nullptr;
      };

      struct VulkanBuffer
      {
        VkBuffer buffer       = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkDeviceSize size     = 0;
        void* mapped          = nullptr;
      };

      class VulkanTraceDevice : public GpuTraceDevice
      {
       public:
        explicit VulkanTraceDevice(const std::shared_ptr<VulkanRuntime>& runtime) : m_runtime(runtime) {}

        ~VulkanTraceDevice() override { Destroy(); }

        bool Init(String& error)
        {
          const VulkanRuntime& runtime = *m_runtime;

          const float priority         = 1.0f;
          VkDeviceQueueCreateInfo queueInfo {};
          queueInfo.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
          queueInfo.queueFamilyIndex = runtime.queueFamily;
          queueInfo.queueCount       = 1;
          queueInfo.pQueuePriorities = &priority;

          VkDeviceCreateInfo deviceInfo {};
          deviceInfo.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
          deviceInfo.queueCreateInfoCount = 1;
          deviceInfo.pQueueCreateInfos    = &queueInfo;

          VkPhysicalDeviceRayQueryFeaturesKHR rayQuery {};
          rayQuery.sType    = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
          rayQuery.rayQuery = VK_TRUE;
          VkPhysicalDeviceAccelerationStructureFeaturesKHR structures {};
          structures.sType                 = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
          structures.pNext                 = &rayQuery;
          structures.accelerationStructure = VK_TRUE;
          VkPhysicalDeviceVulkan12Features vulkan12 {};
          vulkan12.sType               = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
          vulkan12.pNext               = &structures;
          vulkan12.bufferDeviceAddress = VK_TRUE;
          VkPhysicalDeviceFeatures2 features {};
          features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
          features.pNext = &vulkan12;
          if (runtime.rayQuery)
          {
            deviceInfo.pNext                 = &features;
            deviceInfo.enabledExtensionCount = (uint32_t) (sizeof(RayQueryExtensions) / sizeof(RayQueryExtensions[0]));
            deviceInfo.ppEnabledExtensionNames = RayQueryExtensions;
          }

          VkResult result                 = runtime.api.createDevice(runtime.physical, &deviceInfo, nullptr, &m_device);
          if (result != VK_SUCCESS)
          {
            m_device = VK_NULL_HANDLE;
            error    = "vkCreateDevice failed: " + ResultText(result);
            return false;
          }

          if (!LoadDeviceApi(error))
          {
            return false;
          }

          m_api.getDeviceQueue(m_device, runtime.queueFamily, 0, &m_queue);
          runtime.api.getPhysicalDeviceMemoryProperties(runtime.physical, &m_memory);
          m_name = runtime.name + (runtime.rayQuery ? " (Vulkan, ray tracing)" : " (Vulkan)");

          VkCommandPoolCreateInfo poolInfo {};
          poolInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
          poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
          poolInfo.queueFamilyIndex = runtime.queueFamily;
          if (!Check(m_api.createCommandPool(m_device, &poolInfo, nullptr, &m_commandPool), "a command pool", error))
          {
            return false;
          }

          VkCommandBufferAllocateInfo commandInfo {};
          commandInfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
          commandInfo.commandPool        = m_commandPool;
          commandInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
          commandInfo.commandBufferCount = 1;
          if (!Check(m_api.allocateCommandBuffers(m_device, &commandInfo, &m_commands), "a command buffer", error))
          {
            return false;
          }

          VkFenceCreateInfo fenceInfo {};
          fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
          if (!Check(m_api.createFence(m_device, &fenceInfo, nullptr, &m_fence), "a fence", error))
          {
            return false;
          }

          if (runtime.timestampBits > 0 && runtime.timestampPeriod > 0.0f)
          {
            VkQueryPoolCreateInfo queryInfo {};
            queryInfo.sType      = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            queryInfo.queryType  = VK_QUERY_TYPE_TIMESTAMP;
            queryInfo.queryCount = 2;
            if (m_api.createQueryPool(m_device, &queryInfo, nullptr, &m_queryPool) != VK_SUCCESS)
            {
              m_queryPool = VK_NULL_HANDLE;
            }
          }

          if (!CreateLayout(error) || !CreatePipelines(error))
          {
            return false;
          }

          // Every binding starts with a small store, so the descriptor set is complete from the start.
          for (uint32_t binding = 0; binding < VkStorageCount; ++binding)
          {
            if (!CreateStorage(m_buffers[binding], MinBufferBytes, error))
            {
              return false;
            }
          }

          if (!CreateBuffer(m_params,
                            sizeof(SceneParams),
                            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            error) ||
              !CreateBuffer(m_staging,
                            StagingBytes,
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            error))
          {
            return false;
          }

          if (runtime.rayQuery && !CreateStorage(m_slots, MinBufferBytes, error))
          {
            return false;
          }

          WriteDescriptors();
          return true;
        }

        bool Upload(const GpuSceneData& scene, String& error) override
        {
          const struct
          {
            uint32_t binding;
            const void* data;
            size_t bytes;
          } arrays[] = {
              {VkNodeBinding,     scene.nodes.data(),                scene.nodes.size() * sizeof(Vec4)    },
              {VkTriangleBinding, scene.triangles.data(),            scene.triangles.size() * sizeof(Vec4)},
              {VkNormalBinding,   scene.normals.data(),              scene.normals.size() * sizeof(Vec4)  },
              {VkMaterialBinding, scene.materials.data(),            scene.materials.size() * sizeof(Vec4)},
              {VkLightBinding,    scene.lights.data(),               scene.lights.size() * sizeof(Vec4)   },
              {VkSkyBinding,
               scene.hdri != nullptr ? scene.hdri->data() : nullptr,
               scene.hdri != nullptr ? scene.hdri->size() * sizeof(float) : 0                             },
          };

          for (const auto& array : arrays)
          {
            if (m_runtime->maxStorageRange > 0 && array.bytes > m_runtime->maxStorageRange)
            {
              error = "Scene buffer of " + std::to_string(array.bytes >> 20) + " MB exceeds the device's " +
                      std::to_string(m_runtime->maxStorageRange >> 20) + " MB storage buffer limit.";
              return false;
            }

            VulkanBuffer& buffer = m_buffers[array.binding];
            DestroyBuffer(buffer);
            if (!CreateStorage(buffer, glm::max((VkDeviceSize) array.bytes, MinBufferBytes), error))
            {
              return false;
            }
            if (array.bytes > 0 && !Write(buffer, array.data, array.bytes, error))
            {
              return false;
            }
          }

          m_scene               = GpuSceneData();
          m_scene.nodeCount     = scene.nodeCount;
          m_scene.materialCount = scene.materialCount;
          m_scene.lightCount    = scene.lightCount;
          m_scene.skyMode       = scene.skyMode;
          m_scene.skyTop        = scene.skyTop;
          m_scene.skyMiddle     = scene.skyMiddle;
          m_scene.skyBottom     = scene.skyBottom;
          m_scene.skyExponent   = scene.skyExponent;
          m_scene.hdriSize      = scene.hdriSize;
          m_scene.skyRotation   = scene.skyRotation;

          if (m_runtime->rayQuery && !BuildScene(scene, error))
          {
            return false;
          }

          WriteDescriptors();
          return true;
        }

        bool Reserve(size_t items, bool probes, String& error) override
        {
          const struct
          {
            uint32_t binding;
            VkDeviceSize bytes;
          } needs[] = {
              {VkTexelBinding, (VkDeviceSize) (items * sizeof(GpuTexel))                             },
              {VkAccumBinding, (VkDeviceSize) (items * sizeof(Vec4))                                 },
              {VkShBinding,    probes ? (VkDeviceSize) (items * GpuProbeShFloats * sizeof(float)) : 0},
          };

          bool changed = false;
          for (const auto& need : needs)
          {
            VulkanBuffer& buffer = m_buffers[need.binding];
            if (need.bytes <= buffer.size)
            {
              continue;
            }
            DestroyBuffer(buffer);
            if (!CreateStorage(buffer, need.bytes, error))
            {
              return false;
            }
            changed = true;
          }

          if (changed)
          {
            WriteDescriptors();
          }
          return true;
        }

        bool Begin(const GpuTraceSettings& settings, String& error) override
        {
          SceneParams params {};
          for (int column = 0; column < 3; ++column)
          {
            params.skyRotation[column] = Vec4(m_scene.skyRotation[column], 0.0f);
          }
          params.skyTop            = m_scene.skyTop;
          params.skyExponent       = m_scene.skyExponent;
          params.skyMiddle         = m_scene.skyMiddle;
          params.bounces           = glm::max(settings.bounces, 0);
          params.skyBottom         = m_scene.skyBottom;
          params.skyMode           = m_scene.skyMode;
          params.hdriSize[0]       = m_scene.hdriSize.x;
          params.hdriSize[1]       = m_scene.hdriSize.y;
          params.lightCount        = m_scene.lightCount;
          params.materialCount     = m_scene.materialCount;
          params.nodeCount         = m_scene.nodeCount;
          params.validityRays      = glm::max(settings.validityRays, 0);
          params.backfaceThreshold = settings.backfaceThreshold;
          params.coefficientCount  = settings.coefficientCount;

          // Nothing is in flight between calls, so the mapped block can be written directly.
          std::memcpy(m_params.mapped, &params, sizeof(params));
          return true;
        }

        bool WriteItems(const GpuTexel* items, size_t count, String& error) override
        {
          return Write(m_buffers[VkTexelBinding], items, count * sizeof(GpuTexel), error);
        }

        bool Dispatch(GpuKernel kernel, uint count, uint sampleBase, uint sampleCount, double& seconds, String& error)
            override
        {
          seconds = 0.0;
          DispatchParams push;
          push.texelCount           = count;
          push.sampleBase           = sampleBase;
          push.sampleCount          = sampleCount;

          const VkPipeline pipeline = m_pipelines[(int) kernel];
          const uint32_t groups     = (count + GpuGroupSize - 1) / GpuGroupSize;

          const auto start          = std::chrono::steady_clock::now();
          const bool ok             = Submit(
              [&](VkCommandBuffer commands) -> void
              {
                if (m_queryPool != VK_NULL_HANDLE)
                {
                  m_api.cmdResetQueryPool(commands, m_queryPool, 0, 2);
                  m_api.cmdWriteTimestamp(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_queryPool, 0);
                }
                m_api.cmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
                m_api.cmdBindDescriptorSets(commands,
                                            VK_PIPELINE_BIND_POINT_COMPUTE,
                                            m_pipelineLayout,
                                            0,
                                            1,
                                            &m_descriptorSet,
                                            0,
                                            nullptr);
                m_api.cmdPushConstants(commands, m_pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
                m_api.cmdDispatch(commands, groups, 1, 1);
                if (m_queryPool != VK_NULL_HANDLE)
                {
                  m_api.cmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_queryPool, 1);
                }
              },
              error);
          if (!ok)
          {
            return false;
          }

          uint64_t stamps[2] = {};
          if (m_queryPool != VK_NULL_HANDLE &&
              m_api.getQueryPoolResults(m_device,
                                        m_queryPool,
                                        0,
                                        2,
                                        sizeof(stamps),
                                        stamps,
                                        sizeof(uint64_t),
                                        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS)
          {
            const uint32_t bits  = m_runtime->timestampBits;
            const uint64_t mask  = bits >= 64 ? ~0ull : ((1ull << bits) - 1ull);
            const uint64_t ticks = ((stamps[1] & mask) - (stamps[0] & mask)) & mask;
            seconds              = (double) ticks * (double) m_runtime->timestampPeriod * 1.0e-9;
          }
          else
          {
            // The GPU is this process's alone for the length of the wait, so wall time is close.
            seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
          }
          return true;
        }

        bool ReadAccum(Vec4* out, size_t count, String& error) override
        {
          return Read(m_buffers[VkAccumBinding], out, count * sizeof(Vec4), error);
        }

        bool ReadSh(float* out, size_t count, String& error) override
        {
          return Read(m_buffers[VkShBinding], out, count * GpuProbeShFloats * sizeof(float), error);
        }

        double TargetDispatchSeconds() const override
        {
          return m_runtime->drivesDisplay ? GpuDisplayDispatchSeconds : GpuHeadlessDispatchSeconds;
        }

        const String& Name() const override { return m_name; }

       private:
        template <typename T>
        bool LoadDevice(T& function, const char* name, String& error)
        {
          function = (T) m_runtime->api.getDeviceProcAddr(m_device, name);
          if (function == nullptr)
          {
            error = String("the Vulkan device has no ") + name;
            return false;
          }
          return true;
        }

        bool LoadDeviceApi(String& error)
        {
          DeviceApi& a = m_api;
          return LoadDevice(a.destroyDevice, "vkDestroyDevice", error) &&
                 LoadDevice(a.getDeviceQueue, "vkGetDeviceQueue", error) &&
                 LoadDevice(a.createBuffer, "vkCreateBuffer", error) &&
                 LoadDevice(a.destroyBuffer, "vkDestroyBuffer", error) &&
                 LoadDevice(a.getBufferMemoryRequirements, "vkGetBufferMemoryRequirements", error) &&
                 LoadDevice(a.allocateMemory, "vkAllocateMemory", error) &&
                 LoadDevice(a.freeMemory, "vkFreeMemory", error) &&
                 LoadDevice(a.bindBufferMemory, "vkBindBufferMemory", error) &&
                 LoadDevice(a.mapMemory, "vkMapMemory", error) && LoadDevice(a.unmapMemory, "vkUnmapMemory", error) &&
                 LoadDevice(a.createShaderModule, "vkCreateShaderModule", error) &&
                 LoadDevice(a.destroyShaderModule, "vkDestroyShaderModule", error) &&
                 LoadDevice(a.createDescriptorSetLayout, "vkCreateDescriptorSetLayout", error) &&
                 LoadDevice(a.destroyDescriptorSetLayout, "vkDestroyDescriptorSetLayout", error) &&
                 LoadDevice(a.createPipelineLayout, "vkCreatePipelineLayout", error) &&
                 LoadDevice(a.destroyPipelineLayout, "vkDestroyPipelineLayout", error) &&
                 LoadDevice(a.createComputePipelines, "vkCreateComputePipelines", error) &&
                 LoadDevice(a.destroyPipeline, "vkDestroyPipeline", error) &&
                 LoadDevice(a.createDescriptorPool, "vkCreateDescriptorPool", error) &&
                 LoadDevice(a.destroyDescriptorPool, "vkDestroyDescriptorPool", error) &&
                 LoadDevice(a.allocateDescriptorSets, "vkAllocateDescriptorSets", error) &&
                 LoadDevice(a.updateDescriptorSets, "vkUpdateDescriptorSets", error) &&
                 LoadDevice(a.createCommandPool, "vkCreateCommandPool", error) &&
                 LoadDevice(a.destroyCommandPool, "vkDestroyCommandPool", error) &&
                 LoadDevice(a.allocateCommandBuffers, "vkAllocateCommandBuffers", error) &&
                 LoadDevice(a.beginCommandBuffer, "vkBeginCommandBuffer", error) &&
                 LoadDevice(a.endCommandBuffer, "vkEndCommandBuffer", error) &&
                 LoadDevice(a.resetCommandBuffer, "vkResetCommandBuffer", error) &&
                 LoadDevice(a.cmdBindPipeline, "vkCmdBindPipeline", error) &&
                 LoadDevice(a.cmdBindDescriptorSets, "vkCmdBindDescriptorSets", error) &&
                 LoadDevice(a.cmdPushConstants, "vkCmdPushConstants", error) &&
                 LoadDevice(a.cmdDispatch, "vkCmdDispatch", error) &&
                 LoadDevice(a.cmdPipelineBarrier, "vkCmdPipelineBarrier", error) &&
                 LoadDevice(a.cmdCopyBuffer, "vkCmdCopyBuffer", error) &&
                 LoadDevice(a.cmdResetQueryPool, "vkCmdResetQueryPool", error) &&
                 LoadDevice(a.cmdWriteTimestamp, "vkCmdWriteTimestamp", error) &&
                 LoadDevice(a.createQueryPool, "vkCreateQueryPool", error) &&
                 LoadDevice(a.destroyQueryPool, "vkDestroyQueryPool", error) &&
                 LoadDevice(a.getQueryPoolResults, "vkGetQueryPoolResults", error) &&
                 LoadDevice(a.createFence, "vkCreateFence", error) &&
                 LoadDevice(a.destroyFence, "vkDestroyFence", error) &&
                 LoadDevice(a.resetFences, "vkResetFences", error) &&
                 LoadDevice(a.waitForFences, "vkWaitForFences", error) &&
                 LoadDevice(a.queueSubmit, "vkQueueSubmit", error) &&
                 LoadDevice(a.deviceWaitIdle, "vkDeviceWaitIdle", error) &&
                 (!m_runtime->rayQuery ||
                  (LoadDevice(a.getBufferDeviceAddress, "vkGetBufferDeviceAddress", error) &&
                   LoadDevice(a.createAccelerationStructure, "vkCreateAccelerationStructureKHR", error) &&
                   LoadDevice(a.destroyAccelerationStructure, "vkDestroyAccelerationStructureKHR", error) &&
                   LoadDevice(a.getAccelerationStructureBuildSizes, "vkGetAccelerationStructureBuildSizesKHR", error) &&
                   LoadDevice(a.cmdBuildAccelerationStructures, "vkCmdBuildAccelerationStructuresKHR", error) &&
                   LoadDevice(a.getAccelerationStructureDeviceAddress,
                              "vkGetAccelerationStructureDeviceAddressKHR",
                              error)));
        }

        static bool Check(VkResult result, const char* what, String& error)
        {
          if (result == VK_SUCCESS)
          {
            return true;
          }
          error = String("Vulkan could not create ") + what + ": " + ResultText(result);
          return false;
        }

        bool CreateLayout(String& error)
        {
          const uint32_t bindingCount                           = BindingCount();
          VkDescriptorSetLayoutBinding bindings[VkBindingCount] = {};
          for (uint32_t binding = 0; binding < bindingCount; ++binding)
          {
            bindings[binding].binding         = binding;
            bindings[binding].descriptorType  = DescriptorType(binding);
            bindings[binding].descriptorCount = 1;
            bindings[binding].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
          }

          VkDescriptorSetLayoutCreateInfo setInfo {};
          setInfo.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
          setInfo.bindingCount = bindingCount;
          setInfo.pBindings    = bindings;
          if (!Check(m_api.createDescriptorSetLayout(m_device, &setInfo, nullptr, &m_setLayout),
                     "a descriptor set layout",
                     error))
          {
            return false;
          }

          VkPushConstantRange pushRange {};
          pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
          pushRange.size       = sizeof(DispatchParams);

          VkPipelineLayoutCreateInfo layoutInfo {};
          layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
          layoutInfo.setLayoutCount         = 1;
          layoutInfo.pSetLayouts            = &m_setLayout;
          layoutInfo.pushConstantRangeCount = 1;
          layoutInfo.pPushConstantRanges    = &pushRange;
          if (!Check(m_api.createPipelineLayout(m_device, &layoutInfo, nullptr, &m_pipelineLayout),
                     "a pipeline layout",
                     error))
          {
            return false;
          }

          VkDescriptorPoolSize sizes[3] = {};
          sizes[0].type                 = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          sizes[0].descriptorCount      = VkStorageCount + 1;
          sizes[1].type                 = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          sizes[1].descriptorCount      = 1;
          sizes[2].type                 = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
          sizes[2].descriptorCount      = 1;

          VkDescriptorPoolCreateInfo poolInfo {};
          poolInfo.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
          poolInfo.maxSets       = 1;
          poolInfo.poolSizeCount = m_runtime->rayQuery ? 3 : 2;
          poolInfo.pPoolSizes    = sizes;
          if (!Check(m_api.createDescriptorPool(m_device, &poolInfo, nullptr, &m_descriptorPool),
                     "a descriptor pool",
                     error))
          {
            return false;
          }

          VkDescriptorSetAllocateInfo allocateInfo {};
          allocateInfo.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
          allocateInfo.descriptorPool     = m_descriptorPool;
          allocateInfo.descriptorSetCount = 1;
          allocateInfo.pSetLayouts        = &m_setLayout;
          return Check(m_api.allocateDescriptorSets(m_device, &allocateInfo, &m_descriptorSet),
                       "a descriptor set",
                       error);
        }

        bool CreatePipelines(String& error)
        {
          const struct
          {
            const uint32_t* code;
            size_t bytes;
          } kernels[] = {
              {ValiditySpirv, sizeof(ValiditySpirv)},
              {TraceSpirv,    sizeof(TraceSpirv)   },
              {ProbeSpirv,    sizeof(ProbeSpirv)   },
          };

          const struct
          {
            const uint32_t* code;
            size_t bytes;
          } rayQueryKernels[] = {
              {ValidityRqSpirv, sizeof(ValidityRqSpirv)},
              {TraceRqSpirv,    sizeof(TraceRqSpirv)   },
              {ProbeRqSpirv,    sizeof(ProbeRqSpirv)   },
          };

          for (int kernel = 0; kernel < 3; ++kernel)
          {
            VkShaderModuleCreateInfo moduleInfo {};
            moduleInfo.sType      = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            moduleInfo.codeSize   = m_runtime->rayQuery ? rayQueryKernels[kernel].bytes : kernels[kernel].bytes;
            moduleInfo.pCode      = m_runtime->rayQuery ? rayQueryKernels[kernel].code : kernels[kernel].code;

            VkShaderModule module = VK_NULL_HANDLE;
            if (!Check(m_api.createShaderModule(m_device, &moduleInfo, nullptr, &module), "a shader module", error))
            {
              return false;
            }

            VkComputePipelineCreateInfo pipelineInfo {};
            pipelineInfo.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
            pipelineInfo.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            pipelineInfo.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
            pipelineInfo.stage.module = module;
            pipelineInfo.stage.pName  = "main";
            pipelineInfo.layout       = m_pipelineLayout;

            const VkResult result =
                m_api.createComputePipelines(m_device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &m_pipelines[kernel]);
            m_api.destroyShaderModule(m_device, module, nullptr);
            if (!Check(result, "a compute pipeline", error))
            {
              m_pipelines[kernel] = VK_NULL_HANDLE;
              return false;
            }
          }
          return true;
        }

        int FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required) const
        {
          for (uint32_t type = 0; type < m_memory.memoryTypeCount; ++type)
          {
            if ((typeBits & (1u << type)) != 0 && (m_memory.memoryTypes[type].propertyFlags & required) == required)
            {
              return (int) type;
            }
          }
          return -1;
        }

        bool CreateBuffer(VulkanBuffer& buffer,
                          VkDeviceSize size,
                          VkBufferUsageFlags usage,
                          VkMemoryPropertyFlags properties,
                          String& error,
                          bool deviceAddress = false)
        {
          VkBufferCreateInfo bufferInfo {};
          bufferInfo.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
          bufferInfo.size        = size;
          bufferInfo.usage       = usage;
          bufferInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
          if (!Check(m_api.createBuffer(m_device, &bufferInfo, nullptr, &buffer.buffer), "a buffer", error))
          {
            buffer.buffer = VK_NULL_HANDLE;
            return false;
          }

          VkMemoryRequirements requirements {};
          m_api.getBufferMemoryRequirements(m_device, buffer.buffer, &requirements);
          const int type = FindMemoryType(requirements.memoryTypeBits, properties);
          if (type < 0)
          {
            error = "Vulkan has no memory type for a bake buffer.";
            DestroyBuffer(buffer);
            return false;
          }

          VkMemoryAllocateInfo allocateInfo {};
          allocateInfo.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
          allocateInfo.allocationSize  = requirements.size;
          allocateInfo.memoryTypeIndex = (uint32_t) type;
          VkMemoryAllocateFlagsInfo flagsInfo {};
          flagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
          flagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
          if (deviceAddress)
          {
            allocateInfo.pNext = &flagsInfo;
          }
          const VkResult result        = m_api.allocateMemory(m_device, &allocateInfo, nullptr, &buffer.memory);
          if (result != VK_SUCCESS)
          {
            buffer.memory = VK_NULL_HANDLE;
            error         = "Vulkan could not allocate " + std::to_string(size >> 20) +
                            " MB for a bake buffer: " + ResultText(result);
            DestroyBuffer(buffer);
            return false;
          }

          m_api.bindBufferMemory(m_device, buffer.buffer, buffer.memory, 0);
          buffer.size = size;

          if ((properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0 &&
              m_api.mapMemory(m_device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped) != VK_SUCCESS)
          {
            buffer.mapped = nullptr;
            error         = "Vulkan could not map a bake buffer.";
            DestroyBuffer(buffer);
            return false;
          }
          return true;
        }

        bool CreateStorage(VulkanBuffer& buffer, VkDeviceSize size, String& error)
        {
          return CreateBuffer(buffer,
                              size,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                  VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                              error);
        }

        void DestroyBuffer(VulkanBuffer& buffer)
        {
          if (buffer.mapped != nullptr)
          {
            m_api.unmapMemory(m_device, buffer.memory);
          }
          if (buffer.buffer != VK_NULL_HANDLE)
          {
            m_api.destroyBuffer(m_device, buffer.buffer, nullptr);
          }
          if (buffer.memory != VK_NULL_HANDLE)
          {
            m_api.freeMemory(m_device, buffer.memory, nullptr);
          }
          buffer = VulkanBuffer();
        }

        uint32_t BindingCount() const
        {
          return m_runtime->rayQuery ? (uint32_t) VkBindingCount : (uint32_t) VkSceneBinding;
        }

        static VkDescriptorType DescriptorType(uint32_t binding)
        {
          if (binding == VkParamsBinding)
          {
            return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
          }
          if (binding == VkSceneBinding)
          {
            return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
          }
          return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        }

        void WriteDescriptors()
        {
          VkDescriptorBufferInfo infos[VkBindingCount] = {};
          VkWriteDescriptorSet writes[VkBindingCount]  = {};
          VkWriteDescriptorSetAccelerationStructureKHR scene {};
          scene.sType                      = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
          scene.accelerationStructureCount = 1;
          scene.pAccelerationStructures    = &m_tlas.handle;

          uint32_t count                   = 0;
          for (uint32_t binding = 0; binding < BindingCount(); ++binding)
          {
            VkWriteDescriptorSet& write = writes[count];
            write.sType                 = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            write.dstSet                = m_descriptorSet;
            write.dstBinding            = binding;
            write.descriptorCount       = 1;
            write.descriptorType        = DescriptorType(binding);

            if (binding == VkSceneBinding)
            {
              // Written once the first upload built it.
              if (m_tlas.handle == VK_NULL_HANDLE)
              {
                continue;
              }
              write.pNext = &scene;
            }
            else
            {
              const VulkanBuffer& buffer =
                  binding == VkParamsBinding ? m_params : (binding == VkSlotBinding ? m_slots : m_buffers[binding]);
              infos[binding].buffer = buffer.buffer;
              infos[binding].range  = VK_WHOLE_SIZE;
              write.pBufferInfo     = &infos[binding];
            }
            ++count;
          }
          m_api.updateDescriptorSets(m_device, count, writes, 0, nullptr);
        }

        /** An acceleration structure and the buffer that holds it. */
        struct AccelerationStructure
        {
          VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
          VulkanBuffer buffer;
          VkDeviceAddress address = 0;
        };

        VkDeviceAddress AddressOf(const VulkanBuffer& buffer) const
        {
          VkBufferDeviceAddressInfo info {};
          info.sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
          info.buffer = buffer.buffer;
          return m_api.getBufferDeviceAddress(m_device, &info);
        }

        void DestroyStructure(AccelerationStructure& structure)
        {
          if (structure.handle != VK_NULL_HANDLE)
          {
            m_api.destroyAccelerationStructure(m_device, structure.handle, nullptr);
          }
          DestroyBuffer(structure.buffer);
          structure = AccelerationStructure();
        }

        void Barrier(VkCommandBuffer commands,
                     VkPipelineStageFlags srcStage,
                     VkAccessFlags srcAccess,
                     VkPipelineStageFlags dstStage,
                     VkAccessFlags dstAccess)
        {
          VkMemoryBarrier barrier {};
          barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
          barrier.srcAccessMask = srcAccess;
          barrier.dstAccessMask = dstAccess;
          m_api.cmdPipelineBarrier(commands, srcStage, dstStage, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        }

        /**
         * Builds `out` from `geometry` with `primitives` primitives, in a submit of its own. The inputs
         * the geometry points at must stay alive until this returns.
         */
        bool BuildStructure(VkAccelerationStructureTypeKHR type,
                            const VkAccelerationStructureGeometryKHR& geometry,
                            uint32_t primitives,
                            AccelerationStructure& out,
                            String& error)
        {
          VkAccelerationStructureBuildGeometryInfoKHR build {};
          build.sType         = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
          build.type          = type;
          build.flags         = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
          build.mode          = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
          build.geometryCount = 1;
          build.pGeometries   = &geometry;

          VkAccelerationStructureBuildSizesInfoKHR sizes {};
          sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
          m_api.getAccelerationStructureBuildSizes(m_device,
                                                   VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                   &build,
                                                   &primitives,
                                                   &sizes);

          if (!CreateBuffer(out.buffer,
                            glm::max(sizes.accelerationStructureSize, MinBufferBytes),
                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                            error,
                            true))
          {
            return false;
          }

          VkAccelerationStructureCreateInfoKHR createInfo {};
          createInfo.sType  = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
          createInfo.buffer = out.buffer.buffer;
          createInfo.size   = sizes.accelerationStructureSize;
          createInfo.type   = type;
          if (!Check(m_api.createAccelerationStructure(m_device, &createInfo, nullptr, &out.handle),
                     "an acceleration structure",
                     error))
          {
            out.handle = VK_NULL_HANDLE;
            return false;
          }

          const VkDeviceSize alignment = m_runtime->scratchAlignment;
          VulkanBuffer scratch;
          if (!CreateBuffer(scratch,
                            glm::max(sizes.buildScratchSize + alignment, MinBufferBytes),
                            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                            error,
                            true))
          {
            return false;
          }

          build.dstAccelerationStructure  = out.handle;
          build.scratchData.deviceAddress = (AddressOf(scratch) + alignment - 1) / alignment * alignment;

          VkAccelerationStructureBuildRangeInfoKHR range {};
          range.primitiveCount                                   = primitives;
          const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;

          const bool ok                                          = Submit(
              [&](VkCommandBuffer commands) -> void
              {
                Barrier(commands,
                        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
                m_api.cmdBuildAccelerationStructures(commands, 1, &build, &ranges);
                Barrier(commands,
                        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                        VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                        VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                        VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
              },
              error);
          DestroyBuffer(scratch);
          if (!ok)
          {
            return false;
          }

          VkAccelerationStructureDeviceAddressInfoKHR addressInfo {};
          addressInfo.sType                 = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
          addressInfo.accelerationStructure = out.handle;
          out.address                       = m_api.getAccelerationStructureDeviceAddress(m_device, &addressInfo);
          return true;
        }

        /**
         * Builds the acceleration structures the ray query kernels cast against: one bottom level per
         * group of triangles - those that stop light and those it passes through, so a shadow ray can
         * mask the latter out - and a top level with an instance of each. The triangles go in the
         * order of their slots, and `slots` maps an instance's primitives back to them.
         */
        bool BuildScene(const GpuSceneData& scene, String& error)
        {
          for (AccelerationStructure& blas : m_blas)
          {
            DestroyStructure(blas);
          }
          DestroyStructure(m_tlas);

          const size_t triangleCount = scene.triangles.size() / 3;
          std::vector<float> positions[2];
          std::vector<uint32_t> slots[2];
          for (size_t slot = 0; slot < triangleCount; ++slot)
          {
            const Vec4& p0    = scene.triangles[slot * 3];
            const Vec3 e1     = Vec3(scene.triangles[slot * 3 + 1]);
            const Vec3 e2     = Vec3(scene.triangles[slot * 3 + 2]);

            uint32_t material = 0;
            std::memcpy(&material, &p0.w, sizeof(material));
            const size_t entry    = (size_t) glm::min(material, scene.materialCount - 1) * 2;
            const int group       = entry < scene.materials.size() && scene.materials[entry].w > 0.5f ? 1 : 0;

            const Vec3 corners[3] = {Vec3(p0), Vec3(p0) + e1, Vec3(p0) + e2};
            for (const Vec3& corner : corners)
            {
              positions[group].push_back(corner.x);
              positions[group].push_back(corner.y);
              positions[group].push_back(corner.z);
            }
            slots[group].push_back((uint32_t) slot);
          }

          std::vector<uint32_t> slotMap = slots[0];
          slotMap.insert(slotMap.end(), slots[1].begin(), slots[1].end());
          DestroyBuffer(m_slots);
          if (!CreateStorage(m_slots,
                             glm::max((VkDeviceSize) (slotMap.size() * sizeof(uint32_t)), MinBufferBytes),
                             error) ||
              (!slotMap.empty() && !Write(m_slots, slotMap.data(), slotMap.size() * sizeof(uint32_t), error)))
          {
            return false;
          }

          std::vector<VkAccelerationStructureInstanceKHR> instances;
          for (int group = 0; group < 2; ++group)
          {
            if (slots[group].empty())
            {
              continue;
            }

            VulkanBuffer vertices;
            const size_t bytes = positions[group].size() * sizeof(float);
            if (!CreateBuffer(vertices,
                              bytes,
                              VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                  VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                              error,
                              true) ||
                !Write(vertices, positions[group].data(), bytes, error))
            {
              DestroyBuffer(vertices);
              return false;
            }

            VkAccelerationStructureGeometryKHR geometry {};
            geometry.sType                    = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            geometry.geometryType             = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
            geometry.flags                    = VK_GEOMETRY_OPAQUE_BIT_KHR;
            geometry.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
            geometry.geometry.triangles.vertexFormat             = VK_FORMAT_R32G32B32_SFLOAT;
            geometry.geometry.triangles.vertexData.deviceAddress = AddressOf(vertices);
            geometry.geometry.triangles.vertexStride             = 3 * sizeof(float);
            geometry.geometry.triangles.maxVertex                = (uint32_t) (slots[group].size() * 3 - 1);
            geometry.geometry.triangles.indexType                = VK_INDEX_TYPE_NONE_KHR;

            const bool built = BuildStructure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                              geometry,
                                              (uint32_t) slots[group].size(),
                                              m_blas[group],
                                              error);
            DestroyBuffer(vertices);
            if (!built)
            {
              return false;
            }

            VkAccelerationStructureInstanceKHR instance {};
            instance.transform.matrix[0][0]         = 1.0f;
            instance.transform.matrix[1][1]         = 1.0f;
            instance.transform.matrix[2][2]         = 1.0f;
            instance.instanceCustomIndex            = group == 0 ? 0u : (uint32_t) slots[0].size();
            instance.mask                           = group == 0 ? 0x01u : 0x02u;
            instance.flags                          = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            instance.accelerationStructureReference = m_blas[group].address;
            instances.push_back(instance);
          }

          VulkanBuffer instanceBuffer;
          const size_t instanceBytes =
              glm::max(instances.size(), (size_t) 1) * sizeof(VkAccelerationStructureInstanceKHR);
          if (!CreateBuffer(instanceBuffer,
                            instanceBytes,
                            VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                            error,
                            true) ||
              (!instances.empty() && !Write(instanceBuffer,
                                            instances.data(),
                                            instances.size() * sizeof(VkAccelerationStructureInstanceKHR),
                                            error)))
          {
            DestroyBuffer(instanceBuffer);
            return false;
          }

          VkAccelerationStructureGeometryKHR geometry {};
          geometry.sType                    = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
          geometry.geometryType             = VK_GEOMETRY_TYPE_INSTANCES_KHR;
          geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
          geometry.geometry.instances.data.deviceAddress = AddressOf(instanceBuffer);

          const bool built                               = BuildStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                                                                          geometry,
                                                                          (uint32_t) instances.size(),
                                                                          m_tlas,
                                                                          error);
          DestroyBuffer(instanceBuffer);
          return built;
        }

        /** Makes every earlier transfer and shader write visible to what the command buffer does next. */
        void FullBarrier(VkCommandBuffer commands, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess)
        {
          VkMemoryBarrier barrier {};
          barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
          barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
          barrier.dstAccessMask = dstAccess;
          m_api.cmdPipelineBarrier(commands,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   dstStage,
                                   0,
                                   1,
                                   &barrier,
                                   0,
                                   nullptr,
                                   0,
                                   nullptr);
        }

        /**
         * Records one command buffer, submits it and waits for it. Every call starts with a barrier
         * against the previous one, so the work runs strictly in order.
         */
        bool Submit(const std::function<void(VkCommandBuffer)>& record, String& error)
        {
          m_api.resetCommandBuffer(m_commands, 0);

          VkCommandBufferBeginInfo beginInfo {};
          beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
          beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
          m_api.beginCommandBuffer(m_commands, &beginInfo);
          FullBarrier(m_commands,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                          VK_ACCESS_TRANSFER_WRITE_BIT);
          record(m_commands);
          m_api.endCommandBuffer(m_commands);

          VkSubmitInfo submitInfo {};
          submitInfo.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
          submitInfo.commandBufferCount = 1;
          submitInfo.pCommandBuffers    = &m_commands;

          m_api.resetFences(m_device, 1, &m_fence);
          VkResult result = m_api.queueSubmit(m_queue, 1, &submitInfo, m_fence);
          if (result == VK_SUCCESS)
          {
            result = m_api.waitForFences(m_device, 1, &m_fence, VK_TRUE, FenceTimeoutNanoseconds);
          }

          if (result != VK_SUCCESS)
          {
            error = "Vulkan trace failed: " + ResultText(result);
            return false;
          }
          return true;
        }

        /** Copies `bytes` from the host into `buffer`, through the staging buffer. */
        bool Write(VulkanBuffer& buffer, const void* data, size_t bytes, String& error)
        {
          const ubyte* source = (const ubyte*) data;
          for (size_t done = 0; done < bytes;)
          {
            const VkDeviceSize piece = glm::min((VkDeviceSize) (bytes - done), StagingBytes);
            std::memcpy(m_staging.mapped, source + done, (size_t) piece);

            VkBufferCopy region {};
            region.dstOffset = done;
            region.size      = piece;
            if (!Submit([&](VkCommandBuffer commands) -> void
                        { m_api.cmdCopyBuffer(commands, m_staging.buffer, buffer.buffer, 1, &region); },
                        error))
            {
              return false;
            }
            done += (size_t) piece;
          }
          return true;
        }

        /** Copies the first `bytes` of `buffer` to the host, through the staging buffer. */
        bool Read(const VulkanBuffer& buffer, void* out, size_t bytes, String& error)
        {
          ubyte* target = (ubyte*) out;
          for (size_t done = 0; done < bytes;)
          {
            const VkDeviceSize piece = glm::min((VkDeviceSize) (bytes - done), StagingBytes);

            VkBufferCopy region {};
            region.srcOffset = done;
            region.size      = piece;
            if (!Submit(
                    [&](VkCommandBuffer commands) -> void
                    {
                      m_api.cmdCopyBuffer(commands, buffer.buffer, m_staging.buffer, 1, &region);
                      FullBarrier(commands, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
                    },
                    error))
            {
              return false;
            }

            std::memcpy(target + done, m_staging.mapped, (size_t) piece);
            done += (size_t) piece;
          }
          return true;
        }

        void Destroy()
        {
          if (m_device == VK_NULL_HANDLE)
          {
            return;
          }

          if (m_api.deviceWaitIdle != nullptr)
          {
            m_api.deviceWaitIdle(m_device);
          }

          if (m_api.destroyBuffer != nullptr)
          {
            for (VulkanBuffer& buffer : m_buffers)
            {
              DestroyBuffer(buffer);
            }
            DestroyBuffer(m_params);
            DestroyBuffer(m_staging);
            DestroyBuffer(m_slots);
          }

          if (m_api.destroyAccelerationStructure != nullptr)
          {
            for (AccelerationStructure& blas : m_blas)
            {
              DestroyStructure(blas);
            }
            DestroyStructure(m_tlas);
          }

          for (VkPipeline& pipeline : m_pipelines)
          {
            if (pipeline != VK_NULL_HANDLE)
            {
              m_api.destroyPipeline(m_device, pipeline, nullptr);
              pipeline = VK_NULL_HANDLE;
            }
          }

          if (m_descriptorPool != VK_NULL_HANDLE)
          {
            m_api.destroyDescriptorPool(m_device, m_descriptorPool, nullptr);
          }
          if (m_pipelineLayout != VK_NULL_HANDLE)
          {
            m_api.destroyPipelineLayout(m_device, m_pipelineLayout, nullptr);
          }
          if (m_setLayout != VK_NULL_HANDLE)
          {
            m_api.destroyDescriptorSetLayout(m_device, m_setLayout, nullptr);
          }
          if (m_queryPool != VK_NULL_HANDLE)
          {
            m_api.destroyQueryPool(m_device, m_queryPool, nullptr);
          }
          if (m_fence != VK_NULL_HANDLE)
          {
            m_api.destroyFence(m_device, m_fence, nullptr);
          }
          if (m_commandPool != VK_NULL_HANDLE)
          {
            m_api.destroyCommandPool(m_device, m_commandPool, nullptr);
          }

          if (m_api.destroyDevice != nullptr)
          {
            m_api.destroyDevice(m_device, nullptr);
          }
          else
          {
            // The device was made but its entry points could not be loaded; ask the instance.
            PFN_vkDestroyDevice destroy =
                (PFN_vkDestroyDevice) m_runtime->api.getInstanceProcAddr(m_runtime->instance, "vkDestroyDevice");
            if (destroy != nullptr)
            {
              destroy(m_device, nullptr);
            }
          }
          m_device = VK_NULL_HANDLE;
        }

       private:
        /** Keeps the instance and the loader alive for as long as the device. */
        std::shared_ptr<VulkanRuntime> m_runtime;
        DeviceApi m_api;
        VkPhysicalDeviceMemoryProperties m_memory {};

        VkDevice m_device                 = VK_NULL_HANDLE;
        VkQueue m_queue                   = VK_NULL_HANDLE;
        VkCommandPool m_commandPool       = VK_NULL_HANDLE;
        VkCommandBuffer m_commands        = VK_NULL_HANDLE;
        VkFence m_fence                   = VK_NULL_HANDLE;
        VkQueryPool m_queryPool           = VK_NULL_HANDLE;
        VkDescriptorSetLayout m_setLayout = VK_NULL_HANDLE;
        VkPipelineLayout m_pipelineLayout = VK_NULL_HANDLE;
        VkDescriptorPool m_descriptorPool = VK_NULL_HANDLE;
        VkDescriptorSet m_descriptorSet   = VK_NULL_HANDLE;
        VkPipeline m_pipelines[3]         = {};

        VulkanBuffer m_buffers[VkStorageCount];
        VulkanBuffer m_params;
        VulkanBuffer m_staging;

        // Ray query path: the triangle slot of every primitive, and the scene's acceleration structures.
        VulkanBuffer m_slots;
        AccelerationStructure m_blas[2];
        AccelerationStructure m_tlas;

        /** The scalars of the last upload; its arrays are not kept. */
        GpuSceneData m_scene;
        String m_name;
      };
    } // namespace

    std::unique_ptr<GpuTraceDevice> CreateVulkanTraceDevice(const std::shared_ptr<VulkanRuntime>& runtime,
                                                            String& error)
    {
      if (runtime == nullptr)
      {
        error = "no Vulkan device was chosen";
        return nullptr;
      }

      std::unique_ptr<VulkanTraceDevice> device = std::make_unique<VulkanTraceDevice>(runtime);
      if (!device->Init(error))
      {
        return nullptr;
      }
      return device;
    }

  } // namespace LightProbeBake
} // namespace ToolKit

#endif
