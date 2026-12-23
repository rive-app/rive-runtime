/*
 * Copyright 2025 Rive
 */

#include <algorithm>
#include <string>
#include <sstream>
#include "rive/renderer/vulkan/vkutil.hpp"
#include "rive_vk_bootstrap/vulkan_device.hpp"
#include "rive_vk_bootstrap/vulkan_instance.hpp"
#include "shaders/constants.glsl"
#include "logging.hpp"
#include "vulkan_error_handling.hpp"
#include "vulkan_library.hpp"

namespace rive_vkb
{
class VulkanInstance;

static const char* physicalDeviceTypeName(VkPhysicalDeviceType type)
{
  switch (type)
  {
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      return "Integrated";
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      return "Discrete";
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      return "Virtual";
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
      return "CPU";
    default:
      return "Other";
  }
}

VulkanDevice::DriverVersion unpackDriverVersion(
    const VkPhysicalDeviceProperties& props)
{
  if (props.vendorID == rive::gpu::vkutil::vendors::NVIDIA)
  {
    // NVidia uses 10|8|8|6 encoding for driver version. We'll ignore the
    // fourth version section.
    return {
        .major = props.driverVersion >> 22,
        .minor = (props.driverVersion >> 14) & 0xff,
        .patch = (props.driverVersion >> 6) & 0xff,
    };
  }
#ifdef _WIN32
  else if (props.vendorID == rive::gpu::vkutil::vendors::Intel)
  {
    return {
        .major = props.driverVersion >> 14,
        .minor = props.driverVersion & 0x3fff,
        .patch = 0,
    };
  }
#endif
  else
  {
    // Everything else seems to use the standard Vulkan encoding.
    return {
        .major = VK_API_VERSION_MAJOR(props.driverVersion),
        .minor = VK_API_VERSION_MINOR(props.driverVersion),
        .patch = VK_API_VERSION_PATCH(props.driverVersion),
    };
  }
}

std::unique_ptr<VulkanDevice> VulkanDevice::Create(
    VulkanInstance& instance,
    const Options& opts)
{
  bool success = true;

  // Private constructor, can't use make_unique
  auto outDevice = std::unique_ptr<VulkanDevice>{
      new VulkanDevice(instance, opts, &success)};
  CONFIRM_OR_RETURN_VALUE(success, nullptr);
  return outDevice;
}

VulkanDevice::VulkanDevice(
    VulkanInstance& instance,
    const Options& opts,
    bool* successOut)
{
  *successOut = false;

  assert(
      !opts.headless ||
      opts.presentationSurfaceForDeviceSelection == VK_NULL_HANDLE &&
          "It doesn't make sense to specify a presentation surface for a "
          "headless device");

  const char* nameFilter = opts.gpuNameFilter;
  if (const char* gpuFromEnv = getenv("RIVE_GPU"); gpuFromEnv != nullptr)
  {
    // Override the program's GPU filter with one from the environment if
    // it's set.
    nameFilter = gpuFromEnv;
  }

  auto findResult = tryFindCompatiblePhysicalDevice(
      instance,
      nameFilter,
      opts.presentationSurfaceForDeviceSelection,
      opts.minimumSupportedAPIVersion);
  CONFIRM_OR_RETURN(findResult.has_value());

  m_physicalDevice = findResult->physicalDevice;
  m_name = findResult->deviceName;
  m_deviceType = findResult->deviceType;
  m_driverVersion = findResult->driverVersion;

  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN(
      vkGetPhysicalDeviceFeatures,
      instance);

  VkPhysicalDeviceFeatures supportedFeatures;
  vkGetPhysicalDeviceFeatures(m_physicalDevice, &supportedFeatures);

  VkPhysicalDeviceFeatures requestedFeatures = {
      .independentBlend = !opts.coreFeaturesOnly &&
                          supportedFeatures.independentBlend,
      .drawIndirectFirstInstance = supportedFeatures.drawIndirectFirstInstance,
      .depthClamp = supportedFeatures.depthClamp,
      .depthBiasClamp = supportedFeatures.depthBiasClamp,
      // We use wireframe for debugging, so enable it even in core mode
      .fillModeNonSolid = supportedFeatures.fillModeNonSolid,
      .samplerAnisotropy = supportedFeatures.samplerAnisotropy,

      // VkPhysicalDeviceFeatures field order: textureCompression* must
      // come before fragmentStoresAndAtomics (-Wreorder-init-list).
      .textureCompressionETC2 = supportedFeatures.textureCompressionETC2,
      .textureCompressionASTC_LDR = supportedFeatures
                                        .textureCompressionASTC_LDR,
      .textureCompressionBC = supportedFeatures.textureCompressionBC,

      // Always enable this
      .fragmentStoresAndAtomics = supportedFeatures.fragmentStoresAndAtomics,
      // Two of the formats WebGPU stores to need it.
      .shaderStorageImageExtendedFormats =
          supportedFeatures.shaderStorageImageExtendedFormats,

      .shaderClipDistance = !opts.coreFeaturesOnly &&
                            supportedFeatures.shaderClipDistance,
  };

  m_riveVulkanFeatures = {
      // The version actually in effect, not the device's ceiling: core
      // features are only usable when the instance asked for them too, and
      // the effective version is the lesser of the two.
      // NOTE: instance.apiVersion() is "opts.idealAPIVersion" verbatim --
      // clamped only if the loader itself is pre-1.1, never against the
      // physical device.
      .apiVersion = std::min(
          instance.apiVersion(),
          findResult->deviceAPIVersion),
      .independentBlend = bool(requestedFeatures.independentBlend),
      .fillModeNonSolid = bool(requestedFeatures.fillModeNonSolid),
      .fragmentStoresAndAtomics = opts.atomics &&
                                  bool(requestedFeatures
                                           .fragmentStoresAndAtomics),
      .shaderStorageImageExtendedFormats = bool(
          requestedFeatures.shaderStorageImageExtendedFormats),
      .shaderClipDistance = bool(requestedFeatures.shaderClipDistance),
      .samplerAnisotropy = bool(requestedFeatures.samplerAnisotropy),
      .depthBiasClamp = bool(requestedFeatures.depthBiasClamp),
      .depthClamp = bool(requestedFeatures.depthClamp),
      .textureCompressionBC = bool(requestedFeatures.textureCompressionBC),
      .textureCompressionASTC_LDR = bool(
          requestedFeatures.textureCompressionASTC_LDR),
      .textureCompressionETC2 = bool(requestedFeatures.textureCompressionETC2),
      .drawIndirectFirstInstance = bool(
          requestedFeatures.drawIndirectFirstInstance),
  };

  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN(
      vkEnumerateDeviceExtensionProperties,
      instance);

  // A failed enumeration leaves the extension list empty instead of failing
  // here: the device may still work without extensions, and anything that
  // requires one fails below with its own message.
  std::vector<VkExtensionProperties> supportedExtensions;
  {
    uint32_t count = 0;
    VkResult result = vkEnumerateDeviceExtensionProperties(
        m_physicalDevice,
        nullptr,
        &count,
        nullptr);
    if (result != VK_SUCCESS)
    {
      LOG_VULKAN_ERROR_LINE(
          result,
          "Failed to query Vulkan device extension count; continuing "
          "without device extensions.");
    }
    else
    {
      supportedExtensions.resize(count);
      result = vkEnumerateDeviceExtensionProperties(
          m_physicalDevice,
          nullptr,
          &count,
          supportedExtensions.data());
      if (result != VK_SUCCESS)
      {
        LOG_VULKAN_ERROR_LINE(
            result,
            "Failed to enumerate Vulkan device extensions; continuing "
            "without device extensions.");
        supportedExtensions.clear();
      }
    }
  }

  std::vector<const char*> addedExtensions(
      opts.extraExtensions.begin(),
      opts.extraExtensions.end());

  // This extension *must* be enabled if it's supported (it's usually on a
  // device that is not a fully-conforming device)
  if (addExtensionIfSupported(
          "VK_KHR_portability_subset",
          supportedExtensions,
          addedExtensions))
  {
    m_riveVulkanFeatures.VK_KHR_portability_subset = true;
  }

  if (!opts.headless)
  {
    CONFIRM_OR_RETURN_MSG(
        addExtensionIfSupported(
            VK_KHR_SWAPCHAIN_EXTENSION_NAME,
            supportedExtensions,
            addedExtensions),
        "Cannot create device: %s is not supported.",
        VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  }

  // If these have values we'll use them in the VkDeviceCreateInfo chain
  std::optional<VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT>
      rasterOrderFeatures;
  std::optional<VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT>
      interlockFeatures;
  std::optional<VkPhysicalDeviceColorWriteEnableFeaturesEXT>
      colorWriteEnableFeatures;
  std::optional<VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT>
      listRestartFeatures;

  if (!opts.coreFeaturesOnly)
  {
    rasterOrderFeatures = tryEnableRasterOrderFeatures(
        instance,
        supportedExtensions,
        addedExtensions);
    interlockFeatures = tryEnableInterlockFeatures(
        instance,
        supportedExtensions,
        addedExtensions);
    colorWriteEnableFeatures = tryEnableColorWriteEnableFeatures(
        instance,
        supportedExtensions,
        addedExtensions);
    listRestartFeatures = tryEnableListRestartFeatures(
        instance,
        supportedExtensions,
        addedExtensions);
  }

  std::optional<VkPhysicalDeviceMultiviewFeatures> multiviewFeatures;
  if (opts.multiview)
  {
    multiviewFeatures = tryEnableMultiviewFeatures(instance);
  }
  std::optional<VkPhysicalDeviceFragmentDensityMapFeaturesEXT>
      densityMapFeatures;
  if (opts.fragmentDensityMap)
  {
    densityMapFeatures = tryEnableFragmentDensityMapFeatures(
        instance,
        supportedExtensions,
        addedExtensions);
  }

  // Get our list of queue family properties.
  {
    DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN(
        vkGetPhysicalDeviceQueueFamilyProperties,
        instance);
    uint32_t count;
    vkGetPhysicalDeviceQueueFamilyProperties(m_physicalDevice, &count, nullptr);
    m_queueFamilyProperties.resize(count);
    vkGetPhysicalDeviceQueueFamilyProperties(
        m_physicalDevice,
        &count,
        m_queueFamilyProperties.data());
  }

  // Now find the graphics queue in the list. Prefer a queue with both graphics
  // and compute (this should always be the case in practice), but fall back to
  // a graphics-only queue if one with graphics and compute isn't found.
  static constexpr VkQueueFlags RequiredFlags[] = {
      VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT,
      VK_QUEUE_GRAPHICS_BIT,
  };

  m_graphicsQueueFamilyIndex = std::numeric_limits<uint32_t>::max();
  for (VkQueueFlags requiredFlags : RequiredFlags)
  {
    for (uint32_t i = 0; i < m_queueFamilyProperties.size(); i++)
    {
      if ((m_queueFamilyProperties[i].queueFlags & requiredFlags) ==
          requiredFlags)
      {
        m_graphicsQueueFamilyIndex = i;
        break;
      }
    }

    if (m_graphicsQueueFamilyIndex != std::numeric_limits<uint32_t>::max())
    {
      break;
    }
  }

  CONFIRM_OR_RETURN_MSG(
      m_graphicsQueueFamilyIndex != std::numeric_limits<uint32_t>::max(),
      "Could not find graphics queue index");

  // We're going to create a single queue (the graphics queue) with a priority
  // of 1.
  float queuePriority = 1.0f;
  VkDeviceQueueCreateInfo queueCreateInfo = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = m_graphicsQueueFamilyIndex,
      .queueCount = 1,
      .pQueuePriorities = &queuePriority,
  };

  VkDeviceQueueGlobalPriorityCreateInfoKHR globalPriorityInfo = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
  };
  if (opts.queueGlobalPriority.has_value() &&
      (addExtensionIfSupported(
           VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME,
           supportedExtensions,
           addedExtensions) ||
       addExtensionIfSupported(
           VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME,
           supportedExtensions,
           addedExtensions)))
  {
    globalPriorityInfo.globalPriority = opts.queueGlobalPriority.value();
    queueCreateInfo.pNext = &globalPriorityInfo;
  }

  // Finally create the actual device.
  VkDeviceCreateInfo deviceCreateInfo = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = nullptr,
      .queueCreateInfoCount = 1,
      .pQueueCreateInfos = &queueCreateInfo,
      .enabledExtensionCount = uint32_t(addedExtensions.size()),
      .ppEnabledExtensionNames = addedExtensions.data(),
      .pEnabledFeatures = &requestedFeatures,
  };
  if (multiviewFeatures.has_value())
  {
    multiviewFeatures.value().pNext = const_cast<void*>(deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &multiviewFeatures.value();
  }
  if (densityMapFeatures.has_value())
  {
    densityMapFeatures.value().pNext = const_cast<void*>(
        deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &densityMapFeatures.value();
  }
  if (rasterOrderFeatures.has_value())
  {
    rasterOrderFeatures.value().pNext = const_cast<void*>(
        deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &rasterOrderFeatures.value();
  }
  if (interlockFeatures.has_value())
  {
    interlockFeatures.value().pNext = const_cast<void*>(deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &interlockFeatures.value();
  }
  if (colorWriteEnableFeatures.has_value())
  {
    colorWriteEnableFeatures.value().pNext = const_cast<void*>(
        deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &colorWriteEnableFeatures.value();
  }
  if (listRestartFeatures.has_value())
  {
    listRestartFeatures.value().pNext = const_cast<void*>(
        deviceCreateInfo.pNext);
    deviceCreateInfo.pNext = &listRestartFeatures.value();
  }

  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN(vkCreateDevice, instance);
  VkResult createResult = vkCreateDevice(
      m_physicalDevice,
      &deviceCreateInfo,
      nullptr,
      &m_device);
  if ((createResult == VK_ERROR_NOT_PERMITTED_KHR ||
       createResult == VK_ERROR_INITIALIZATION_FAILED) &&
      queueCreateInfo.pNext != nullptr)
  {
    // The extension does not promise every priority for every queue
    // family. A refused priority is not worth losing the device over.
    queueCreateInfo.pNext = nullptr;
    createResult = vkCreateDevice(
        m_physicalDevice,
        &deviceCreateInfo,
        nullptr,
        &m_device);
  }
  VK_CONFIRM_OR_RETURN_MSG(createResult, "Failed to create Vulkan device.");

  LOAD_MEMBER_INSTANCE_FUNC_OR_RETURN(this, vkGetDeviceProcAddr, instance);
  LOAD_MEMBER_INSTANCE_FUNC_OR_RETURN(this, vkDeviceWaitIdle, instance);

  // Unfortunately, this function cannot be loaded until the device already
  // exists, so if this fails for some reason (it shouldn't, in practice),
  // it's unrecoverable as we would be unable to destroy the device.
  m_vkDestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(
      m_vkGetDeviceProcAddr(m_device, "vkDestroyDevice"));
  if (m_vkDestroyDevice == nullptr)
  {
    LOG_ERROR_LINE(
        "Could not load Vulkan function 'vkDestroyDevice'. This is an unrecoverable failure, becasue there is no way to properly dispose of the already-created Vulkan device.");
    abort();
  }

  m_vkGetDeviceQueue = reinterpret_cast<PFN_vkGetDeviceQueue>(
      m_vkGetDeviceProcAddr(m_device, "vkGetDeviceQueue"));
  CONFIRM_OR_RETURN_MSG(
      m_vkGetDeviceQueue != nullptr,
      "Could not load Vulkan function 'vkGetDeviceQueue'");

  // These functions are only required for presentation-based code - they can
  //  be missing (null) in headless mode
  LOAD_MEMBER_INSTANCE_FUNC(
      this,
      vkGetPhysicalDeviceSurfaceFormatsKHR,
      instance);
  LOAD_MEMBER_INSTANCE_FUNC(
      this,
      vkGetPhysicalDeviceSurfacePresentModesKHR,
      instance);
  LOAD_MEMBER_INSTANCE_FUNC(
      this,
      vkGetPhysicalDeviceSurfaceCapabilitiesKHR,
      instance);
  if (!opts.headless)
  {
    CONFIRM_OR_RETURN_MSG(
        m_vkGetPhysicalDeviceSurfaceFormatsKHR != nullptr,
        "Failed to load Vulkan function 'vkGetPhysicalDeviceSurfaceFormatsKHR'");

    CONFIRM_OR_RETURN_MSG(
        m_vkGetPhysicalDeviceSurfacePresentModesKHR != nullptr,
        "Failed to load Vulkan function 'vkGetPhysicalDeviceSurfacePresentModesKHR'");

    CONFIRM_OR_RETURN_MSG(
        m_vkGetPhysicalDeviceSurfaceCapabilitiesKHR != nullptr,
        "Failed to load Vulkan function 'vkGetPhysicalDeviceSurfaceCapabilitiesKHR'");
  }

  if (opts.printInitializationMessage)
  {
    printf(
        "==== Vulkan %i.%i.%i GPU (%s): %s (driver %i.%i.%i) [ ",
        VK_API_VERSION_MAJOR(m_riveVulkanFeatures.apiVersion),
        VK_API_VERSION_MINOR(m_riveVulkanFeatures.apiVersion),
        VK_API_VERSION_PATCH(m_riveVulkanFeatures.apiVersion),
        physicalDeviceTypeName(findResult->deviceType),
        findResult->deviceName.c_str(),
        findResult->driverVersion.major,
        findResult->driverVersion.minor,
        findResult->driverVersion.patch);
    struct CommaSeparator
    {
      const char* m_separator = "";
      const char* operator*() { return std::exchange(m_separator, ", "); }
    } commaSeparator;
    if (m_riveVulkanFeatures.independentBlend)
      printf("%sindependentBlend", *commaSeparator);
    if (m_riveVulkanFeatures.fillModeNonSolid)
      printf("%sfillModeNonSolid", *commaSeparator);
    if (m_riveVulkanFeatures.fragmentStoresAndAtomics)
      printf("%sfragmentStoresAndAtomics", *commaSeparator);
    if (m_riveVulkanFeatures.shaderStorageImageExtendedFormats)
      printf("%sshaderStorageImageExtendedFormats", *commaSeparator);
    if (m_riveVulkanFeatures.shaderClipDistance)
      printf("%sshaderClipDistance", *commaSeparator);
    if (m_riveVulkanFeatures.rasterizationOrderColorAttachmentAccess)
      printf("%srasterizationOrderColorAttachmentAccess", *commaSeparator);
    if (m_riveVulkanFeatures.fragmentShaderPixelInterlock)
      printf("%sfragmentShaderPixelInterlock", *commaSeparator);
    if (m_riveVulkanFeatures.colorWriteEnable)
      printf("%scolorWriteEnable", *commaSeparator);
    if (m_riveVulkanFeatures.primitiveTopologyListRestart)
      printf("%sprimitiveTopologyListRestart", *commaSeparator);
    if (m_riveVulkanFeatures.VK_KHR_portability_subset)
      printf("%sVK_KHR_portability_subset", *commaSeparator);
    printf(" ] ====\n");
  }

  *successOut = true;
}

VulkanDevice::~VulkanDevice()
{
  if (m_device != VK_NULL_HANDLE)
  {
    m_vkDestroyDevice(m_device, nullptr);
  }
}

VkResult VulkanDevice::getSurfaceCapabilities(
    VkSurfaceKHR surface,
    VkSurfaceCapabilitiesKHR* outCaps) const
{
  if (m_vkGetPhysicalDeviceSurfaceCapabilitiesKHR == nullptr)
  {
    LOG_ERROR_LINE(
        "Could not load Vulkan function 'vkGetPhysicalDeviceSurfaceCapabilitiesKHR', cannot get surface capabilities.");
    return {};
  }

  assert(outCaps != nullptr);
  return m_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      m_physicalDevice,
      surface,
      outCaps);
}

bool VulkanDevice::hasSupportedDevice(
    VulkanInstance& instance,
    uint32_t minimumSupportedAPIVersion)
{
  std::vector<VkPhysicalDevice> physicalDevices;
  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN_VALUE(
      vkEnumeratePhysicalDevices,
      instance,
      false);

  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN_VALUE(
      vkGetPhysicalDeviceProperties,
      instance,
      false);

  {
    uint32_t count;
    VK_CONFIRM_OR_RETURN_VALUE_MSG(
        vkEnumeratePhysicalDevices(instance.vkInstance(), &count, nullptr),
        false,
        "Failed to query Vulkan physical device count.");

    physicalDevices.resize(count);
    VK_CONFIRM_OR_RETURN_VALUE_MSG(
        vkEnumeratePhysicalDevices(
            instance.vkInstance(),
            &count,
            physicalDevices.data()),
        false,
        "Failed to enumerate Vulkan physical devices.");
  }

  for (auto& device : physicalDevices)
  {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(device, &props);
    if (props.apiVersion >= minimumSupportedAPIVersion)
    {
      return true;
    }
  }

  return false;
}

std::optional<VulkanDevice::FindDeviceResult> VulkanDevice::
    tryFindCompatiblePhysicalDevice(
        VulkanInstance& instance,
        const char* nameFilter,
        VkSurfaceKHR optionalSurfaceForValidation,
        uint32_t minimumSupportedAPIVersion)
{
  if (nameFilter != nullptr && nameFilter[0] == '\0')
  {
    // Clear name filter if it's empty string.
    nameFilter = nullptr;
  }

  auto desiredDeviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
  if (nameFilter != nullptr &&
      (strcmp(nameFilter, "integrated") == 0 || strcmp(nameFilter, "i") == 0))
  {
    // "i" and "integrated" are special-case nameFilters that mean "use the
    // integrated GPU".
    desiredDeviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    nameFilter = nullptr;
  }

  std::vector<VkPhysicalDevice> physicalDevices;
  {
    DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN_VALUE(
        vkEnumeratePhysicalDevices,
        instance,
        std::nullopt);

    uint32_t count;
    VK_CONFIRM_OR_RETURN_VALUE_MSG(
        vkEnumeratePhysicalDevices(instance.vkInstance(), &count, nullptr),
        std::nullopt,
        "Failed to query Vulkan physical device count.");
    physicalDevices.resize(count);
    VK_CONFIRM_OR_RETURN_VALUE_MSG(
        vkEnumeratePhysicalDevices(
            instance.vkInstance(),
            &count,
            physicalDevices.data()),
        std::nullopt,
        "Failed to enumerate Vulkan physical devices.");
  }

  DEFINE_AND_LOAD_INSTANCE_FUNC_OR_RETURN_VALUE(
      vkGetPhysicalDeviceProperties,
      instance,
      std::nullopt);

  DEFINE_AND_LOAD_INSTANCE_FUNC(vkGetPhysicalDeviceSurfaceFormatsKHR, instance);
  DEFINE_AND_LOAD_INSTANCE_FUNC(
      vkGetPhysicalDeviceSurfacePresentModesKHR,
      instance);

  if (optionalSurfaceForValidation != VK_NULL_HANDLE)
  {
    CONFIRM_OR_RETURN_VALUE_MSG(
        vkGetPhysicalDeviceSurfaceFormatsKHR != nullptr,
        std::nullopt,
        "Failed to load Vulkan function 'vkGetPhysicalDeviceSurfaceFormatsKHR'");

    CONFIRM_OR_RETURN_VALUE_MSG(
        vkGetPhysicalDeviceSurfacePresentModesKHR != nullptr,
        std::nullopt,
        "Failed to load Vulkan function 'vkGetPhysicalDeviceSurfacePresentModesKHR'");
  }

  auto IsSurfaceSupported = [&](VkPhysicalDevice device) {
    uint32_t surfaceFormatCount = 0;

    // This lambda should only be called with an optional surface.
    assert(optionalSurfaceForValidation != VK_NULL_HANDLE);
    assert(vkGetPhysicalDeviceSurfaceFormatsKHR != nullptr);
    assert(vkGetPhysicalDeviceSurfacePresentModesKHR != nullptr);

    vkGetPhysicalDeviceSurfaceFormatsKHR(
        device,
        optionalSurfaceForValidation,
        &surfaceFormatCount,
        nullptr);
    uint32_t presentModeCount = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(
        device,
        optionalSurfaceForValidation,
        &presentModeCount,
        nullptr);

    // We don't care *what* formats/modes are returned, we just need to
    // know that there would be any that are supported.
    return surfaceFormatCount > 0 && presentModeCount > 0;
  };

  if (nameFilter != nullptr)
  {
    // Find a device containing the given filter
    FindDeviceResult matchResult = {
        .physicalDevice = VK_NULL_HANDLE,
    };
    std::vector<std::string> matchedDeviceNames;
    for (const auto& device : physicalDevices)
    {
      if (optionalSurfaceForValidation != VK_NULL_HANDLE &&
          !IsSurfaceSupported(device))
      {
        // This device does not support the surface we want to
        // present with.
        continue;
      }

      VkPhysicalDeviceProperties props{};
      vkGetPhysicalDeviceProperties(device, &props);

      if (props.apiVersion < minimumSupportedAPIVersion)
      {
        // This device is below our minimum supported API version
        continue;
      }

      if (strstr(props.deviceName, nameFilter) != nullptr)
      {
        matchResult = {
            .physicalDevice = device,
            .deviceName = props.deviceName,
            .deviceType = props.deviceType,
            .deviceAPIVersion = props.apiVersion,
            .driverVersion = unpackDriverVersion(props),
        };
        matchedDeviceNames.push_back(std::string{props.deviceName});
      }
    }

    if (matchedDeviceNames.size() > 1)
    {
      LOG_ERROR_LINE(
          "Cannot create device: Too many GPU matches for "
          "filter '%s':",
          nameFilter);
      for (auto& matchName : matchedDeviceNames)
      {
        LOG_ERROR_LINE("    '%s'", matchName.c_str());
      }
      LOG_ERROR_LINE("Please update the RIVE_GPU environment variable.");
      return std::nullopt;
    }

    if (matchResult.physicalDevice != VK_NULL_HANDLE)
    {
      return matchResult;
    }

    LOG_ERROR_LINE(
        "Cannot create device: No GPU matches for filter '%s'.\nPlease "
        "update the RIVE_GPU environment variable.",
        nameFilter);
    return std::nullopt;
  }
  else
  {
    // Without a nameFilter we are going to search for any device, but do a
    // first pass looking for the desired type of devices only.
    for (auto onlyAcceptDesiredType : {true, false})
    {
      for (const auto& device : physicalDevices)
      {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(device, &props);

        if (props.apiVersion < minimumSupportedAPIVersion)
        {
          // This device is below our minimum supported API version
          continue;
        }

        if (optionalSurfaceForValidation != VK_NULL_HANDLE &&
            !IsSurfaceSupported(device))
        {
          // This device does not support the surface we want to
          // present with.
          continue;
        }

        if (!onlyAcceptDesiredType || props.deviceType == desiredDeviceType)
        {
          return FindDeviceResult{
              .physicalDevice = device,
              .deviceName = props.deviceName,
              .deviceType = props.deviceType,
              .deviceAPIVersion = props.apiVersion,
              .driverVersion = unpackDriverVersion(props),
          };
        }
      }
    }

    LOG_ERROR_LINE("Cannot create device: no supported GPU devices detected.");
    return std::nullopt;
  }
}

std::optional<VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT>
VulkanDevice::tryEnableRasterOrderFeatures(
    VulkanInstance& instance,
    const std::vector<VkExtensionProperties>& supportedExtensions,
    std::vector<const char*>& extensions)
{
  // Attempt to enable rasterization order attachment access, both by its
  // standard name and by the AMD-specific name
  for (auto* ext :
       {VK_EXT_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_EXTENSION_NAME,
        "VK_AMD_rasterization_order_attachment_access"})
  {
    if (addExtensionIfSupported(ext, supportedExtensions, extensions))
    {
      constexpr static VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT
          requestedRasterOrderFeatures = {
              .sType =
                  VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT,
              .rasterizationOrderColorAttachmentAccess = VK_TRUE,
          };

      auto testedRasterOrderFeatures = requestedRasterOrderFeatures;

      // Test to see if this is supported
      VkPhysicalDeviceFeatures2 features = {
          .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
          .pNext = &testedRasterOrderFeatures,
      };

      if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
          testedRasterOrderFeatures.rasterizationOrderColorAttachmentAccess)
      {
        // The query came back with the requested flag set so return the
        // feature set we want, it's supported!
        m_riveVulkanFeatures.rasterizationOrderColorAttachmentAccess = true;
        return requestedRasterOrderFeatures;
      }
      break;
    }
  }

  return std::nullopt;
}

std::optional<VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT> VulkanDevice::
    tryEnableInterlockFeatures(
        VulkanInstance& instance,
        const std::vector<VkExtensionProperties>& supportedExtensions,
        std::vector<const char*>& extensions)
{
  if (addExtensionIfSupported(
          VK_EXT_FRAGMENT_SHADER_INTERLOCK_EXTENSION_NAME,
          supportedExtensions,
          extensions))
  {
    constexpr static VkPhysicalDeviceFragmentShaderInterlockFeaturesEXT
        requestedInterlockFeatures = {
            .sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_INTERLOCK_FEATURES_EXT,
            .fragmentShaderPixelInterlock = VK_TRUE,
        };

    auto testedInterlockFeatures = requestedInterlockFeatures;

    // Test to see if this is supported
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &testedInterlockFeatures,
    };

    if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
        testedInterlockFeatures.fragmentShaderPixelInterlock)
    {
      // The query came back with the requested flag set so return the
      // feature set we want, it's supported!
      m_riveVulkanFeatures.fragmentShaderPixelInterlock = true;
      return requestedInterlockFeatures;
    }
  }

  return std::nullopt;
}

std::optional<VkPhysicalDeviceColorWriteEnableFeaturesEXT> VulkanDevice::
    tryEnableColorWriteEnableFeatures(
        VulkanInstance& instance,
        const std::vector<VkExtensionProperties>& supportedExtensions,
        std::vector<const char*>& extensions)
{
  if (addExtensionIfSupported(
          VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME,
          supportedExtensions,
          extensions))
  {
    constexpr static VkPhysicalDeviceColorWriteEnableFeaturesEXT
        requestedColorWriteEnableFeatures = {
            .sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT,
            .colorWriteEnable = VK_TRUE,
        };

    auto testedColorWriteEnableFeatures = requestedColorWriteEnableFeatures;

    // Test to see if this is supported
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &testedColorWriteEnableFeatures,
    };

    if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
        testedColorWriteEnableFeatures.colorWriteEnable)
    {
      // The query came back with the requested flag set so return the
      // feature set we want, it's supported!
      m_riveVulkanFeatures.colorWriteEnable = true;
      return requestedColorWriteEnableFeatures;
    }
  }

  return std::nullopt;
}

std::optional<VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT>
VulkanDevice::tryEnableListRestartFeatures(
    VulkanInstance& instance,
    const std::vector<VkExtensionProperties>& supportedExtensions,
    std::vector<const char*>& extensions)
{
  if (addExtensionIfSupported(
          VK_EXT_PRIMITIVE_TOPOLOGY_LIST_RESTART_EXTENSION_NAME,
          supportedExtensions,
          extensions))
  {
    constexpr static VkPhysicalDevicePrimitiveTopologyListRestartFeaturesEXT
        requestedListRestartFeatures = {
            .sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIMITIVE_TOPOLOGY_LIST_RESTART_FEATURES_EXT,
            .primitiveTopologyListRestart = VK_TRUE,
        };

    auto testedListRestartFeatures = requestedListRestartFeatures;

    // Test to see if this is supported
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &testedListRestartFeatures,
    };

    if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
        testedListRestartFeatures.primitiveTopologyListRestart)
    {
      m_riveVulkanFeatures.primitiveTopologyListRestart = true;
      return requestedListRestartFeatures;
    }
  }

  return std::nullopt;
}

std::optional<VkPhysicalDeviceMultiviewFeatures> VulkanDevice::
    tryEnableMultiviewFeatures(VulkanInstance& instance)
{
  // Core from 1.1, which is as far back as we take it.
  if (m_riveVulkanFeatures.apiVersion >= VK_API_VERSION_1_1)
  {
    constexpr static VkPhysicalDeviceMultiviewFeatures
        requestedMultiviewFeatures = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES,
            .multiview = VK_TRUE,
        };

    auto testedMultiviewFeatures = requestedMultiviewFeatures;
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &testedMultiviewFeatures,
    };

    if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
        testedMultiviewFeatures.multiview)
    {
      m_riveVulkanFeatures.multiview = true;
      return requestedMultiviewFeatures;
    }
  }

  return std::nullopt;
}

std::optional<VkPhysicalDeviceFragmentDensityMapFeaturesEXT> VulkanDevice::
    tryEnableFragmentDensityMapFeatures(
        VulkanInstance& instance,
        const std::vector<VkExtensionProperties>& supportedExtensions,
        std::vector<const char*>& extensions)
{
  if (addExtensionIfSupported(
          VK_EXT_FRAGMENT_DENSITY_MAP_EXTENSION_NAME,
          supportedExtensions,
          extensions))
  {
    // Without nonSubsampledImages every attachment would need the subsampled
    // flag, which the textures scripts make do not have.
    constexpr static VkPhysicalDeviceFragmentDensityMapFeaturesEXT
        requestedDensityMapFeatures = {
            .sType =
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_DENSITY_MAP_FEATURES_EXT,
            .fragmentDensityMap = VK_TRUE,
            .fragmentDensityMapNonSubsampledImages = VK_TRUE,
        };

    auto testedDensityMapFeatures = requestedDensityMapFeatures;
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &testedDensityMapFeatures,
    };

    if (instance.tryGetPhysicalDeviceFeatures2(m_physicalDevice, &features) &&
        testedDensityMapFeatures.fragmentDensityMap &&
        testedDensityMapFeatures.fragmentDensityMapNonSubsampledImages)
    {
      m_riveVulkanFeatures.fragmentDensityMap = true;
      return requestedDensityMapFeatures;
    }
  }

  return std::nullopt;
}

bool VulkanDevice::addExtensionIfSupported(
    const char* name,
    const std::vector<VkExtensionProperties>& supportedExtensions,
    std::vector<const char*>& extensions)
{
  for (const auto& ext : supportedExtensions)
  {
    if (strcmp(ext.extensionName, name) == 0)
    {
      extensions.push_back(name);
      return true;
    }
  }

  return false;
}

std::vector<VkSurfaceFormatKHR> VulkanDevice::getSurfaceFormats(
    VkSurfaceKHR surface)
{
  if (m_vkGetPhysicalDeviceSurfaceFormatsKHR == nullptr)
  {
    LOG_ERROR_LINE(
        "Could not load Vulkan function 'vkGetPhysicalDeviceSurfaceFormatsKHR', cannot test surface formats.");
    return {};
  }

  std::vector<VkSurfaceFormatKHR> formats;
  uint32_t count;
  VK_CONFIRM_OR_RETURN_VALUE_MSG(
      m_vkGetPhysicalDeviceSurfaceFormatsKHR(
          m_physicalDevice,
          surface,
          &count,
          nullptr),
      std::vector<VkSurfaceFormatKHR>{},
      "Could not query Vulkan physical device surface format count");
  formats.resize(count);
  VK_CONFIRM_OR_RETURN_VALUE_MSG(
      m_vkGetPhysicalDeviceSurfaceFormatsKHR(
          m_physicalDevice,
          surface,
          &count,
          formats.data()),
      std::vector<VkSurfaceFormatKHR>{},
      "Could not get Vulkan physical device surface formats");
  return formats;
}

std::vector<VkPresentModeKHR> VulkanDevice::getSurfacePresentModes(
    VkSurfaceKHR surface)
{
  if (m_vkGetPhysicalDeviceSurfacePresentModesKHR == nullptr)
  {
    LOG_ERROR_LINE(
        "Could not load Vulkan function 'vkGetPhysicalDeviceSurfacePresentModesKHR', cannot get surface present modes.");
    return {};
  }

  std::vector<VkPresentModeKHR> modes;
  uint32_t count;
  VK_CONFIRM_OR_RETURN_VALUE_MSG(
      m_vkGetPhysicalDeviceSurfacePresentModesKHR(
          m_physicalDevice,
          surface,
          &count,
          nullptr),
      std::vector<VkPresentModeKHR>{},
      "Could not query Vulkan physical device present mode count");
  modes.resize(count);
  VK_CONFIRM_OR_RETURN_VALUE_MSG(
      m_vkGetPhysicalDeviceSurfacePresentModesKHR(
          m_physicalDevice,
          surface,
          &count,
          modes.data()),
      std::vector<VkPresentModeKHR>{},
      "Could not get Vulkan physical device presentation modes");
  return modes;
}

void VulkanDevice::waitUntilIdle() const { m_vkDeviceWaitIdle(m_device); }

} // namespace rive_vkb
