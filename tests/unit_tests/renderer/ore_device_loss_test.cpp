/*
 * Copyright 2026 Rive
 */

// A script records into a session, and whoever finds a device gone notes it
// on the device. GPU free.

#include "rive/renderer/cmd/deferred_session.hpp"
#include "rive/renderer/render_context.hpp"
#include "common/render_context_null.hpp"

#include <catch.hpp>

using namespace rive;
using namespace rive::cmd;
using namespace rive::gpu;

#if defined(RIVE_DEFERRED_ORE) && defined(RIVE_CANVAS)
TEST_CASE("a session hears of a loss noted on its device", "[ore][cmd]")
{
  auto device = RenderContextNULL::MakeContext();
  DeferredSession session(ore::ReplayCaps{});
  session.bindRenderContext(device.get());
  CHECK(!session.oreContext().deviceLost());

  device->deviceLoss()->note(ore::DeviceLostReason::destroyed, "gone");
  // A second note changes nothing.
  device->deviceLoss()->note(ore::DeviceLostReason::unknown, "again");
  CHECK(session.oreContext().deviceLost());
  CHECK(
      session.oreContext().deviceLoss()->reason() ==
      ore::DeviceLostReason::destroyed);

  // Lost for good, whatever it is bound to next.
  session.bindRenderContext(nullptr);
  CHECK(session.oreContext().deviceLost());
}

TEST_CASE(
    "a session hears nothing of a device it let go of before the loss",
    "[ore][cmd]")
{
  auto device = RenderContextNULL::MakeContext();
  DeferredSession session(ore::ReplayCaps{});
  session.bindRenderContext(device.get());
  session.bindRenderContext(nullptr);
  device->deviceLoss()->note(ore::DeviceLostReason::unknown, "gone");
  CHECK(!session.oreContext().deviceLost());
}

TEST_CASE(
    "a session hears of a loss it had not asked about when it let go",
    "[ore][cmd]")
{
  auto device = RenderContextNULL::MakeContext();
  DeferredSession session(ore::ReplayCaps{});
  session.bindRenderContext(device.get());
  device->deviceLoss()->note(ore::DeviceLostReason::destroyed, "gone");
  session.bindRenderContext(nullptr);
  CHECK(session.oreContext().deviceLost());
  CHECK(
      session.oreContext().deviceLoss()->reason() ==
      ore::DeviceLostReason::destroyed);
}

TEST_CASE("a loss noted on a session leaves its device alone", "[ore][cmd]")
{
  auto device = RenderContextNULL::MakeContext();
  DeferredSession session(ore::ReplayCaps{});
  session.bindRenderContext(device.get());
  session.oreContext().noteDeviceLost(ore::DeviceLostReason::unknown);
  CHECK(session.oreContext().deviceLost());
  CHECK(!device->deviceLoss()->lost());
}
#endif
