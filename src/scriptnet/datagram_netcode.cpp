/*
 * Copyright 2026 Rive
 */

#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM) &&             \
    defined(WITH_RIVE_NETCODE)

#include "rive/scriptnet/datagram.hpp"

#include <chrono>
#include <cstring>
#include <mutex>

#include "netcode.h"

// A room's datagrams over netcode: a client on its own UDP socket, which the
// script's thread drives from poll(). The node hands the connect token over
// the room's socket; its server addresses are checked before anything is
// sent to them.
namespace rive::scriptnet
{
namespace
{
// The public connect token: version, protocol id, two times, the nonce and
// the private part, then the timeout, the address count and the addresses.
constexpr size_t kTokenBytes = 2048;
constexpr size_t kAddressesAt = 13 + 8 + 8 + 8 + 24 + 1024 + 4;

uint32_t readU32(const uint8_t* p)
{
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
         uint32_t(p[3]) << 24;
}

double now()
{
  using namespace std::chrono;
  return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool initNetcode()
{
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, [] {
    ok = netcode_init() == NETCODE_OK;
    netcode_log_level(NETCODE_LOG_LEVEL_NONE);
  });
  return ok;
}

// Whether every server the token names may be sent to; whether the first is
// IPv6, so the client's socket is of its family.
bool tokenAllowed(const std::vector<uint8_t>& token, uint64_t cloud, bool* ipv6)
{
  if (token.size() != kTokenBytes)
  {
    return false;
  }
  const uint8_t* p = token.data() + kAddressesAt;
  const uint32_t count = readU32(p);
  p += 4;
  if (count == 0 || count > 32)
  {
    return false;
  }
  const uint8_t* end = token.data() + token.size();
  for (uint32_t i = 0; i < count; i++)
  {
    if (p >= end)
    {
      return false;
    }
    uint8_t address[16];
    size_t length = 0;
    const uint8_t type = *p++;
    if (type == NETCODE_ADDRESS_IPV4)
    {
      length = 4;
      if (p + 4 + 2 > end)
      {
        return false;
      }
      memcpy(address, p, 4);
    }
    else if (type == NETCODE_ADDRESS_IPV6)
    {
      length = 16;
      if (p + 16 + 2 > end)
      {
        return false;
      }
      // Eight 16-bit groups, each little-endian.
      for (int g = 0; g < 8; g++)
      {
        address[g * 2] = p[g * 2 + 1];
        address[g * 2 + 1] = p[g * 2];
      }
    }
    else
    {
      return false;
    }
    p += length;
    const uint16_t port = uint16_t(p[0] | p[1] << 8);
    p += 2;
    if (i == 0)
    {
      *ipv6 = type == NETCODE_ADDRESS_IPV6;
    }
    if (!cloudDatagramAllowed(cloud, address, length, port))
    {
      return false;
    }
  }
  return true;
}

class NetcodeDatagram : public Datagram
{
public:
  explicit NetcodeDatagram(netcode_client_t* client) : m_client(client) {}

  ~NetcodeDatagram() override { close(); }

  void poll() override
  {
    if (m_client == nullptr)
    {
      return;
    }
    netcode_client_update(m_client, now());
    const int state = netcode_client_state(m_client);
    if (state == NETCODE_CLIENT_STATE_CONNECTED)
    {
      if (!m_open)
      {
        m_open = true;
        inbox().opened();
      }
      int bytes = 0;
      uint64_t sequence = 0;
      while (uint8_t* packet = netcode_client_receive_packet(
                 m_client,
                 &bytes,
                 &sequence))
      {
        inbox().received(packet, static_cast<size_t>(bytes));
        netcode_client_free_packet(m_client, packet);
      }
      return;
    }
    if (state > NETCODE_CLIENT_STATE_DISCONNECTED)
    {
      return;
    }
    // Gone: why, as the script reads it.
    DatagramClose why = DatagramClose::refused;
    if (state == NETCODE_CLIENT_STATE_CONNECTION_TIMED_OUT ||
        state == NETCODE_CLIENT_STATE_CONNECTION_REQUEST_TIMED_OUT ||
        state == NETCODE_CLIENT_STATE_CONNECTION_RESPONSE_TIMED_OUT)
    {
      why = DatagramClose::timedOut;
    }
    inbox().closed(why);
    destroy();
  }

  void send(const uint8_t* data, size_t size) override
  {
    if (m_client == nullptr || !m_open || size == 0 ||
        size > kDatagramMaxBytes || size > NETCODE_MAX_PACKET_SIZE)
    {
      return;
    }
    netcode_client_send_packet(m_client, data, static_cast<int>(size));
  }

  void close() override
  {
    if (m_client == nullptr)
    {
      return;
    }
    netcode_client_disconnect(m_client);
    inbox().closed(DatagramClose::closed);
    destroy();
  }

private:
  void destroy()
  {
    netcode_client_destroy(m_client);
    m_client = nullptr;
  }

  netcode_client_t* m_client = nullptr;
  bool m_open = false;
};
} // namespace

std::unique_ptr<Datagram> openNetcodeDatagram(const DatagramRequest& request)
{
  if (request.transport != "netcode" || !initNetcode())
  {
    return nullptr;
  }
  bool ipv6 = false;
  if (!tokenAllowed(request.setup, request.cloud, &ipv6))
  {
    return nullptr;
  }
  netcode_client_config_t config;
  netcode_default_client_config(&config);
  netcode_client_t* client = nullptr;
  {
    // netcode notes why a create failed in one global: hosts that open
    // datagrams on several threads take turns.
    static std::mutex createMutex;
    std::lock_guard<std::mutex> lock(createMutex);
    client = netcode_client_create(ipv6 ? "[::]" : "0.0.0.0", &config, now());
  }
  if (client == nullptr)
  {
    return nullptr;
  }
  // netcode reads the token, but does not keep it const.
  std::vector<uint8_t> token = request.setup;
  netcode_client_connect(client, token.data());
  return std::make_unique<NetcodeDatagram>(client);
}
} // namespace rive::scriptnet

#endif
