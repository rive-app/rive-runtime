/*
 * Copyright 2026 Rive
 */

#ifndef _RIVE_SCRIPTNET_DATAGRAM_HPP_
#define _RIVE_SCRIPTNET_DATAGRAM_HPP_

// Built only where a transport can be: WITH_RIVE_DATAGRAM, which premake
// sets with netcode on native, and with with_rive_datagram for a host that
// sets its own opener.
#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// A script's unreliable datagrams, beside its socket: a room's latest values
// over UDP. Nothing is resent or ordered, and what the script has not taken
// in time is dropped, oldest first, rather than closing anything. As with
// Socket, what arrives waits here until the script takes it.
namespace rive::scriptnet
{
/// A larger datagram is dropped, either way.
constexpr size_t kDatagramMaxBytes = 1200;
/// Datagrams kept for the script; one more drops the oldest.
constexpr size_t kDatagramInboxMax = 64;
/// A setup or signal larger than this closes the datagram.
constexpr size_t kDatagramMaxSignalBytes = 16 * 1024;
/// Signals kept for the script; one more closes the datagram.
constexpr size_t kDatagramMaxSignals = 16;

// datagram.as's DatagramState.
enum class DatagramState : uint32_t
{
  opening = 0,
  open = 1,
  closed = 2,
};

// datagram.as's DatagramClose: why it closed.
enum class DatagramClose : uint32_t
{
  none = 0,
  /// The script closed it, or the script that held it went.
  closed = 1,
  /// Nothing arrived for too long, or it never opened in time.
  timedOut = 2,
  /// The other side refused it: a setup it did not take, or it hung up.
  refused = 3,
  /// The address is not one the host may send to, or the transport failed.
  failed = 4,
  /// More signals than it keeps, or one too large.
  tooBig = 5,
};

/// What a transport hears, kept for the script. Any thread.
class DatagramInbox
{
public:
  // The transport's side.

  void opened();
  /// Keeps a datagram, dropping the oldest when full; a larger one than
  /// kDatagramMaxBytes is dropped. False once closed.
  bool received(const uint8_t* data, size_t size);
  /// Something for the script to send on to the other side, such as an
  /// offer. One past the limits closes with tooBig.
  bool signal(const uint8_t* data, size_t size);
  /// The first close counts.
  void closed(DatagramClose why);

  // The script's side.

  DatagramState state() const;
  DatagramClose closeCode() const;
  /// The next datagram's size, or UINT32_MAX without one.
  uint32_t nextLength() const;
  /// Takes the next datagram when it fits.
  uint32_t take(uint8_t* out, uint32_t capacity);
  uint32_t nextSignalLength() const;
  uint32_t takeSignal(uint8_t* out, uint32_t capacity);
  /// Datagrams dropped for want of room.
  uint64_t dropped() const;

private:
  mutable std::mutex m_mutex;
  DatagramState m_state = DatagramState::opening;
  DatagramClose m_closeCode = DatagramClose::none;
  std::deque<std::vector<uint8_t>> m_datagrams;
  std::deque<std::vector<uint8_t>> m_signals;
  uint64_t m_dropped = 0;
};

/// One thread's, the script's.
class Datagram
{
public:
  /// Closes, if close() has not.
  virtual ~Datagram() = default;

  DatagramInbox& inbox() { return *m_inbox; }
  const DatagramInbox& inbox() const { return *m_inbox; }

  /// Before the script reads its state or takes anything: a transport the
  /// script's thread drives does its work here.
  virtual void poll() {}
  /// Nothing, unless it is open; a datagram over kDatagramMaxBytes is
  /// dropped.
  virtual void send(const uint8_t* data, size_t size) = 0;
  /// What the other side sent through the script, such as an answer.
  virtual void signal(const uint8_t* data, size_t size) {}
  virtual void close() = 0;

protected:
  /// For a datagram that wraps another: both read the same inbox.
  void shareInbox(const Datagram& other) { m_inbox = other.m_inbox; }

  // A transport's callbacks share it, as they can outlive the datagram.
  std::shared_ptr<DatagramInbox> m_inbox = std::make_shared<DatagramInbox>();
};

/// What a script asks to open.
struct DatagramRequest
{
  /// "netcode" or "webrtc".
  std::string transport;
  /// The transport's start: a netcode connect token; empty for WebRTC.
  std::vector<uint8_t> setup;
  /// The Cloud endpoint whose room asked, for cloudDatagramAllowed.
  uint64_t cloud = 0;
};

/// Opens one, or null where this host has no such transport. The caller has
/// checked that the script holds a socket to `cloud` and that a node sent
/// the setup on it (SocketInbox::sentDatagram); a transport still
/// checks each address it sends to with cloudDatagramAllowed.
std::unique_ptr<Datagram> openDatagram(const DatagramRequest& request);
/// Whether openDatagram can open `transport` here.
bool hasDatagramTransport(const std::string& transport);

using DatagramOpener =
    std::unique_ptr<Datagram> (*)(const DatagramRequest& request);
/// How openDatagram() opens one, and the transports it opens as a comma
/// list ("netcode"). None until a host or a module sets it.
void setDatagramOpener(DatagramOpener opener, const char* transports);

#ifdef WITH_RIVE_NETCODE
/// netcode's opener (datagram_netcode.cpp), the default where it is built:
/// the setup is a 2,048-byte connect token, and each of its server
/// addresses must pass cloudDatagramAllowed.
std::unique_ptr<Datagram> openNetcodeDatagram(const DatagramRequest& request);
#endif

/// Whether a datagram opened for endpoint `cloud` may send to `address`
/// (4 bytes for IPv4 or 16 for IPv6, network order) on `port`: a public
/// address on 443, or, when the endpoint is on this machine, a loopback
/// one on any port. Room addresses are IP literals the node hands over the
/// room's socket, so unlike a socket's they have no name to hold to the
/// endpoint's zone.
bool cloudDatagramAllowed(
    uint64_t cloud,
    const uint8_t* address,
    size_t length,
    uint16_t port);
} // namespace rive::scriptnet

#endif
#endif
