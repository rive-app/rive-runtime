/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/ore/ore_context.hpp"

#include <algorithm>
#include <cstdio>

namespace rive::ore
{

std::string Context::gpuPassLabel(const RenderPassDesc& desc)
{
  if (desc.label != nullptr && desc.label[0] != '\0')
  {
    return desc.label;
  }
  char shape[96];
  if (desc.colorCount > 0 && desc.colorAttachments[0].view != nullptr)
  {
    TextureView* view = desc.colorAttachments[0].view;
    snprintf(
        shape,
        sizeof(shape),
        "%ux%u fmt%u x%u ms%u%s",
        view->width(),
        view->height(),
        static_cast<unsigned>(view->texture()->format()),
        desc.colorCount,
        view->texture()->sampleCount(),
        desc.depthStencil.view != nullptr ? " +depth" : "");
  }
  else if (desc.depthStencil.view != nullptr)
  {
    snprintf(
        shape,
        sizeof(shape),
        "depth %ux%u",
        desc.depthStencil.view->width(),
        desc.depthStencil.view->height());
  }
  else
  {
    return "empty";
  }
  return shape;
}

void Context::publishGpuPassTimings(
    const std::vector<GpuPassTiming>& rows,
    uint64_t tag)
{
  if (m_gpuPassTimingSink)
  {
    m_gpuPassTimingSink(tag, rows);
    return;
  }
  for (const GpuPassTiming& row : rows)
  {
    m_gpuProfileTotals[row.label] += row.milliseconds;
  }
  if (++m_gpuProfileFrames < kGpuProfileReportFrames)
  {
    return;
  }
  std::vector<GpuPassTiming> report;
  report.reserve(m_gpuProfileTotals.size());
  for (const auto& [label, ms] : m_gpuProfileTotals)
  {
    report.push_back({label, ms / m_gpuProfileFrames});
  }
  std::sort(report.begin(), report.end(), [](const auto& a, const auto& b) {
    return a.milliseconds > b.milliseconds;
  });
  for (const GpuPassTiming& row : report)
  {
    printf("[ore gpu] %8.3f ms  %s\n", row.milliseconds, row.label.c_str());
  }
  m_gpuProfileTotals.clear();
  m_gpuProfileFrames = 0;
}

static bool heldOnlyHere(const rcp<Texture>& texture)
{
  return texture->unique();
}

void Context::zeroNewTextures()
{
  for (const rcp<Texture>& texture : m_newTextures)
  {
    if (!heldOnlyHere(texture))
      texture->zeroUnfilled();
  }
  m_newTextures.clear();
}

void Context::zeroForCopy(
    const TextureCopySide& source,
    const TextureCopySide* destination,
    const TextureCopySize& size)
{
  source.texture->zeroUnfilled();
  if (destination == nullptr)
    return;
  Texture* to = destination->texture;
  TextureDataDesc filled;
  filled.mipLevel = destination->mipLevel;
  filled.x = destination->x;
  filled.y = destination->y;
  filled.z = destination->z;
  filled.width = size.width;
  filled.height = size.height;
  filled.depth = size.depthOrArrayLayers;
  const uint32_t layers = to->type() == TextureType::texture3D
                              ? 1
                              : size.depthOrArrayLayers;
  for (uint32_t i = 0; i < layers; ++i)
  {
    filled.layer = destination->z + i;
    to->zeroAround(filled);
  }
}

static void markFilled(TextureView* view)
{
  view->texture()->markFilled(view->baseMipLevel(), view->baseLayer());
}

void Context::zeroNewTextures(const RenderPassDesc& desc, bool whole)
{
  if (m_newTextures.empty())
    return;
  const DepthStencilAttachment& depth = desc.depthStencil;
  for (uint32_t i = 0; whole && i < desc.colorCount; ++i)
  {
    const ColorAttachment& color = desc.colorAttachments[i];
    if (color.view != nullptr && color.loadOp == LoadOp::clear)
      markFilled(color.view);
  }
  if (whole && depth.view != nullptr && depth.depthLoadOp == LoadOp::clear)
  {
    const TextureFormat format = depth.view->texture()->format();
    if (depth.stencilLoadOp == LoadOp::clear ||
        (textureFormatIsDepthStencil(format) &&
         !textureFormatHasStencil(format)))
    {
      markFilled(depth.view);
    }
  }
  zeroNewTextures();
}

void Context::dropUnheldNewTextures()
{
  m_newTextures.erase(
      std::remove_if(m_newTextures.begin(), m_newTextures.end(), heldOnlyHere),
      m_newTextures.end());
}

} // namespace rive::ore
