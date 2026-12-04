/*
 * Copyright 2025 Rive
 */

#pragma once

#include "rive/renderer/ore/ore_types.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <list>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace rive::ore
{
inline const char* oreD3DShaderProfile(ShaderStage stage)
{
  return stage == ShaderStage::fragment  ? "ps_5_0"
         : stage == ShaderStage::compute ? "cs_5_0"
                                         : "vs_5_0";
}

// Whether `source` is from a bake older than our array declaration of every
// 2D storage texture. Its view is an array view, which Direct3D holds to the
// declaration, so such a shader is refused.
inline bool oreD3DDeclaresStorage2D(std::string_view source)
{
  return source.find("RWTexture2D<") != std::string_view::npos;
}

// fxc has no cache of its own: D3DCompile recompiles identical HLSL every time
// it is asked, and a scripted shader takes hundreds of milliseconds at O3. The
// script layer makes a fresh ShaderModule each time a script loads a shader
// (every runtime regeneration in the editor, every artboard instance at
// runtime), so each of those paid that cost again on the render thread. Metal
// and the browsers absorb repeats in a system cache; D3D needs its own.
//
// Keyed by everything D3DCompile reads: the target profile, the entry point
// and the normalized source.
inline std::string oreD3DShaderCacheKey(
    const char* target,
    const char* entry,
    const std::string& source)
{
  std::string key;
  key.reserve(source.size() + 32);
  key += target;
  key += ':';
  key += entry;
  key += '\n';
  key += source;
  return key;
}

// Least-recently-used, bounded by bytes. Every edit of a shader's source is a
// new key, so an editing session would otherwise keep every revision it ever
// compiled; once the budget is exceeded the oldest unused entries go. Live
// modules keep their own copies, so eviction only drops the cache's share.
// The budget counts the key (the HLSL source) and the bytecode; driver-side
// memory behind a shader object is not visible here.
template <typename Compiled> class D3DShaderCache
{
public:
  static constexpr size_t kDefaultBudgetBytes = 8u << 20;

  explicit D3DShaderCache(size_t budgetBytes = kDefaultBudgetBytes)
      : m_budgetBytes(budgetBytes)
  {}

  // Copies the compile stored for `key` into `out` and marks it recently
  // used; false when there is none.
  bool lookup(const std::string& key, Compiled* out)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_index.find(std::string_view(key));
    if (it == m_index.end())
    {
      return false;
    }
    m_entries.splice(m_entries.begin(), m_entries, it->second);
    *out = it->second->compiled;
    return true;
  }

  // Keeps `compiled` for `key`, charging `compiledBytes` plus the key against
  // the budget. An earlier store for the same key wins; both hold the same
  // bytecode, so nothing is lost.
  void store(
      const std::string& key,
      const Compiled& compiled,
      size_t compiledBytes)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_index.find(std::string_view(key)) != m_index.end())
    {
      return;
    }
    m_entries.push_front(Entry{key, compiled, key.size() + compiledBytes});
    m_index.emplace(std::string_view(m_entries.front().key), m_entries.begin());
    m_totalBytes += m_entries.front().bytes;
    // The newest entry stays even when it alone exceeds the budget: it is
    // the one about to be used.
    while (m_totalBytes > m_budgetBytes && m_entries.size() > 1)
    {
      const Entry& oldest = m_entries.back();
      m_totalBytes -= oldest.bytes;
      m_index.erase(std::string_view(oldest.key));
      m_entries.pop_back();
    }
  }

  size_t size() const
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.size();
  }

  size_t totalBytes() const
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_totalBytes;
  }

private:
  struct Entry
  {
    std::string key;
    Compiled compiled;
    size_t bytes;
  };

  mutable std::mutex m_mutex;
  const size_t m_budgetBytes;
  size_t m_totalBytes = 0;
  // Front is most recently used. List nodes do not move, so the index can
  // view each entry's key in place.
  std::list<Entry> m_entries;
  std::unordered_map<std::string_view, typename std::list<Entry>::iterator>
      m_index;
};

// Bytecode kept across launches: fxc takes seconds on a large shader, and
// every launch of a title would pay it again. One file per key, named by the
// key's hash and opening with the key, so a hash collision reads as a miss.
class D3DShaderDiskStore
{
public:
  // RIVE_D3D_SHADER_CACHE_DIR moves the store, and turns it off when empty.
  // Kept as a path throughout: a user name may not fit the code page.
  static std::filesystem::path defaultDirectory()
  {
#ifdef _WIN32
    if (const wchar_t* env = _wgetenv(L"RIVE_D3D_SHADER_CACHE_DIR"))
#else
    if (const char* env = getenv("RIVE_D3D_SHADER_CACHE_DIR"))
#endif
    {
      return env;
    }
    std::error_code ec;
    std::filesystem::path temp = std::filesystem::temp_directory_path(ec);
    return ec ? std::filesystem::path() : temp / "rive_d3d_shader_cache";
  }

  explicit D3DShaderDiskStore(
      std::filesystem::path directory = defaultDirectory(),
      size_t maxFiles = 1024)
      : m_directory(std::move(directory))
  {
    if (m_directory.empty())
    {
      return;
    }
    std::error_code ec;
    std::filesystem::create_directories(m_directory, ec);
    prune(maxFiles);
  }

  bool load(const std::string& key, std::vector<uint8_t>* bytecode) const
  {
    if (m_directory.empty())
    {
      return false;
    }
    std::ifstream file(pathFor(key), std::ios::binary);
    std::string stored(key.size(), '\0');
    if (!file.read(stored.data(), stored.size()) || stored != key)
    {
      return false;
    }
    bytecode->assign(
        std::istreambuf_iterator<char>(file),
        std::istreambuf_iterator<char>());
    return !bytecode->empty();
  }

  void save(const std::string& key, const std::vector<uint8_t>& bytecode) const
  {
    if (m_directory.empty())
    {
      return;
    }
    // Written aside and renamed, so a reader never sees half a file. Each
    // writer has its own aside file, since two may hold different bytes.
    static std::atomic<uint32_t> writes{0};
    std::filesystem::path path = pathFor(key);
    std::filesystem::path aside = path;
    aside += "." +
             std::to_string(
                 std::hash<std::thread::id>()(std::this_thread::get_id())) +
             "." + std::to_string(writes++) + kAsideExtension;
    std::ofstream file(aside, std::ios::binary | std::ios::trunc);
    file.write(key.data(), key.size());
    file.write(reinterpret_cast<const char*>(bytecode.data()), bytecode.size());
    file.close();
    std::error_code ec;
    if (file)
    {
      std::filesystem::rename(aside, path, ec);
    }
    if (!file || ec)
    {
      std::filesystem::remove(aside, ec);
    }
  }

private:
  static constexpr const char* kExtension = ".dxbc";
  static constexpr const char* kAsideExtension = ".tmp";

  std::filesystem::path pathFor(const std::string& key) const
  {
    uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : key)
    {
      hash = (hash ^ c) * 1099511628211ull;
    }
    char name[32];
    snprintf(name, sizeof(name), "%016llx", (unsigned long long)hash);
    return m_directory / (std::string(name) + kExtension);
  }

  // Every edit of a shader is a new file, so a full directory drops its
  // oldest files until it is half full. Only files the store wrote: the
  // directory may be one the user pointed us at.
  void prune(size_t maxFiles) const
  {
    using Clock = std::filesystem::file_time_type;
    std::error_code ec;
    std::vector<std::pair<Clock, std::filesystem::path>> files;
    for (std::filesystem::directory_iterator it(m_directory, ec), end;
         !ec && it != end;
         it.increment(ec))
    {
      std::error_code entryError;
      std::filesystem::path extension = it->path().extension();
      if (it->is_regular_file(entryError) &&
          (extension == kExtension || extension == kAsideExtension))
      {
        files.emplace_back(it->last_write_time(entryError), it->path());
      }
    }
    if (files.size() <= maxFiles)
    {
      return;
    }
    std::sort(files.begin(), files.end());
    files.resize(files.size() - maxFiles / 2);
    for (const auto& file : files)
    {
      std::filesystem::remove(file.second, ec);
    }
  }

  std::filesystem::path m_directory;
};

} // namespace rive::ore
