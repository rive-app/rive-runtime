#include "rive/wasm/aot_compile_process.hpp"

#ifdef RIVE_AOT_COMPILE_PROCESS

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace rive
{
namespace
{
#ifdef __APPLE__
constexpr int kNoSignal = 0;
#else
constexpr int kNoSignal = MSG_NOSIGNAL;
#endif

// A peer that went away fails the write instead of ending this process.
// False when it already has, which is how Apple answers then.
bool quietSocket([[maybe_unused]] int socket)
{
#ifdef __APPLE__
  int on = 1;
  return setsockopt(socket, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) == 0;
#else
  return true;
#endif
}

// With cancel, waits for socket no longer than cancel stays unset.
bool ready(int socket, short events, const std::atomic<bool>* cancel)
{
  pollfd wait{socket, events, 0};
  while (cancel != nullptr && wait.revents == 0)
  {
    if (cancel->load())
    {
      return false;
    }
    poll(&wait, 1, 50);
  }
  return true;
}

bool writeAll(
    int socket,
    const void* data,
    size_t size,
    const std::atomic<bool>* cancel = nullptr)
{
  const uint8_t* bytes = (const uint8_t*)data;
  while (size > 0)
  {
    if (!ready(socket, POLLOUT, cancel))
    {
      return false;
    }
    ssize_t wrote = send(socket, bytes, size, kNoSignal);
    if (wrote < 0 && (errno == EINTR || errno == EAGAIN))
    {
      continue;
    }
    if (wrote <= 0)
    {
      return false;
    }
    bytes += wrote;
    size -= (size_t)wrote;
  }
  return true;
}

bool readAll(
    int socket,
    void* data,
    size_t size,
    const std::atomic<bool>* cancel = nullptr)
{
  uint8_t* bytes = (uint8_t*)data;
  while (size > 0)
  {
    if (!ready(socket, POLLIN, cancel))
    {
      return false;
    }
    ssize_t got = recv(socket, bytes, size, 0);
    if (got < 0 && (errno == EINTR || errno == EAGAIN))
    {
      continue;
    }
    if (got <= 0)
    {
      return false;
    }
    bytes += got;
    size -= (size_t)got;
  }
  return true;
}

// Each field crosses as its size, then its bytes.
bool writeField(
    int socket,
    const void* data,
    size_t size,
    const std::atomic<bool>* cancel = nullptr)
{
  uint32_t count = (uint32_t)size;
  return writeAll(socket, &count, sizeof(count), cancel) &&
         writeAll(socket, data, size, cancel);
}

template <typename Bytes>
bool readField(
    int socket,
    Bytes& bytes,
    const std::atomic<bool>* cancel = nullptr)
{
  uint32_t count = 0;
  if (!readAll(socket, &count, sizeof(count), cancel))
  {
    return false;
  }
  bytes.resize(count);
  return readAll(socket, bytes.data(), count, cancel);
}
} // namespace

void serveAotCompile(int socket, WamrcCompile compile)
{
  uint32_t flagCount = 0;
  if (!quietSocket(socket) || !readAll(socket, &flagCount, sizeof(flagCount)))
  {
    return;
  }
  std::vector<std::string> flags(flagCount);
  std::vector<char*> arguments;
  for (std::string& flag : flags)
  {
    if (!readField(socket, flag))
    {
      return;
    }
    arguments.push_back(flag.data());
  }
  std::vector<uint8_t> module;
  if (!readField(socket, module))
  {
    return;
  }
  uint8_t* aot = nullptr;
  uint32_t aotSize = 0;
  char error[512] = "";
  uint8_t compiled = compile(
      module.data(),
      (uint32_t)module.size(),
      (int)arguments.size(),
      arguments.data(),
      &aot,
      &aotSize,
      error,
      sizeof(error));
  writeAll(socket, &compiled, sizeof(compiled));
  if (compiled)
  {
    writeField(socket, aot, aotSize);
    free(aot);
  }
  else
  {
    writeField(socket, error, strlen(error));
  }
}

std::string requestAotCompile(
    int socket,
    const std::vector<std::string>& flags,
    Span<const uint8_t> module,
    const std::atomic<bool>* cancel,
    std::vector<uint8_t>& artifact)
{
  // A cancel is looked for between waits, so no read or write may wait.
  if (cancel != nullptr)
  {
    fcntl(socket, F_SETFL, fcntl(socket, F_GETFL) | O_NONBLOCK);
  }
  uint32_t flagCount = (uint32_t)flags.size();
  bool answered = quietSocket(socket) &&
                  writeAll(socket, &flagCount, sizeof(flagCount), cancel);
  for (const std::string& flag : flags)
  {
    answered = answered && writeField(socket, flag.data(), flag.size(), cancel);
  }
  uint8_t compiled = 0;
  std::string error;
  answered = answered &&
             writeField(socket, module.data(), module.size(), cancel) &&
             readAll(socket, &compiled, sizeof(compiled), cancel) &&
             (compiled ? readField(socket, artifact, cancel)
                       : readField(socket, error, cancel));
  close(socket);
  if (!answered)
  {
    return cancel != nullptr && cancel->load()
               ? "the compile was cancelled"
               : "the compiler's process ended before it answered";
  }
  return compiled ? std::string() : "wamrc: " + error;
}
} // namespace rive

#endif
