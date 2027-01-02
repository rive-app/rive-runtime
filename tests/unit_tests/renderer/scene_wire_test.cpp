/*
 * Copyright 2026 Rive
 */

#include "rive/renderer/cmd/scene_wire.hpp"
#include <algorithm>
#include <catch.hpp>

using namespace rive::cmd::scene_wire;

namespace
{
// The whole messages in bytes.
std::vector<const uint8_t*> messagesOf(const std::vector<uint8_t>& bytes)
{
  std::vector<const uint8_t*> messages;
  takeMessages(bytes.data(), bytes.size(), [&](const uint8_t* at) {
    messages.push_back(at);
    return true;
  });
  return messages;
}
} // namespace

TEST_CASE(
    "a scene's message is read no further than it goes",
    "[deferred][splice][wire]")
{
  // What a read past the first message would find is the second's.
  std::vector<uint8_t> bytes;
  auto first = [&](uint32_t said) {
    Writer message(bytes, Kind::log);
    message.pod(said);
    message.pod<uint16_t>(0x1234);
    message.finish();
    Writer next(bytes, Kind::log);
    next.text(std::string(64, 'x'));
    next.finish();
  };

  SECTION("a size past its end gives nothing")
  {
    first(32);
    Reader reader(messagesOf(bytes)[0]);
    CHECK(reader.pod<Kind>() == Kind::log);
    CHECK(reader.text().empty());
    CHECK(reader.failed());
    // And nothing after it either.
    CHECK(reader.pod<uint16_t>() == 0);
  }
  SECTION("a size within it gives its bytes")
  {
    first(2);
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    rive::Span<const uint8_t> held = reader.bytes();
    REQUIRE(held.size() == 2);
    CHECK(held[0] == 0x34);
    CHECK(held[1] == 0x12);
    CHECK_FALSE(reader.failed());
    CHECK(reader.pod<uint8_t>() == 0);
    CHECK(reader.failed());
  }
  SECTION("a count of more than it has bytes for is none")
  {
    first(0xffffffffu);
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    CHECK(reader.count(1) == 0);
    CHECK(reader.failed());
  }
  SECTION("a count of items larger than its bytes hold is none")
  {
    // One item in the two bytes after the count.
    first(1);
    Reader fits(messagesOf(bytes)[0]);
    fits.pod<Kind>();
    CHECK(fits.count(sizeof(uint16_t)) == 1);
    CHECK_FALSE(fits.failed());
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    CHECK(reader.count(sizeof(uint32_t)) == 0);
    CHECK(reader.failed());
  }
  SECTION("it is whole once read to its end and no further")
  {
    first(2);
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    CHECK_FALSE(reader.whole());
    reader.bytes();
    CHECK(reader.whole());
    reader.pod<uint8_t>();
    CHECK_FALSE(reader.whole());
  }
  SECTION("a value that would end past it is zero")
  {
    first(7);
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    CHECK(reader.pod<uint32_t>() == 7);
    CHECK(reader.pod<uint32_t>() == 0);
    CHECK(reader.failed());
  }
}

TEST_CASE(
    "a scene's list is no longer than the bytes it came in or than it may be",
    "[deferred][splice][wire]")
{
  std::vector<uint8_t> bytes;
  Writer message(bytes, Kind::log);
  const uint8_t seven[7] = {1, 0, 0, 0, 2, 0, 0};
  message.bytes(seven, sizeof(seven));
  message.finish();
  Reader reader(messagesOf(bytes)[0]);
  reader.pod<Kind>();
  std::vector<uint32_t> items;
  SECTION("as long as it may be")
  {
    reader.list(items, sizeof(seven));
    CHECK(items == std::vector<uint32_t>{1});
    CHECK(reader.whole());
  }
  SECTION("longer than it may be")
  {
    reader.list(items, sizeof(seven) - 1);
    CHECK(items.empty());
    CHECK(reader.failed());
  }
}

TEST_CASE("a scene's empty message has no kind", "[deferred][splice][wire]")
{
  std::vector<uint8_t> bytes(sizeof(uint32_t), 0);
  Writer next(bytes, Kind::frame);
  next.finish();
  auto messages = messagesOf(bytes);
  REQUIRE(messages.size() == 2);
  Reader reader(messages[0]);
  CHECK(reader.pod<Kind>() != Kind::frame);
  CHECK(reader.failed());
}

TEST_CASE("a scene's blobs are aligned wherever they lie", "[deferred][wire]")
{
  for (size_t ahead = 0; ahead < 8; ahead++)
  {
    std::vector<uint8_t> bytes;
    Writer message(bytes, Kind::frame);
    const uint8_t blobs[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    message.bytes(blobs, ahead);
    for (uint8_t blob : blobs)
    {
      message.pod(blob);
    }
    message.finish();
    Reader reader(messagesOf(bytes)[0]);
    reader.pod<Kind>();
    reader.bytes();
    std::vector<uint64_t> held;
    rive::Span<const uint8_t> read = reader.blobs(sizeof(blobs), held);
    CHECK(reader.whole());
    CHECK(reinterpret_cast<uintptr_t>(read.data()) % 8 == 0);
    CHECK(std::equal(read.begin(), read.end(), blobs, blobs + sizeof(blobs)));
    CHECK(reader.blobs(1, held).empty());
    CHECK(reader.failed());
  }
}
