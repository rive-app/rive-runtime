/*
 * Copyright 2025 Rive
 */

#include "rive/renderer/ore/ore_shader_module.hpp"
#include "ore_shader_module_d3d11.hpp"
#include "../ore_d3d_compile.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
namespace rive::ore
{

void rive::ore::ShaderModuleD3D11::ensureD3DShaders(
    ID3D11Device* device,
    D3D11ShaderCache& cache,
    std::string* outError)
{
  std::call_once(m_d3dInitFlag, [&]() {
    ensureD3DShadersImpl(device, cache, outError);
  });
}

void ShaderModuleD3D11::ensureD3DShadersImpl(
    ID3D11Device* device,
    D3D11ShaderCache& cache,
    std::string* outError)
{
  if (m_hlslSource.empty())
    return;

  // Normalize line endings (SPIRV-Cross outputs \r\n on Windows).
  m_hlslSource.erase(
      std::remove(m_hlslSource.begin(), m_hlslSource.end(), '\r'),
      m_hlslSource.end());

  const char* target = oreD3DShaderProfile(m_stage);
  const char* entry = m_hlslEntryPoint.empty() ? "main"
                                               : m_hlslEntryPoint.c_str();

  // Identical source compiles to identical bytecode on one device, so a module
  // whose source the context already compiled reuses that result instead of
  // paying D3DCompile again.
  const std::string cacheKey = oreD3DShaderCacheKey(
      target,
      entry,
      m_hlslSource);
  D3D11CompiledShader cached;
  if (cache.lookup(cacheKey, &cached))
  {
    m_bytecode = std::move(cached.bytecode);
    m_d3dVertexShader = std::move(cached.vertexShader);
    m_d3dPixelShader = std::move(cached.pixelShader);
    m_d3dComputeShader = std::move(cached.computeShader);
    return;
  }

  std::string compileError;
  if (!oreD3DCompile(
          cacheKey,
          m_hlslSource,
          entry,
          target,
          &m_bytecode,
          &compileError,
          D3DCOMPILE_OPTIMIZATION_LEVEL1))
  {
    if (outError)
    {
      *outError = std::move(compileError);
    }
    return;
  }
  // m_bytecode also serves CreateInputLayout.
  const void* code = m_bytecode.data();
  SIZE_T codeSize = m_bytecode.size();

  HRESULT createHr;
  if (m_stage == ShaderStage::fragment)
  {
    createHr = device->CreatePixelShader(
        code,
        codeSize,
        nullptr,
        m_d3dPixelShader.GetAddressOf());
  }
  else if (m_stage == ShaderStage::vertex)
  {
    createHr = device->CreateVertexShader(
        code,
        codeSize,
        nullptr,
        m_d3dVertexShader.GetAddressOf());
  }
  else if (m_stage == ShaderStage::compute)
  {
    createHr = device->CreateComputeShader(
        code,
        codeSize,
        nullptr,
        m_d3dComputeShader.GetAddressOf());
  }
  else
  {
    createHr = device->CreateVertexShader(
        code,
        codeSize,
        nullptr,
        m_d3dVertexShader.GetAddressOf());
    if (FAILED(createHr))
    {
      createHr = device->CreatePixelShader(
          code,
          codeSize,
          nullptr,
          m_d3dPixelShader.GetAddressOf());
    }
  }

  // Only a usable result is worth sharing. A creation failure (memory
  // pressure, a lost device) leaves this module without a shader object as
  // before, and the next module with the same source compiles and tries
  // again instead of inheriting the failure for the cache's lifetime.
  if (SUCCEEDED(createHr))
  {
    cache.store(
        cacheKey,
        D3D11CompiledShader{
            m_bytecode,
            m_d3dVertexShader,
            m_d3dPixelShader,
            m_d3dComputeShader},
        m_bytecode.size());
  }
}

} // namespace rive::ore
