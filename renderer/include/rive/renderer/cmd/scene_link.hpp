/*
 * Copyright 2026 Rive
 */
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rive::cmd
{
// One end of the byte stream between a scene's host and the child the scene
// runs in: a socket between two processes, shared buffers between a page and
// a Worker.
class SceneLink
{
public:
  struct Bytes
  {
    const uint8_t* data;
    size_t size;
  };

  virtual ~SceneLink() = default;
  // Into the room given, without waiting: how many bytes, 0 once the other
  // end is gone, and -1 when there are none yet.
  virtual ptrdiff_t read(uint8_t* into, size_t room) = 0;
  // What the other end takes without this one waiting: how many bytes, -1
  // once it is gone.
  virtual ptrdiff_t write(const uint8_t* from, size_t size) = 0;
  // Every part, waiting for the other end to take them. False once it is
  // gone.
  virtual bool writeAll(const Bytes* parts, size_t count) = 0;
  // Returns once there is something to read or patience is spent.
  virtual void awaitReadable(std::chrono::microseconds patience) = 0;
};

// A child and its host's end of the stream to it. Destroying it ends the
// child, whatever it is doing.
class SceneChild : public SceneLink
{
public:
  // Starts a child and gives it head then file, megabytes it takes in its
  // own time. Null when none could be made, with file left as it was. A
  // process starts with arguments after its path, the default when empty.
  static std::unique_ptr<SceneChild> start(
      std::vector<uint8_t> head,
      std::vector<uint8_t>& file,
      const std::vector<std::string>& arguments = {});

  // Whether the child has all of head and file, before which nothing else
  // may be written to it.
  virtual bool started() const = 0;
  // What the system knows it by, for a test to see it go.
  virtual int id() const = 0;
};
} // namespace rive::cmd
