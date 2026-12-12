#include "rive/assets/image_asset.hpp"
#include "rive/artboard.hpp"
#include "rive/factory.hpp"
#include "rive/assets/file_asset_referencer.hpp"

using namespace rive;

ImageAsset::~ImageAsset()
{
#ifdef RIVE_ASYNC_IMAGE_DECODE
  if (m_RenderImage != nullptr)
  {
    m_RenderImage->removeDelegate(this);
  }
#endif
}

#ifdef RIVE_ASYNC_IMAGE_DECODE
void ImageAsset::decodedAsync()
{
  forEachFileAssetReferencer(
      [](FileAssetReferencer* ref) { ref->assetUpdated(); });
}
#endif

bool ImageAsset::decode(SimpleArray<uint8_t>& data, Factory* factory)
{
#ifdef TESTING
  decodedByteSize = data.size();
#endif
  renderImage(factory->decodeImage(data));
  return m_RenderImage != nullptr;
}

void ImageAsset::renderImage(rcp<RenderImage> renderImage)
{
#ifdef RIVE_ASYNC_IMAGE_DECODE
  if (m_RenderImage != nullptr)
  {
    m_RenderImage->removeDelegate(this);
  }
  if (renderImage != nullptr)
  {
    renderImage->addDelegate(this);
  }
#endif
  m_RenderImage = std::move(renderImage);
  forEachFileAssetReferencer(
      [](FileAssetReferencer* ref) { ref->assetUpdated(); });
}

std::string ImageAsset::fileExtension() const { return "png"; }
