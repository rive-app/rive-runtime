/*
 * Copyright 2025 Rive
 */

#pragma once

#include <vulkan/vulkan.h>
#include <vector>

#include "rive/renderer/vulkan/vulkan_context.hpp"
#include "rive_vk_bootstrap/vulkan_frame_synchronizer.hpp"

namespace rive_vkb
{
class VulkanDevice;
class VulkanInstance;

class VulkanSwapchain final : public VulkanFrameSynchronizer
{
  using Super = VulkanFrameSynchronizer;

public:
  struct Options
  {
    // Span of desired formats, ordered by preference.
    std::vector<VkSurfaceFormatKHR> formatPreferences;
    std::vector<VkPresentModeKHR> presentModePreferences;

    VkImageUsageFlags imageUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    uint64_t initialFrameNumber = 0;
    uint32_t preferredImageCount = 2;
    // The size where the surface leaves it to the swapchain, as Wayland does.
    VkExtent2D extentIfSurfaceHasNone = {};

    // If true, use the first entry of formatPreferences without querying the
    // surface's supported formats, and ignore the rest. Only set this when the
    // platform guarantees that every surface supports that format.
    bool assumeFirstSurfaceFormatIsValid = false;
  };

  static std::unique_ptr<VulkanSwapchain> Create(
      VulkanInstance&,
      VulkanDevice&,
      rive::rcp<rive::gpu::VulkanContext>,
      VkSurfaceKHR,
      const Options&);
  ~VulkanSwapchain() override;

  VulkanSwapchain(const VulkanSwapchain&) = delete;
  VulkanSwapchain& operator=(const VulkanSwapchain&) = delete;

  VkImage currentVkImage() const { return current().image; }
  VkImageView currentVkImageView() const { return current().view; }
  rive::gpu::vkutil::ImageAccess currentLastAccess() const
  {
    return current().lastAccess;
  }

  VkImage vkImage() const final { return current().image; }
  VkImageView vkImageView() const final { return current().view; }
  rive::gpu::vkutil::ImageAccess lastAccess() const final
  {
    return current().lastAccess;
  }

  VkFormat imageFormat() const final { return m_imageFormat; }
  VkImageUsageFlags imageUsageFlags() const final { return m_imageUsageFlags; }

  bool isFrameStarted() const;
  [[nodiscard]] VkResult beginFrame();

  // Queue a copy of the swapchain image for this frame with optional bounds.
  // Must be done before endFrame.
  void queueImageCopy(
      rive::gpu::vkutil::ImageAccess* inOutLastAccess,
      rive::IAABB optPixelReadBounds = {});

  using Super::queueImageCopy;

  [[nodiscard]] VkResult endFrame(const rive::gpu::vkutil::ImageAccess&);

  uint32_t width() const final { return m_width; }
  uint32_t height() const final { return m_height; }

private:
  VulkanSwapchain(
      VulkanInstance&,
      VulkanDevice&,
      rive::rcp<rive::gpu::VulkanContext>&&,
      VkSurfaceKHR,
      const Options&,
      bool* successOut);

  struct SwapchainImage
  {
    VkImage image;
    VkImageView view;
    rive::gpu::vkutil::ImageAccess lastAccess;
    VkSemaphore frameSemaphore;
  };

  SwapchainImage& current()
  {
    return m_swapchainImages.at(m_currentImageIndex);
  }

  const SwapchainImage& current() const
  {
    return m_swapchainImages.at(m_currentImageIndex);
  }

  std::optional<VkSurfaceFormatKHR> tryFindBestFormat(
      VulkanDevice& device,
      VkSurfaceKHR surface,
      const std::vector<VkSurfaceFormatKHR>& preferences);

  std::optional<VkPresentModeKHR> tryFindBestPresentMode(
      VulkanDevice& device,
      VkSurfaceKHR surface,
      const std::vector<VkPresentModeKHR>& presentModePreferences);

  VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;

  VkFormat m_imageFormat = VK_FORMAT_UNDEFINED;
  VkImageUsageFlags m_imageUsageFlags = 0;
  uint32_t m_width = 0;
  uint32_t m_height = 0;

  uint32_t m_currentImageIndex = std::numeric_limits<uint32_t>::max();

  std::vector<SwapchainImage> m_swapchainImages;

  // These are all the commands the swapchain needs to do its work - this
  // macro is also used to load them in the .cpp
#define RIVE_VK_SWAPCHAIN_INSTANCE_COMMANDS(F)                                 \
  F(vkAcquireNextImageKHR)                                                     \
  F(vkDestroySwapchainKHR)                                                     \
  F(vkDestroyImageView)                                                        \
  F(vkDeviceWaitIdle)                                                          \
  F(vkQueuePresentKHR)

#define DECLARE_VULKAN_COMMAND(name) PFN_##name m_##name = nullptr;
  RIVE_VK_SWAPCHAIN_INSTANCE_COMMANDS(DECLARE_VULKAN_COMMAND)
#undef DECLARE_VULKAN_COMMAND
};
} // namespace rive_vkb
