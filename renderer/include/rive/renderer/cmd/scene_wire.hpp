/*
 * Copyright 2026 Rive
 */
#pragma once

#include "rive/span.hpp"
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// What a scene's host and its lane say to each other, as bytes: the same on
// a thread as across a process. Each message is its size, its kind and what
// the kind carries.
namespace rive::cmd::scene_wire
{
enum class Kind : uint8_t
{
  // To the lane. Each batch is a turn, ended by a tick that says what the
  // host wants of it (see Want). Those after tick name an instance first.
  load,
  playing,
  scale,
  // The size of an image of the lane's, once its host has decoded it.
  sized,
  // How a request its file made came out, for a child, which has no
  // network of its own.
  fetched,
  tick,
  open,
  close,
  mirror,
  pointer,
  scroll,
  key,
  text,
  gamepad,
  gamepads,
  resize,
  frameOrigin,
  set,
  advance,
  // From it: one answer a turn, a frame where one was asked for, else an
  // ack of what the turn's input came to.
  loaded,
  frame,
  ack,
  // From a child, whenever its file asks: a request for its host's network
  // to make, and one to give up.
  fetch,
  unfetch,
  // From it at any time: a line of its log.
  log,
};

// What a turn's tick asks of the lane, each more than the one before.
enum class Want : uint8_t
{
  // What the turn's input came to.
  answer,
  // The instances given time advanced too, and nothing drawn.
  step,
  // That, and every instance drawn.
  frame,
};

// Appends one message to out.
class Writer
{
public:
  Writer(std::vector<uint8_t>& out, Kind kind) : m_out(out), m_at(out.size())
  {
    m_out.resize(m_at + sizeof(uint32_t));
    pod(kind);
  }
  // more bytes follow the message without being part of out.
  void finish(size_t more = 0)
  {
    auto size = static_cast<uint32_t>(
        m_out.size() - m_at - sizeof(uint32_t) + more);
    memcpy(m_out.data() + m_at, &size, sizeof(size));
  }

  template <typename T> void pod(const T& value)
  {
    auto at = reinterpret_cast<const uint8_t*>(&value);
    m_out.insert(m_out.end(), at, at + sizeof(T));
  }
  void bytes(const uint8_t* data, size_t size)
  {
    pod(static_cast<uint32_t>(size));
    m_out.insert(m_out.end(), data, data + size);
  }
  void text(const std::string& text)
  {
    bytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
  }
  template <typename T> void list(const std::vector<T>& items)
  {
    bytes(
        reinterpret_cast<const uint8_t*>(items.data()),
        items.size() * sizeof(T));
  }

private:
  std::vector<uint8_t>& m_out;
  size_t m_at;
};

// Both ends are this code, so nothing here doubts what it reads.
class Reader
{
public:
  explicit Reader(const uint8_t* at) : m_at(at) {}

  template <typename T> T pod()
  {
    T value;
    memcpy(&value, m_at, sizeof(T));
    m_at += sizeof(T);
    return value;
  }
  Span<const uint8_t> raw(size_t size)
  {
    const uint8_t* at = m_at;
    m_at += size;
    return Span<const uint8_t>(at, size);
  }
  Span<const uint8_t> bytes() { return raw(pod<uint32_t>()); }
  template <typename T> void list(std::vector<T>& items)
  {
    Span<const uint8_t> data = bytes();
    items.resize(data.size() / sizeof(T));
    if (!items.empty())
    {
      memcpy(items.data(), data.data(), data.size());
    }
  }
  std::string text()
  {
    Span<const uint8_t> data = bytes();
    return std::string(reinterpret_cast<const char*>(data.data()), data.size());
  }

private:
  const uint8_t* m_at;
};

// Calls message with each whole message in size bytes at data, in order,
// and returns how many bytes those it took span: one it answers false to
// stays, with all after it.
template <typename F>
size_t takeMessages(const uint8_t* data, size_t size, F message)
{
  size_t at = 0;
  while (size - at >= sizeof(uint32_t))
  {
    uint32_t length;
    memcpy(&length, data + at, sizeof(length));
    if (size - at - sizeof(length) < length ||
        !message(data + at + sizeof(length)))
    {
      break;
    }
    at += sizeof(length) + length;
  }
  return at;
}
} // namespace rive::cmd::scene_wire
