/*
 * Copyright 2026 Rive
 */

// Checks DepthFormatProbe against depth formats whose precision is known. Runs
// on Dawn's D3D12 backend, where a device toggle picks whether
// Depth24PlusStencil8 is 24-bit unorm or 32-bit float. (On Vulkan, Dawn ignores
// that choice when the driver lacks D24S8.)

#include <catch.hpp>

#if defined(RIVE_DAWN) && defined(_WIN32)

#include "webgpu/depth_format_probe.hpp"

#include <dawn/native/D3DBackend.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <chrono>
#include <cstdio>

using namespace rive::gpu;

namespace
{
struct D3D12Device
{
  wgpu::Instance instance;
  wgpu::Device device;
};

void onAdapter(
    WGPURequestAdapterStatus status,
    WGPUAdapter adapter,
    WGPUStringView message,
    void* userdata1,
    void*)
{
  if (status == WGPURequestAdapterStatus_Success)
    *static_cast<WGPUAdapter*>(userdata1) = adapter;
  else
    fprintf(
        stderr,
        "RequestAdapter failed: %.*s\n",
        static_cast<int>(message.length),
        message.data);
}

void onDevice(
    WGPURequestDeviceStatus status,
    WGPUDevice device,
    WGPUStringView message,
    void* userdata1,
    void*)
{
  if (status == WGPURequestDeviceStatus_Success)
    *static_cast<WGPUDevice*>(userdata1) = device;
  else
    fprintf(
        stderr,
        "RequestDevice failed: %.*s\n",
        static_cast<int>(message.length),
        message.data);
}

bool await(const wgpu::Instance& instance, WGPUFuture future)
{
  WGPUFutureWaitInfo wait = {future};
  return wgpuInstanceWaitAny(instance.Get(), 1, &wait, UINT64_MAX) ==
         WGPUWaitStatus_Success;
}

// Returns a null device if Dawn can't make a D3D12 WARP device.
D3D12Device makeD3D12Device(bool packedDepth24UnormStencil8)
{
  D3D12Device result;
  constexpr auto timedWaitAny = WGPUInstanceFeatureName_TimedWaitAny;
  WGPUInstanceDescriptor instanceDesc = {
      .requiredFeatureCount = 1,
      .requiredFeatures = &timedWaitAny,
  };
  result.instance = wgpu::Instance::Acquire(wgpuCreateInstance(&instanceDesc));
  if (!result.instance)
    return result;

  // Always use D3D12's software adapter (WARP), so every machine, GPU-less CI
  // included, runs the same driver. (Dawn's forceFallbackAdapter doesn't
  // select WARP on D3D12, so request it by LUID.)
  Microsoft::WRL::ComPtr<IDXGIFactory4> dxgiFactory;
  Microsoft::WRL::ComPtr<IDXGIAdapter1> warpAdapter;
  DXGI_ADAPTER_DESC1 warpDesc;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&dxgiFactory))) ||
      FAILED(dxgiFactory->EnumWarpAdapter(IID_PPV_ARGS(&warpAdapter))) ||
      FAILED(warpAdapter->GetDesc1(&warpDesc)))
  {
    return result;
  }
  dawn::native::d3d::RequestAdapterOptionsLUID warpLUID;
  warpLUID.adapterLUID = warpDesc.AdapterLuid;
  WGPURequestAdapterOptions adapterOptions = {
      .nextInChain = reinterpret_cast<WGPUChainedStruct*>(&warpLUID),
      .backendType = WGPUBackendType_D3D12,
  };
  WGPUAdapter adapter = nullptr;
  await(
      result.instance,
      wgpuInstanceRequestAdapter(
          result.instance.Get(),
          &adapterOptions,
          {
              .mode = WGPUCallbackMode_WaitAnyOnly,
              .callback = onAdapter,
              .userdata1 = &adapter,
          }));
  if (adapter == nullptr)
    return result;
  wgpu::Adapter adapterRef = wgpu::Adapter::Acquire(adapter);

  // Off: Depth24PlusStencil8 is DXGI_FORMAT_D32_FLOAT_S8X24_UINT.
  // On: it's DXGI_FORMAT_D24_UNORM_S8_UINT, which every D3D12 device supports.
  const char* toggle = "use_packed_depth24_unorm_stencil8_format";
  WGPUDawnTogglesDescriptor toggles = {
      .chain = {.sType = WGPUSType_DawnTogglesDescriptor},
  };
  if (packedDepth24UnormStencil8)
  {
    toggles.enabledToggleCount = 1;
    toggles.enabledToggles = &toggle;
  }
  else
  {
    toggles.disabledToggleCount = 1;
    toggles.disabledToggles = &toggle;
  }
  WGPUDeviceDescriptor deviceDesc = {
      .nextInChain = &toggles.chain,
  };
  WGPUDevice device = nullptr;
  if (await(
          result.instance,
          wgpuAdapterRequestDevice(
              adapterRef.Get(),
              &deviceDesc,
              {
                  .mode = WGPUCallbackMode_WaitAnyOnly,
                  .callback = onDevice,
                  .userdata1 = &device,
              })))
  {
    result.device = wgpu::Device::Acquire(device);
  }
  return result;
}

// Runs a probe on 'format' and returns whether it detected float32.
bool probeIsFloat32(const D3D12Device& d3d12, wgpu::TextureFormat format)
{
  DepthFormatProbe probe(d3d12.device, d3d12.device.GetQueue(), format);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!probe.isComplete() && std::chrono::steady_clock::now() < deadline)
    d3d12.instance.ProcessEvents();
  REQUIRE(probe.isComplete());
  return probe.depthBufferIsFloat32();
}
} // namespace

TEST_CASE(
    "DepthFormatProbe detects float32 and unorm depth",
    "[depth_format_probe]")
{
  D3D12Device d3d12 = makeD3D12Device(/*packedDepth24UnormStencil8=*/false);
  // D3D12 WARP ships with Windows, so every machine has it.
  REQUIRE(d3d12.device);
  CHECK(probeIsFloat32(d3d12, wgpu::TextureFormat::Depth32Float));
  CHECK(!probeIsFloat32(d3d12, wgpu::TextureFormat::Depth16Unorm));
  CHECK(probeIsFloat32(d3d12, wgpu::TextureFormat::Depth24PlusStencil8));
}

TEST_CASE(
    "DepthFormatProbe detects a 24-bit Depth24PlusStencil8",
    "[depth_format_probe]")
{
  D3D12Device d3d12 = makeD3D12Device(/*packedDepth24UnormStencil8=*/true);
  // D3D12 WARP ships with Windows, so every machine has it.
  REQUIRE(d3d12.device);
  CHECK(!probeIsFloat32(d3d12, wgpu::TextureFormat::Depth24PlusStencil8));
}

#endif
