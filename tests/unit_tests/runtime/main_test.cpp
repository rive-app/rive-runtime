// The only purpose of this file is to DEFINE the catch config so it can include
// main()

#define CATCH_CONFIG_MAIN // This tells Catch to provide a main() - only do this
                          // in one cpp file
#include <catch.hpp>

#include "rive/renderer/scoped_autorelease_pool.hpp"
#include <optional>

// Metal's autoreleased command buffers keep their queue alive, and the driver
// reports a leak once enough queues pile up.
struct AutoreleasePoolPerTestCase : Catch::TestEventListenerBase
{
  using TestEventListenerBase::TestEventListenerBase;

  void testCaseStarting(const Catch::TestCaseInfo&) override
  {
    m_pool.emplace();
  }

  void testCaseEnded(const Catch::TestCaseStats&) override { m_pool.reset(); }

  std::optional<rive::gpu::ScopedAutoreleasePool> m_pool;
};
CATCH_REGISTER_LISTENER(AutoreleasePoolPerTestCase)
