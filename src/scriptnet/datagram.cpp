/*
 * Copyright 2026 Rive
 */

#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)

#include "rive/scriptnet/datagram.hpp"

#include <atomic>
#include <cstring>

namespace rive::scriptnet
{
void DatagramInbox::opened()
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_state == DatagramState::opening)
  {
    m_state = DatagramState::open;
  }
}

bool DatagramInbox::received(const uint8_t* data, size_t size)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_state == DatagramState::closed)
  {
    return false;
  }
  if (size > kDatagramMaxBytes)
  {
    m_dropped++;
    return true;
  }
  if (m_datagrams.size() >= kDatagramInboxMax)
  {
    m_datagrams.pop_front();
    m_dropped++;
  }
  m_datagrams.emplace_back(data, data + size);
  return true;
}

bool DatagramInbox::signal(const uint8_t* data, size_t size)
{
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_state == DatagramState::closed)
    {
      return false;
    }
    if (size <= kDatagramMaxSignalBytes &&
        m_signals.size() < kDatagramMaxSignals)
    {
      m_signals.emplace_back(data, data + size);
      return true;
    }
  }
  closed(DatagramClose::tooBig);
  return false;
}

void DatagramInbox::closed(DatagramClose why)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_state != DatagramState::closed)
  {
    m_state = DatagramState::closed;
    m_closeCode = why == DatagramClose::none ? DatagramClose::failed : why;
  }
}

DatagramState DatagramInbox::state() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_state;
}

DatagramClose DatagramInbox::closeCode() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_closeCode;
}

static uint32_t frontLength(const std::deque<std::vector<uint8_t>>& queue)
{
  return queue.empty() ? UINT32_MAX
                       : static_cast<uint32_t>(queue.front().size());
}

static uint32_t takeFront(
    std::deque<std::vector<uint8_t>>& queue,
    uint8_t* out,
    uint32_t capacity)
{
  if (queue.empty() || queue.front().size() > capacity)
  {
    return 0;
  }
  uint32_t size = static_cast<uint32_t>(queue.front().size());
  if (size != 0)
  {
    memcpy(out, queue.front().data(), size);
  }
  queue.pop_front();
  return size;
}

uint32_t DatagramInbox::nextLength() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return frontLength(m_datagrams);
}

uint32_t DatagramInbox::take(uint8_t* out, uint32_t capacity)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return takeFront(m_datagrams, out, capacity);
}

uint32_t DatagramInbox::nextSignalLength() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return frontLength(m_signals);
}

uint32_t DatagramInbox::takeSignal(uint8_t* out, uint32_t capacity)
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return takeFront(m_signals, out, capacity);
}

uint64_t DatagramInbox::dropped() const
{
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_dropped;
}

namespace
{
struct Opener
{
  std::mutex mutex;
#ifdef WITH_RIVE_NETCODE
  // Built with the netcode module: native hosts have netcode unless they set
  // another opener.
  DatagramOpener open = openNetcodeDatagram;
  std::string transports = "netcode";
#else
  DatagramOpener open = nullptr;
  std::string transports;
#endif
};

Opener& opener()
{
  // Never destroyed, so a datagram opened during exit still finds it.
  static Opener* s_opener = new Opener();
  return *s_opener;
}
} // namespace

std::unique_ptr<Datagram> openDatagram(const DatagramRequest& request)
{
  DatagramOpener open = nullptr;
  {
    std::lock_guard<std::mutex> lock(opener().mutex);
    open = opener().open;
  }
  return open != nullptr && hasDatagramTransport(request.transport)
             ? open(request)
             : nullptr;
}

bool hasDatagramTransport(const std::string& transport)
{
  if (transport.empty() || transport.find(',') != std::string::npos)
  {
    return false;
  }
  std::lock_guard<std::mutex> lock(opener().mutex);
  if (opener().open == nullptr)
  {
    return false;
  }
  const std::string& list = opener().transports;
  for (size_t start = 0; start <= list.size();)
  {
    size_t comma = list.find(',', start);
    if (comma == std::string::npos)
    {
      comma = list.size();
    }
    if (list.compare(start, comma - start, transport) == 0)
    {
      return true;
    }
    start = comma + 1;
  }
  return false;
}

void setDatagramOpener(DatagramOpener open, const char* transports)
{
  std::lock_guard<std::mutex> lock(opener().mutex);
  opener().open = open;
  opener().transports = open != nullptr && transports != nullptr ? transports
                                                                 : "";
}
} // namespace rive::scriptnet

#endif
