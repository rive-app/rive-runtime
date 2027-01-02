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
  // Ahead of load on Android, whose child can read no cache of them.
  compiled,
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
  instanceScale,
  placed,
  set,
  advance,
  canLockPointer,
  pointerLockChanged,
  deviceScale,
  // What the host's headset says this turn, for a lane granted it.
  xr,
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

// The size a message says it has, which comes before it.
inline uint32_t sizeOf(const uint8_t* message)
{
  uint32_t size;
  memcpy(&size, message - sizeof(size), sizeof(size));
  return size;
}

// Reads one message and never past its end. A read that would gives zeros
// or nothing and fails the reader: whoever acts on the message asks first.
class Reader
{
public:
  // message is one takeMessages found whole.
  explicit Reader(const uint8_t* message)
      : m_at(message)
      , m_end(message + sizeOf(message))
  {}

  bool failed() const { return m_failed; }
  // Whether it was read to its end and no further, as its writer wrote it.
  bool whole() const { return !m_failed && m_at == m_end; }

  template <typename T> T pod()
  {
    T value{};
    Span<const uint8_t> data = raw(sizeof(T));
    if (!data.empty())
    {
      memcpy(&value, data.data(), sizeof(T));
    }
    return value;
  }
  Span<const uint8_t> raw(size_t size)
  {
    if (size > left())
    {
      m_failed = true;
      m_at = m_end;
      return Span<const uint8_t>();
    }
    const uint8_t* at = m_at;
    m_at += size;
    return Span<const uint8_t>(at, size);
  }
  // Arrays are read out of a stream's blobs in place, which faults on 32 bit
  // ARM unless they are aligned: copied into held when they are not.
  Span<const uint8_t> blobs(size_t size, std::vector<uint64_t>& held)
  {
    Span<const uint8_t> data = raw(size);
    if (reinterpret_cast<uintptr_t>(data.data()) % sizeof(uint64_t) == 0)
    {
      return data;
    }
    held.resize((data.size() + sizeof(uint64_t) - 1) / sizeof(uint64_t));
    memcpy(held.data(), data.data(), data.size());
    return Span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(held.data()),
        data.size());
  }
  Span<const uint8_t> bytes() { return raw(pod<uint32_t>()); }
  // How many items of at least each bytes follow: none, failing the reader,
  // when the message has no room for that many.
  uint32_t count(size_t each)
  {
    auto items = pod<uint32_t>();
    if (items > left() / each)
    {
      m_failed = true;
      return 0;
    }
    return items;
  }
  // Copied, so one of more than most bytes fails the reader instead.
  template <typename T> void list(std::vector<T>& items, size_t most)
  {
    Span<const uint8_t> data = bytes();
    if (data.size() > most)
    {
      m_failed = true;
      m_at = m_end;
      return;
    }
    items.resize(data.size() / sizeof(T));
    if (!items.empty())
    {
      memcpy(items.data(), data.data(), items.size() * sizeof(T));
    }
  }
  std::string text()
  {
    Span<const uint8_t> data = bytes();
    return data.empty() ? std::string()
                        : std::string(
                              reinterpret_cast<const char*>(data.data()),
                              data.size());
  }

private:
  size_t left() const { return static_cast<size_t>(m_end - m_at); }

  const uint8_t* m_at;
  const uint8_t* m_end;
  bool m_failed = false;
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
    const uint8_t* next = data + at + sizeof(uint32_t);
    uint32_t length = sizeOf(next);
    if (size - at - sizeof(length) < length || !message(next))
    {
      break;
    }
    at += sizeof(length) + length;
  }
  return at;
}
} // namespace rive::cmd::scene_wire
