/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_SCRIPTNET_SOCKET_HPP_
#define _RIVE_SCRIPTNET_SOCKET_HPP_

#ifdef WITH_RIVE_SCRIPTNET

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// A script's WebSocket: binary messages both ways, over the platform's own
// transport. What arrives waits here until the script takes it, so nothing
// calls back into a script.
namespace rive::scriptnet
{
/// A larger message closes the socket.
constexpr size_t kSocketMaxMessageBytes = 4u << 20;
/// So does more than this waiting to be taken.
constexpr size_t kSocketMaxUnreadBytes = 8u << 20;
/// Or sent and not yet on the network.
constexpr size_t kSocketMaxUnsentBytes = 8u << 20;

constexpr uint16_t kSocketCloseNormal = 1000;
constexpr uint16_t kSocketCloseUnsupported = 1003;
constexpr uint16_t kSocketCloseNoStatus = 1005;
constexpr uint16_t kSocketCloseAbnormal = 1006;
constexpr uint16_t kSocketCloseTooBig = 1009;
/// The script that held it went.
constexpr uint16_t kSocketCloseLeaving = 4003;

// socket.as's SocketState.
enum class SocketState : uint32_t
{
  opening = 0,
  open = 1,
  closed = 2,
};

/// What a node sends on a room's socket to set up a datagram.
enum class DatagramSent : uint8_t
{
  /// A netcode connect token (udp_token).
  setup = 0,
  /// A WebRTC answer (udp_answer).
  answer = 1,
};

/// What a transport hears, kept for the script. Any thread.
class SocketInbox
{
public:
  // The transport's side.

  void opened();
  /// Keeps a message: false when it is too much to, and the inbox has closed
  /// with kSocketCloseTooBig. The transport closes too.
  bool received(const uint8_t* data, size_t size);
  /// The first close counts. A close with no code is a normal one.
  void closed(uint16_t code);

  // The script's side.

  SocketState state() const;
  /// state(), for the script: it has now heard of a close.
  SocketState stateSeen();
  /// 0 until it closes.
  uint16_t closeCode() const;
  /// The next message's size, or UINT32_MAX without one.
  uint32_t nextLength() const;
  /// Takes the next message when it fits.
  uint32_t take(uint8_t* out, uint32_t capacity);
  /// The script has heard of the close, and taken every message.
  bool finished() const;
#ifdef WITH_RIVE_DATAGRAM
  /// Whether `bytes` are the last of `kind` a node sent on this socket. A
  /// script may open a datagram, or hand it a signal, only with what a node
  /// sent, so packets go only where a node chose.
  bool sentDatagram(DatagramSent kind, const uint8_t* bytes, size_t size) const;
#endif

private:
  mutable std::mutex m_mutex;
  SocketState m_state = SocketState::opening;
  uint16_t m_closeCode = 0;
  bool m_closeSeen = false;
  std::deque<std::vector<uint8_t>> m_messages;
  size_t m_unreadBytes = 0;
#ifdef WITH_RIVE_DATAGRAM
  std::vector<uint8_t> m_datagramSent[2];
#endif
};

/// One thread's, the script's.
class Socket
{
public:
  /// Closes, if close() has not.
  virtual ~Socket() = default;

  SocketInbox& inbox() { return *m_inbox; }
  const SocketInbox& inbox() const { return *m_inbox; }

  /// Nothing, unless it is open.
  virtual void send(const uint8_t* data, size_t size) = 0;
  /// Bytes sent and not yet on the network.
  virtual size_t buffered() const = 0;
  /// `code` is 1000 or 3000 to 4999.
  virtual void close(uint16_t code) = 0;

protected:
  // The transport's callbacks share it, as they can outlive the socket.
  std::shared_ptr<SocketInbox> m_inbox = std::make_shared<SocketInbox>();
};

/// Opens `url`, a ws: or wss: one. Null where the host has no sockets. The
/// caller has checked the address (cloudSocketAllowed).
std::unique_ptr<Socket> openSocket(const std::string& url);

using SocketOpener = std::unique_ptr<Socket> (*)(const std::string& url);
/// How openSocket() opens one: the platform's own, unless a host sets it.
void setSocketOpener(SocketOpener opener);
} // namespace rive::scriptnet

#endif
#endif
