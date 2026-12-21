/*
 * Copyright 2026 Rive
 */

#pragma once

#include "common/testing_window.hpp"
#include "gm/ore_gm_helper.hpp"
#include <catch.hpp>
#include <cstddef>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>
#ifdef __APPLE__
#include <dlfcn.h>
#endif

namespace ore_test
{
// Apple's GL is ANGLE since desktop GL caps at 4.1. Elsewhere it is GLFW,
// as our EGL path speaks only ANGLE, which Mesa and Android cannot serve.
constexpr TestingWindow::Backend kGLBackends[] = {
#if defined(__APPLE__)
    TestingWindow::Backend::angle,
#else
    TestingWindow::Backend::gl,
#endif
};

// `TestingWindow::Init` aborts on a backend it cannot bring up rather than
// declining it, which would take every test in the binary with it.
inline bool backendCanStart(TestingWindow::Backend backend)
{
  if (backend == TestingWindow::Backend::gl)
  {
    return getenv("DISPLAY") != nullptr || getenv("WAYLAND_DISPLAY") != nullptr;
  }
#ifdef __APPLE__
  if (backend == TestingWindow::Backend::angle)
  {
    // Held for the process; MakeEGL dlopens it again anyway.
    return dlopen("libEGL.dylib", RTLD_LAZY) != nullptr;
  }
#endif
#if !defined(RIVE_WEBGPU) || RIVE_WEBGPU < 2
  if (backend == TestingWindow::Backend::wgpu)
    return false;
#endif
  return true;
}

// What every case starts its backend with. A lane changes it for a core
// device, one that has only what its backend guarantees.
inline TestingWindow::BackendParams& backendParams()
{
  static TestingWindow::BackendParams params;
  return params;
}

// What a lane must run, from RIVE_ORE_REQUIRE_BACKENDS: names as
// `TestingWindow::BackendName` spells them, with commas between.
inline std::vector<std::string> requiredBackends()
{
  std::vector<std::string> names;
  const char* list = getenv("RIVE_ORE_REQUIRE_BACKENDS");
  std::stringstream stream(list != nullptr ? list : "");
  for (std::string name; std::getline(stream, name, ',');)
    names.push_back(name);
  return names;
}

// Fails the case for a backend its lane requires, which would else skip.
inline void didNotStart(TestingWindow::Backend backend)
{
  const char* name = TestingWindow::BackendName(backend);
  for (const std::string& required : requiredBackends())
  {
    if (required == name)
      FAIL_CHECK(name << " is required on this lane and did not start");
  }
}

// Returns how many backends ran.
template <size_t N>
int runOnBackends(
    const TestingWindow::Backend (&backends)[N],
    void (*scenario)(TestingWindow*))
{
  int ran = 0;
  for (auto backend : backends)
  {
    if (!backendCanStart(backend))
    {
      didNotStart(backend);
      continue;
    }
    auto* window = TestingWindow::Init(
        backend,
        backendParams(),
        TestingWindow::Visibility::headless);
    if (window == nullptr || window->renderContext() == nullptr ||
        !ore_gm::isOreBackendActive())
    {
      TestingWindow::Destroy();
      didNotStart(backend);
      continue;
    }
    INFO("backend " << TestingWindow::BackendName(backend));
    scenario(window);
    ++ran;
    TestingWindow::Destroy();
  }
  return ran;
}
} // namespace ore_test
