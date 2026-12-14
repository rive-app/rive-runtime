#if defined(WITH_RIVE_SCRIPTNET) && defined(WITH_RIVE_DATAGRAM)

#include "catch.hpp"
#include "rive/scriptnet/datagram.hpp"
#include "rive/scriptnet/net_policy.hpp"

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

#endif
