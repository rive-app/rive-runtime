/*
 * Copyright 2026 Rive
 */

#ifdef WITH_RIVE_SCRIPTNET

#include "rive/scriptnet/socket.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>

#include "rive/core/reader.h"

namespace rive::scriptnet
{
// What keeping a message costs besides its bytes, so that empty ones count.
constexpr size_t kMessageOverhead = 64;

#ifdef WITH_RIVE_DATAGRAM
// A room protocol frame that sets up a datagram, alone in its message: lane
// 0, then udp_token (0xc2) with transport netcode (2), or udp_answer (0xc3);
// then a LEB128 length and that many bytes, nothing after (as the engine's
// room_protocol.cpp writes them). Only a node writes these frame types; what
// members send reaches others inside other frames, so a script cannot make
// one arrive. Returns how many bytes `kind`'s value takes, or 0.
static size_t datagramSentIn(
    const uint8_t* data,
    size_t size,
    DatagramSent* kind)
{
  if (size < 3 || data[0] != 0x00)
  {
    return 0;
  }
  size_t at = 2;
  if (data[1] == 0xc2 && data[2] == 2)
  {
    *kind = DatagramSent::setup;
    at = 3;
  }
  else if (data[1] == 0xc3)
  {
    *kind = DatagramSent::answer;
  }
  else
  {
    return 0;
  }
  uint64_t length = 0;
  const size_t read = decode_uint_leb(data + at, data + size, &length);
  return read != 0 && length != 0 && length == size - at - read ? size_t(length)
                                                                : 0;
}
#endif

void SocketInbox::opened()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_state == SocketState::opening)
  {
    m_state = SocketState::open;
  }
}

bool SocketInbox::received(const uint8_t* data, size_t size)
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state == SocketState::closed)
    {
      return false;
    }
    if (size <= kSocketMaxMessageBytes &&
        m_unreadBytes + size + kMessageOverhead <= kSocketMaxUnreadBytes)
    {
      m_messages.emplace_back(data, data + size);
      m_unreadBytes += size + kMessageOverhead;
#ifdef WITH_RIVE_DATAGRAM
      DatagramSent kind = DatagramSent::setup;
      if (size_t length = datagramSentIn(data, size, &kind))
      {
        const uint8_t* end = data + size;
        m_datagramSent[size_t(kind)].assign(end - length, end);
      }
#endif
      return true;
    }
  }
  closed(kSocketCloseTooBig);
  return false;
}

void SocketInbox::closed(uint16_t code)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_state != SocketState::closed)
  {
    m_state = SocketState::closed;
    m_closeCode = code == 0                      ? kSocketCloseAbnormal
                  : code == kSocketCloseNoStatus ? kSocketCloseNormal
                                                 : code;
  }
}

SocketState SocketInbox::state() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_state;
}

uint16_t SocketInbox::closeCode() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_closeCode;
}

uint32_t SocketInbox::nextLength() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_messages.empty() ? UINT32_MAX
                            : static_cast<uint32_t>(m_messages.front().size());
}

uint32_t SocketInbox::take(uint8_t* out, uint32_t capacity)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_messages.empty() || m_messages.front().size() > capacity)
  {
    return 0;
  }
  const std::vector<uint8_t>& message = m_messages.front();
  uint32_t size = static_cast<uint32_t>(message.size());
  if (size != 0)
  {
    memcpy(out, message.data(), size);
  }
  m_unreadBytes -= size + kMessageOverhead;
  m_messages.pop_front();
  return size;
}

bool SocketInbox::finished() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_closeSeen && m_messages.empty();
}

#ifdef WITH_RIVE_DATAGRAM
bool SocketInbox::sentDatagram(
    DatagramSent kind,
    const uint8_t* bytes,
    size_t size) const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  const std::vector<uint8_t>& sent = m_datagramSent[size_t(kind)];
  return size != 0 && size == sent.size() &&
         memcmp(bytes, sent.data(), size) == 0;
}
#endif

SocketState SocketInbox::stateSeen()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  m_closeSeen = m_state == SocketState::closed;
  return m_state;
}

#ifdef __APPLE__
std::unique_ptr<Socket> openPlatformSocket(const std::string& url);
#else
static constexpr SocketOpener openPlatformSocket = nullptr;
#endif

static std::atomic<SocketOpener> s_opener{openPlatformSocket};

std::unique_ptr<Socket> openSocket(const std::string& url)
{
  SocketOpener opener = s_opener.load();
  return opener != nullptr ? opener(url) : nullptr;
}

void setSocketOpener(SocketOpener opener) { s_opener.store(opener); }
} // namespace rive::scriptnet

#endif
