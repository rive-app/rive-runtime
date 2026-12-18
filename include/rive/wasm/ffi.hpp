#ifndef _RIVE_WASM_FFI_HPP_
#define _RIVE_WASM_FFI_HPP_

#include "rive/span.hpp"
#include "rive/wasm/ffi_abi.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace rive
{
class WasmScriptingVM;
class File;

namespace ffi
{

using Extension = rive_ffi_extension_desc;
using GrantSetId = uint32_t;
using Bytes = std::vector<uint8_t>;

/// Outcome of registerExtension: converts to true on success.
struct RegisterResult
{
  rive_ffi_status status = RIVE_FFI_OK;

  bool ok() const { return status == RIVE_FFI_OK; }
  explicit operator bool() const { return ok(); }
  /// Why registration failed, e.g. for an exception or log line.
  const char* message() const { return rive_ffi_status_message(status); }
};

/// Registers a C++ FFI extension. Must run before the first script VM starts.
inline RegisterResult registerExtension(const Extension& ext)
{
  return RegisterResult{rive_ffi_register_extension(&ext)};
}

/// One extension granted to a file, with optional extension-defined config
/// (e.g. the mounts a filesystem extension may open).
struct Grant
{
  std::string_view name;
  std::string_view config = {};
};

/// Creates a grant set holding one reference for the caller. Pass the id in
/// FileImportOptions::ffiGrants (the file retains it) and release your own
/// reference with releaseGrantSet when you no longer need it.
inline GrantSetId createGrantSet(Span<const Grant> grants)
{
  std::vector<std::string> storage;
  std::vector<rive_ffi_grant> raw;
  storage.reserve(grants.size() * 2);
  raw.reserve(grants.size());
  for (const Grant& g : grants)
  {
    storage.emplace_back(g.name);
    const char* name = storage.back().c_str();
    const char* config = nullptr;
    if (!g.config.empty())
    {
      storage.emplace_back(g.config);
      config = storage.back().c_str();
    }
    raw.push_back(rive_ffi_grant{name, config});
  }
  return rive_ffi_create_grant_set(
      raw.empty() ? nullptr : raw.data(),
      static_cast<uint32_t>(raw.size()));
}

/// Creates a grant set granting each named extension with no config.
inline GrantSetId createGrantSet(Span<const std::string_view> names)
{
  std::vector<Grant> grants;
  grants.reserve(names.size());
  for (std::string_view n : names)
  {
    grants.push_back(Grant{n, {}});
  }
  return createGrantSet(Span<const Grant>(grants.data(), grants.size()));
}

inline GrantSetId createGrantSet(std::initializer_list<std::string_view> names)
{
  std::vector<std::string_view> list(names);
  return createGrantSet(Span<const std::string_view>(list.data(), list.size()));
}

inline GrantSetId createGrantSet(std::initializer_list<Grant> grants)
{
  std::vector<Grant> list(grants);
  return createGrantSet(Span<const Grant>(list.data(), list.size()));
}

inline void retainGrantSet(GrantSetId id) { rive_ffi_retain_grant_set(id); }

inline void releaseGrantSet(GrantSetId id) { rive_ffi_release_grant_set(id); }

/// Per-call context passed to synchronous FFI functions. Valid only for the
/// duration of the call; use AsyncCall to keep what an async call needs.
class Call
{
public:
  explicit Call(const rive_ffi_call_ctx* ctx) : m_ctx(ctx) {}

  /// Opaque id of the calling file's script VM, for keying per-VM state.
  const void* vmId() const
  {
    return m_ctx != nullptr ? rive_ffi_call_vm_id(m_ctx) : nullptr;
  }

  /// The config the calling file's grant gave this extension ("" if none).
  /// Valid for the call.
  std::string_view grantConfig() const
  {
    if (m_ctx == nullptr)
    {
      return {};
    }
    const char* utf8 = nullptr;
    uint32_t len = rive_ffi_call_grant_config(m_ctx, &utf8);
    return utf8 != nullptr ? std::string_view(utf8, len) : std::string_view();
  }

  /// Traps the calling script with "<function>: <message>".
  void trap(const char* message) const
  {
    rive_ffi_trap(m_ctx, m_fnName, message);
  }

  /// For generated adapters.
  Call(const rive_ffi_call_ctx* ctx, const char* fnName)
      : m_ctx(ctx)
      , m_fnName(fnName)
  {}
  const rive_ffi_call_ctx* raw() const { return m_ctx; }

private:
  const rive_ffi_call_ctx* m_ctx;
  const char* m_fnName = "";
};

/// What an async FFI implementation may keep from its call: a copyable value,
/// safe to move to another thread.
struct AsyncCall
{
  const void* vmId = nullptr;
  std::string grantConfig;

  AsyncCall() = default;
  explicit AsyncCall(const Call& call)
      : vmId(call.vmId())
      , grantConfig(call.grantConfig())
  {}
};

/// Non-owning UTF-16LE text view valid only for the duration of the FFI call.
/// Converts to UTF-8 on demand in a single pass.
class Text
{
public:
  Text() = default;
  Text(const uint16_t* data, uint32_t codeUnits, bool isNull = false)
      : m_data(data)
      , m_codeUnits(codeUnits)
      , m_isNull(isNull)
  {}

  bool isNull() const { return m_isNull; }
  bool empty() const { return m_isNull || m_codeUnits == 0; }
  uint32_t size() const { return m_codeUnits; }
  Span<const uint16_t> utf16() const
  {
    return Span<const uint16_t>(m_data, m_codeUnits);
  }

  std::string utf8() const
  {
    if (m_isNull || m_codeUnits == 0 || m_data == nullptr)
    {
      return {};
    }
    // In chunks, so the 3-bytes-per-unit bound never overflows uint32; a
    // chunk never ends between the halves of a surrogate pair.
    constexpr uint32_t kChunk = 1u << 20;
    std::string out;
    uint32_t at = 0;
    while (at < m_codeUnits)
    {
      uint32_t n = m_codeUnits - at < kChunk ? m_codeUnits - at : kChunk;
      if (at + n < m_codeUnits && n > 1)
      {
        uint16_t last = m_data[at + n - 1];
        if (last >= 0xd800 && last < 0xdc00)
        {
          --n;
        }
      }
      size_t base = out.size();
      out.resize(base + size_t(n) * 3u);
      uint32_t written = rive_ffi_utf16_to_utf8(
          m_data + at,
          n,
          &out[base],
          n * 3u);
      out.resize(base + written);
      at += n;
    }
    return out;
  }

  std::u16string copyUtf16() const
  {
    if (m_isNull || m_codeUnits == 0 || m_data == nullptr)
    {
      return {};
    }
    return std::u16string(
        reinterpret_cast<const char16_t*>(m_data),
        m_codeUnits);
  }

private:
  const uint16_t* m_data = nullptr;
  uint32_t m_codeUnits = 0;
  bool m_isNull = true;
};

/// Owning copy of a Text argument for async calls whose views outlive entry.
struct OwnedText
{
  std::u16string units;
  bool isNull = true;

  OwnedText() = default;
  explicit OwnedText(Text t) : units(t.copyUtf16()), isNull(t.isNull()) {}

  Text view() const
  {
    return Text(
        units.empty() ? nullptr
                      : reinterpret_cast<const uint16_t*>(units.data()),
        static_cast<uint32_t>(units.size()),
        isNull);
  }
};

/// Output sink for synchronous FFI functions returning text or byte/typed
/// arrays. Writes directly into caller memory when it fits, otherwise stashes
/// into the calling thread's result slot for take(0).
class Result
{
public:
  Result(
      const rive_ffi_call_ctx* ctx,
      uint32_t outPtr,
      uint32_t outCap,
      const char* fnName)
      : m_ctx(ctx)
      , m_outPtr(outPtr)
      , m_outCap(outCap)
      , m_fnName(fnName)
  {}

  /// Null, which only a nullable result (`string | null`, ...) may be:
  /// finish traps on it otherwise, as the JS bridge does.
  void setNull()
  {
    m_size = RIVE_FFI_NULL_SIZE;
    m_set = true;
    m_null = true;
  }

  void setText(std::string_view utf8)
  {
    m_size = rive_ffi_write_result_utf8(
        m_ctx,
        m_outPtr,
        m_outCap,
        utf8.data(),
        static_cast<uint32_t>(utf8.size()),
        m_fnName);
    m_set = true;
    m_null = false;
  }

  void setTextUtf16(Span<const uint16_t> utf16)
  {
    m_size = rive_ffi_write_result_utf16(
        m_ctx,
        m_outPtr,
        m_outCap,
        utf16.data(),
        static_cast<uint32_t>(utf16.size()),
        m_fnName);
    m_set = true;
    m_null = false;
  }

  void setBytes(Span<const uint8_t> bytes)
  {
    m_size = rive_ffi_write_result_bytes(
        m_ctx,
        m_outPtr,
        m_outCap,
        bytes.data(),
        static_cast<uint32_t>(bytes.size()),
        m_fnName);
    m_set = true;
    m_null = false;
  }

  template <typename T> void setArray(Span<const T> items)
  {
    static_assert(std::is_trivially_copyable_v<T>);
    m_size = rive_ffi_write_result_bytes(
        m_ctx,
        m_outPtr,
        m_outCap,
        items.data(),
        static_cast<uint32_t>(items.size() * sizeof(T)),
        m_fnName);
    m_set = true;
    m_null = false;
  }

  /// The wire size to return. `elemSize` is the element size of a typed or
  /// static array result: a byte length that is not a whole number of
  /// elements traps instead of reaching the script, as does setNull on a
  /// result that is not [nullable] (the script would read it as empty).
  uint32_t finish(bool nullable, uint32_t elemSize = 1u) const
  {
    if (!m_set)
    {
      return nullable ? RIVE_FFI_NULL_SIZE : 0u;
    }
    if (m_null && !nullable)
    {
      rive_ffi_trap(m_ctx, m_fnName, "expected non-null result");
      return RIVE_FFI_NULL_SIZE;
    }
    if (elemSize > 1u && m_size != RIVE_FFI_NULL_SIZE &&
        (m_size % elemSize) != 0u)
    {
      rive_ffi_trap(
          m_ctx,
          m_fnName,
          "array result is not a whole number of elements");
      return RIVE_FFI_NULL_SIZE;
    }
    return m_size;
  }

private:
  const rive_ffi_call_ctx* m_ctx;
  uint32_t m_outPtr;
  uint32_t m_outCap;
  const char* m_fnName;
  uint32_t m_size = RIVE_FFI_NULL_SIZE;
  bool m_set = false;
  bool m_null = false;
};

/// Move-only, thread-safe completion for an async FFI call returning
/// Promise<T>. Settling is idempotent (first call wins). Dropping unsettled
/// rejects the promise as abandoned.
template <typename T> class Completion
{
public:
  Completion() = default;
  explicit Completion(rive_ffi_completion state) : m_state(state) {}
  ~Completion()
  {
    if (m_state != 0)
    {
      rive_ffi_async_drop(m_state);
    }
  }

  Completion(const Completion&) = delete;
  Completion& operator=(const Completion&) = delete;

  Completion(Completion&& other) noexcept : m_state(other.m_state)
  {
    other.m_state = 0;
  }
  Completion& operator=(Completion&& other) noexcept
  {
    if (this != &other)
    {
      if (m_state != 0)
      {
        rive_ffi_async_drop(m_state);
      }
      m_state = other.m_state;
      other.m_state = 0;
    }
    return *this;
  }

  bool cancelled() const
  {
    return m_state == 0 || rive_ffi_async_is_cancelled(m_state) != 0;
  }

  void reject(std::string_view message)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_reject_utf8(
          s,
          message.data(),
          static_cast<uint32_t>(message.size()));
    }
  }

  void resolve(const T& value)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      settleValue(s, value);
    }
  }

private:
  template <typename U>
  static void settleValue(rive_ffi_completion s, const U& value)
  {
    if constexpr (std::is_same_v<U, bool>)
    {
      rive_ffi_async_resolve_bool(s, value ? 1 : 0);
    }
    else if constexpr (std::is_enum_v<U>)
    {
      int32_t v = static_cast<int32_t>(value);
      rive_ffi_async_resolve_bytes(s, &v, sizeof(v));
    }
    else if constexpr (std::is_integral_v<U> && sizeof(U) <= 4)
    {
      if constexpr (std::is_signed_v<U>)
      {
        int32_t v = static_cast<int32_t>(value);
        rive_ffi_async_resolve_bytes(s, &v, sizeof(v));
      }
      else
      {
        uint32_t v = static_cast<uint32_t>(value);
        rive_ffi_async_resolve_bytes(s, &v, sizeof(v));
      }
    }
    else if constexpr (std::is_same_v<U, float> || std::is_same_v<U, double>)
    {
      rive_ffi_async_resolve_bytes(s, &value, sizeof(value));
    }
    else if constexpr (std::is_same_v<U, std::string>)
    {
      rive_ffi_async_resolve_utf8(
          s,
          value.data(),
          static_cast<uint32_t>(value.size()));
    }
    else if constexpr (std::is_same_v<U, std::optional<std::string>>)
    {
      if (!value.has_value())
      {
        rive_ffi_async_resolve_null(s);
      }
      else
      {
        rive_ffi_async_resolve_utf8(
            s,
            value->data(),
            static_cast<uint32_t>(value->size()));
      }
    }
    else if constexpr (std::is_trivially_copyable_v<U>)
    {
      rive_ffi_async_resolve_bytes(s, &value, sizeof(value));
    }
    else
    {
      static_assert(!std::is_same_v<U, U>, "Unsupported Completion<T> type");
    }
  }

  rive_ffi_completion m_state = 0;
};

template <> class Completion<void>
{
public:
  Completion() = default;
  explicit Completion(rive_ffi_completion state) : m_state(state) {}
  ~Completion()
  {
    if (m_state != 0)
    {
      rive_ffi_async_drop(m_state);
    }
  }
  Completion(const Completion&) = delete;
  Completion& operator=(const Completion&) = delete;
  Completion(Completion&& other) noexcept : m_state(other.m_state)
  {
    other.m_state = 0;
  }
  Completion& operator=(Completion&& other) noexcept
  {
    if (this != &other)
    {
      if (m_state != 0)
      {
        rive_ffi_async_drop(m_state);
      }
      m_state = other.m_state;
      other.m_state = 0;
    }
    return *this;
  }

  bool cancelled() const
  {
    return m_state == 0 || rive_ffi_async_is_cancelled(m_state) != 0;
  }

  void resolve()
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_resolve_void(s);
    }
  }

  void reject(std::string_view message)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_reject_utf8(
          s,
          message.data(),
          static_cast<uint32_t>(message.size()));
    }
  }

private:
  rive_ffi_completion m_state = 0;
};

template <typename Elem> class Completion<std::vector<Elem>>
{
public:
  static_assert(std::is_trivially_copyable_v<Elem>);

  Completion() = default;
  explicit Completion(rive_ffi_completion state) : m_state(state) {}
  ~Completion()
  {
    if (m_state != 0)
    {
      rive_ffi_async_drop(m_state);
    }
  }
  Completion(const Completion&) = delete;
  Completion& operator=(const Completion&) = delete;
  Completion(Completion&& other) noexcept : m_state(other.m_state)
  {
    other.m_state = 0;
  }
  Completion& operator=(Completion&& other) noexcept
  {
    if (this != &other)
    {
      if (m_state != 0)
      {
        rive_ffi_async_drop(m_state);
      }
      m_state = other.m_state;
      other.m_state = 0;
    }
    return *this;
  }

  bool cancelled() const
  {
    return m_state == 0 || rive_ffi_async_is_cancelled(m_state) != 0;
  }

  void resolve(Span<const Elem> items)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_resolve_bytes(
          s,
          items.data(),
          static_cast<uint32_t>(items.size() * sizeof(Elem)));
    }
  }

  void resolve(const std::vector<Elem>& items)
  {
    resolve(Span<const Elem>(items.data(), items.size()));
  }

  void reject(std::string_view message)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_reject_utf8(
          s,
          message.data(),
          static_cast<uint32_t>(message.size()));
    }
  }

private:
  rive_ffi_completion m_state = 0;
};

template <typename Elem> class Completion<std::optional<std::vector<Elem>>>
{
public:
  static_assert(std::is_trivially_copyable_v<Elem>);

  Completion() = default;
  explicit Completion(rive_ffi_completion state) : m_state(state) {}
  ~Completion()
  {
    if (m_state != 0)
    {
      rive_ffi_async_drop(m_state);
    }
  }
  Completion(const Completion&) = delete;
  Completion& operator=(const Completion&) = delete;
  Completion(Completion&& other) noexcept : m_state(other.m_state)
  {
    other.m_state = 0;
  }
  Completion& operator=(Completion&& other) noexcept
  {
    if (this != &other)
    {
      if (m_state != 0)
      {
        rive_ffi_async_drop(m_state);
      }
      m_state = other.m_state;
      other.m_state = 0;
    }
    return *this;
  }

  bool cancelled() const
  {
    return m_state == 0 || rive_ffi_async_is_cancelled(m_state) != 0;
  }

  void resolve(Span<const Elem> items)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_resolve_bytes(
          s,
          items.data(),
          static_cast<uint32_t>(items.size() * sizeof(Elem)));
    }
  }

  void resolve(const std::vector<Elem>& items)
  {
    resolve(Span<const Elem>(items.data(), items.size()));
  }

  void resolve(std::nullopt_t)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_resolve_null(s);
    }
  }

  void resolve(const std::optional<std::vector<Elem>>& items)
  {
    if (!items.has_value())
    {
      resolve(std::nullopt);
    }
    else
    {
      resolve(*items);
    }
  }

  void reject(std::string_view message)
  {
    if (rive_ffi_completion s = std::exchange(m_state, rive_ffi_completion(0)))
    {
      rive_ffi_async_reject_utf8(
          s,
          message.data(),
          static_cast<uint32_t>(message.size()));
    }
  }

private:
  rive_ffi_completion m_state = 0;
};

} // namespace ffi
} // namespace rive

#endif // _RIVE_WASM_FFI_HPP_
