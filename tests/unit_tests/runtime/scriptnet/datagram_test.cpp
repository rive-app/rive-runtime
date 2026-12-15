#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)

#include "catch.hpp"
#include "rive/scriptnet/datagram.hpp"
#include "rive/scriptnet/net_policy.hpp"
#include "rive/scriptnet/socket.hpp"
#include "rive/manifest_sections.hpp"

#include <vector>

using namespace rive::scriptnet;

namespace
{
std::vector<uint8_t> takeOne(DatagramInbox& inbox)
{
  uint32_t length = inbox.nextLength();
  REQUIRE(length != UINT32_MAX);
  std::vector<uint8_t> out(length);
  REQUIRE(inbox.take(out.data(), length) == length);
  return out;
}

class FakeDatagram : public Datagram
{
public:
  void send(const uint8_t* data, size_t size) override
  {
    sent.emplace_back(data, data + size);
  }
  void close() override { inbox().closed(DatagramClose::closed); }
  std::vector<std::vector<uint8_t>> sent;
};

std::unique_ptr<Datagram> openFake(const DatagramRequest& request)
{
  auto datagram = std::make_unique<FakeDatagram>();
  datagram->inbox().opened();
  return datagram;
}
} // namespace

TEST_CASE("a datagram inbox drops the oldest when full", "[scriptnet]")
{
  DatagramInbox inbox;
  inbox.opened();
  CHECK(inbox.state() == DatagramState::open);
  for (uint8_t i = 0; i < kDatagramInboxMax + 3; i++)
  {
    CHECK(inbox.received(&i, 1));
  }
  CHECK(inbox.dropped() == 3);
  CHECK(takeOne(inbox) == std::vector<uint8_t>{3});
  // Too large to keep: dropped, and the inbox stays open.
  std::vector<uint8_t> big(kDatagramMaxBytes + 1);
  CHECK(inbox.received(big.data(), big.size()));
  CHECK(inbox.dropped() == 4);
  CHECK(inbox.state() == DatagramState::open);
}

TEST_CASE("a datagram inbox keeps what arrived before a close", "[scriptnet]")
{
  DatagramInbox inbox;
  uint8_t one = 1;
  inbox.received(&one, 1);
  inbox.closed(DatagramClose::timedOut);
  inbox.closed(DatagramClose::refused);
  CHECK(inbox.state() == DatagramState::closed);
  CHECK(inbox.closeCode() == DatagramClose::timedOut);
  CHECK_FALSE(inbox.received(&one, 1));
  CHECK(takeOne(inbox) == std::vector<uint8_t>{1});
  CHECK(inbox.nextLength() == UINT32_MAX);
}

TEST_CASE(
    "datagram signals close the datagram past their limits",
    "[scriptnet]")
{
  DatagramInbox inbox;
  uint8_t offer[3] = {'s', 'd', 'p'};
  CHECK(inbox.signal(offer, 3));
  CHECK(inbox.nextSignalLength() == 3);
  uint8_t out[3] = {};
  CHECK(inbox.takeSignal(out, 2) == 0);
  CHECK(inbox.takeSignal(out, 3) == 3);
  std::vector<uint8_t> big(kDatagramMaxSignalBytes + 1);
  CHECK_FALSE(inbox.signal(big.data(), big.size()));
  CHECK(inbox.closeCode() == DatagramClose::tooBig);
}

TEST_CASE(
    "the datagram opener opens only the transports it names",
    "[scriptnet]")
{
  DatagramRequest request;
  request.transport = "netcode";
  CHECK_FALSE(hasDatagramTransport("netcode"));
  CHECK(openDatagram(request) == nullptr);

  setDatagramOpener(openFake, "webrtc,netcode");
  CHECK(hasDatagramTransport("netcode"));
  CHECK(hasDatagramTransport("webrtc"));
  CHECK_FALSE(hasDatagramTransport("net"));
  CHECK_FALSE(hasDatagramTransport(""));
  CHECK_FALSE(hasDatagramTransport("webrtc,netcode"));
  std::unique_ptr<Datagram> datagram = openDatagram(request);
  REQUIRE(datagram != nullptr);
  CHECK(datagram->inbox().state() == DatagramState::open);
  request.transport = "quic";
  CHECK(openDatagram(request) == nullptr);

  setDatagramOpener(nullptr, "netcode");
  CHECK_FALSE(hasDatagramTransport("netcode"));
}

TEST_CASE(
    "a room's UDP address is public on 443, or loopback locally",
    "[scriptnet]")
{
  const uint8_t publicV4[4] = {52, 8, 1, 7};
  const uint8_t privateV4[4] = {10, 0, 0, 7};
  const uint8_t loopbackV4[4] = {127, 0, 0, 1};
  uint8_t loopbackV6[16] = {};
  loopbackV6[15] = 1;
  CHECK(NetPolicy::checkDatagramAddress(publicV4, 4, 443, false));
  CHECK_FALSE(NetPolicy::checkDatagramAddress(publicV4, 4, 53, false));
  CHECK_FALSE(NetPolicy::checkDatagramAddress(privateV4, 4, 443, false));
  CHECK_FALSE(NetPolicy::checkDatagramAddress(loopbackV4, 4, 443, false));
  CHECK(NetPolicy::checkDatagramAddress(loopbackV4, 4, 8443, true));
  CHECK(NetPolicy::checkDatagramAddress(loopbackV6, 16, 8443, true));
  CHECK_FALSE(NetPolicy::checkDatagramAddress(publicV4, 4, 443, true));
  CHECK_FALSE(NetPolicy::checkDatagramAddress(publicV4, 3, 443, false));
}

namespace
{
// A room's udp_token frame: lane 0, type 0xc2, transport, LEB128 length.
std::vector<uint8_t> tokenFrame(
    const std::vector<uint8_t>& token,
    uint8_t transport = 2,
    uint8_t type = 0xc2)
{
  std::vector<uint8_t> frame{0x00, type, transport};
  rive::manifest_detail::appendVarUint(frame, token.size());
  frame.insert(frame.end(), token.begin(), token.end());
  return frame;
}
} // namespace

TEST_CASE("a socket keeps the netcode token a node sent", "[scriptnet]")
{
  std::vector<uint8_t> token(2048);
  for (size_t i = 0; i < token.size(); i++)
  {
    token[i] = uint8_t(i * 7);
  }
  SocketInbox inbox;
  inbox.opened();
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::setup, token.data(), token.size()));

  std::vector<uint8_t> frame = tokenFrame(token);
  REQUIRE(inbox.received(frame.data(), frame.size()));
  CHECK(inbox.sentDatagram(DatagramSent::setup, token.data(), token.size()));
  // Only those exact bytes.
  std::vector<uint8_t> forged = token;
  forged[100] ^= 1;
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::setup, forged.data(), forged.size()));
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::setup, token.data(), token.size() - 1));
  CHECK_FALSE(inbox.sentDatagram(DatagramSent::setup, token.data(), 0));

  // A newer token replaces it.
  REQUIRE(inbox.received(tokenFrame(forged).data(), frame.size()));
  CHECK(inbox.sentDatagram(DatagramSent::setup, forged.data(), forged.size()));
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::setup, token.data(), token.size()));
}

TEST_CASE("a socket ignores what only looks like a token", "[scriptnet]")
{
  std::vector<uint8_t> token(300, 0x5a);
  std::vector<std::vector<uint8_t>> frames = {
      // Another frame type, such as a member's message carrying the bytes.
      tokenFrame(token, 2, 0xc3),
      // WebRTC's transport.
      tokenFrame(token, 1),
      // A batch lane.
      [&] {
        auto f = tokenFrame(token);
        f[0] = 1;
        return f;
      }(),
      // A byte past the token.
      [&] {
        auto f = tokenFrame(token);
        f.push_back(0);
        return f;
      }(),
      // A length longer than the message.
      [&] {
        auto f = tokenFrame(token);
        f.pop_back();
        return f;
      }(),
      // The token buried inside a larger message.
      [&] {
        std::vector<uint8_t> f{0x00, 0x10};
        auto inner = tokenFrame(token);
        f.insert(f.end(), inner.begin(), inner.end());
        return f;
      }(),
  };
  for (const auto& frame : frames)
  {
    SocketInbox inbox;
    inbox.opened();
    REQUIRE(inbox.received(frame.data(), frame.size()));
    CHECK_FALSE(
        inbox.sentDatagram(DatagramSent::setup, token.data(), token.size()));
  }
}

TEST_CASE("a socket keeps the WebRTC answer a node sent", "[scriptnet]")
{
  const std::string sdp = "v=0\r\na=candidate:1 1 udp 1 203.0.113.9 443 typ "
                          "host\r\n";
  std::vector<uint8_t> answer(sdp.begin(), sdp.end());
  // udp_answer: lane 0, 0xc3, then the SDP as a string.
  std::vector<uint8_t> frame{0x00, 0xc3, uint8_t(answer.size())};
  frame.insert(frame.end(), answer.begin(), answer.end());

  SocketInbox inbox;
  inbox.opened();
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::answer, answer.data(), answer.size()));
  REQUIRE(inbox.received(frame.data(), frame.size()));
  CHECK(inbox.sentDatagram(DatagramSent::answer, answer.data(), answer.size()));
  // Not a setup, and a made-up answer is not it.
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::setup, answer.data(), answer.size()));
  std::vector<uint8_t> forged = answer;
  forged[forged.size() - 12] = '8';
  CHECK_FALSE(
      inbox.sentDatagram(DatagramSent::answer, forged.data(), forged.size()));
}

#endif
