#pragma once

#include "rive/renderer/ore/ore_types.hpp"

#include <cstdint>
#include <string>

// Guard messages shared by the Luau binding and the wasm host, so a script
// author reads the same cause on either lane.
namespace rive::ore
{
class Buffer;
class Context;
struct PipelineDesc;
struct RenderPassDesc;
struct SamplerDesc;
enum class TextureFormat : uint8_t;

constexpr char
    kGuardSetPipelineBeforeDraw[] = "setPipeline must be called before draw";
constexpr char kGuardDynamicOffsetCountFormat
    [] = "setBindGroup: dynamicOffsets count %u exceeds maximum of %u";
constexpr char
    kGuardHeldIndexWrite[] = "an open pass already drew from this index "
                             "buffer, and the write would take one of its "
                             "draws past a vertex buffer";
constexpr char kGuardVertexSlotRangeFormat
    [] = "setVertexBuffer: slot must be 0-%u (got %u)";
constexpr char kGuardVertexLayoutCountFormat
    [] = "GPUPipeline.new: vertexLayout count %u exceeds maximum of %u";
constexpr char kGuardBaseVertexFormat
    [] = "%s: baseVertex=%d requires the drawBaseInstance feature, which the "
         "active backend does not support";
constexpr char kGuardFirstInstanceFormat[] =
    "%s: firstInstance=%u requires the drawBaseInstance feature, which the "
    "active backend does not support";

// Checks both lanes run on what a script hands the device; each returns false
// with the message in outError.

// A power of two, and 1, 4 or the device's maximum once its features are known.
bool validateSampleCount(
    const Context* context,
    uint32_t sampleCount,
    std::string* outError);

// An integer format takes one sample. Once the device's features are known it
// needs integerTextures, BC formats need bc, and a float format made a render
// target needs colorBufferHalfFloat for 16 bits, colorBufferFloat for 32 and
// colorBufferPackedFloat for r11g11b10float.
bool validateTextureFormat(
    const Context* context,
    TextureFormat format,
    bool renderTarget,
    uint32_t sampleCount,
    std::string* outError);

// A draw's layouts give its vertex and fragment stages no more storage
// buffers and storage textures than a known device binds in them.
bool validateDrawStageStorage(
    const Context* context,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError);

// A pipeline's layouts hold a storage texture only as a bake declares one,
// and only on a device not known to lack storageTextures.
bool validateStorageTextureLayouts(
    const Context* context,
    BindGroupLayout* const* layouts,
    uint32_t layoutCount,
    std::string* outError);

// WebGPU's rules for a texture whatever the device. A cube has square faces,
// a 3D texture neither a compressed nor a depth format, a texture from one
// mip level to as many as its size has, and a render target a format WebGPU
// renders to. A multisampled texture is 2D, or a 2D array where the device
// has multisampledArrays, a render target, of one mip level and of a
// format WebGPU multisamples. No side is zero, and an array has at most
// WebGPU's default count of layers.
bool validateTextureDesc(
    const TextureDesc& desc,
    std::string* outError,
    const Context* context = nullptr);
inline constexpr uint32_t kMaxTextureArrayLayers = 256;

// No side is past what the device reports for the texture's kind. Passes
// where the device is not known yet.
bool validateTextureSize(
    const Context* context,
    const TextureDesc& desc,
    std::string* outError);

// WebGPU's rules for a pass's color attachments. Each renders into a texture
// made with renderTarget, a view of a 3D texture names the depthSlice it
// renders into and no other view does, a resolve target is not 3D and takes a
// multisampled view, and no two attachments render into the same layer or
// slice of a texture's mip level.
bool validateColorAttachments(
    const Context* context,
    const RenderPassDesc& desc,
    std::string* outError);

// What a pass says of a color attachment whose view is of a 3D texture or not
// and that names a depthSlice or not, null when the two agree.
const char* depthSliceMismatch(bool volume, bool sliced);

// A texture made with storageBinding has a format every WebGPU device stores
// to and one sample, and needs storageTextures once the device's features are
// known.
bool validateStorageTexture(
    const Context* context,
    TextureFormat format,
    uint32_t sampleCount,
    std::string* outError);

// Once the device's features are known, a color target of an integer format
// needs integerTextures, a write mask unlike the first target's needs
// perTargetWriteMask, and blending unlike the first target's needs
// perTargetBlend.
bool validateColorTargetFeatures(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError);

// Replay refuses with these too, for a recording that met its device late.
inline constexpr char
    kNoMultiview[] = "multiview requires the multiview feature, which the "
                     "active backend does not support";
inline constexpr char
    kNoMultisampledArrays[] = "GPUTexture.new: a multisampled 2D array "
                              "requires the multisampledArrays feature, which "
                              "the active backend does not support";

inline constexpr char
    kNoShaderStorageTextures[] = "the shader declares a storage texture, which "
                                 "requires the storageTextures feature, and "
                                 "storageTextureRead to load from one";

// Multiview needs a device that has it, and draws kMultiviewViews. A pass's
// attachments are then array views of that many layers.
bool validateMultiview(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError);
bool validateMultiview(
    const Context* context,
    const RenderPassDesc& desc,
    std::string* outError);

// unclippedDepth needs a device that has depthClipControl.
bool validateUnclippedDepth(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError);

// Every check a host runs on a texture or a draw pipeline before it makes
// one. Replay runs them again, as a recording may meet its device late.
bool validateScriptTexture(
    const Context* context,
    const TextureDesc& desc,
    std::string* outError);
bool validateScriptPipeline(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError);

// A draw named `call` takes a baseVertex or a firstInstance only on a device
// not known to lack drawBaseInstance.
bool validateDrawBase(
    const Context* context,
    const char* call,
    int32_t baseVertex,
    uint32_t firstInstance,
    std::string* outError);

// An ordered LOD range and a power of two anisotropy up to 16, which needs
// anisotropic filtering once the device's features are known.
bool validateSamplerDesc(
    const Context* context,
    const SamplerDesc& desc,
    std::string* outError);

// Vertex buffers within the slot table and attribute slots within the
// device's count, or the portable default before it is known; a module
// leaves the slots to its host.
bool validateVertexLayout(
    const Context* context,
    const PipelineDesc& desc,
    std::string* outError);

// A buffer a pass draws from was made with `usage`, and `offset` is inside
// it on a multiple of `alignment`.
bool validateGeometryBuffer(
    const Buffer* buffer,
    BufferUsage usage,
    uint32_t offset,
    uint32_t alignment,
    std::string* outError);
} // namespace rive::ore
