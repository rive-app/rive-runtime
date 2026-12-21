/*
 * Copyright 2026 Rive
 */

// Ore's device cases as a tool a browser loads, since the unit test binary
// reaches no WebGPU device.

#define CATCH_CONFIG_RUNNER
#include <catch.hpp>

#include "common/rive_wasm_app.hpp"
#include "common/tcp_client.hpp"
#include "common/test_harness.hpp"
#include "unit_tests/renderer/ore_test_backends.hpp"

#include <cstdlib>
#include <cstring>
#include <emscripten/emscripten.h>
#include <string>

// The page calls this for an error its script threw, which would else leave
// the server waiting on a run that has stopped.
extern "C" EMSCRIPTEN_KEEPALIVE void ore_tests_page_failed(const char* why)
{
  TestHarness::Instance().onApplicationCrash(why);
}

// An address spells a quote or a bracket as % and two hex digits.
static std::string unescaped(const std::string& text)
{
  std::string plain;
  for (size_t i = 0; i < text.size(); ++i)
  {
    if (text[i] == '%' && i + 2 < text.size())
    {
      plain += static_cast<char>(
          strtol(text.substr(i + 1, 2).c_str(), nullptr, 16));
      i += 2;
    }
    else
    {
      plain += text[i];
    }
  }
  return plain;
}

int rive_wasm_main(int argc, const char* const* argv)
{
  // The page's arguments are split at every space, so the filter is all that
  // follows --match.
  std::string filter;
  for (int i = 1; i < argc; ++i)
  {
    if (strcmp(argv[i], "--test_harness") == 0 && i + 1 < argc)
    {
      TestHarness::Instance().init(TCPClient::Connect(argv[++i]), 0);
    }
    else if (strcmp(argv[i], "--backend") == 0 && i + 1 < argc)
    {
      // A page has no environment for its lane to set, and a backend that
      // does not start would pass by skipping.
      const TestingWindow::Backend backend = TestingWindow::ParseBackend(
          argv[++i],
          &ore_test::backendParams());
      setenv(
          "RIVE_ORE_REQUIRE_BACKENDS",
          TestingWindow::BackendName(backend),
          1);
    }
    else if (strcmp(argv[i], "--match") == 0)
    {
      while (++i < argc)
      {
        filter += filter.empty() ? "" : " ";
        filter += argv[i];
      }
    }
  }

  Catch::Session session;
  session.configData().testsOrTags.push_back(
      filter.empty() ? "[ore]" : unescaped(filter));
  const int failed = session.run();
  if (failed != 0)
  {
    // The server has no other way to learn how a page's run ended.
    TestHarness::Instance().onApplicationCrash("ore cases failed");
  }
  TestHarness::Instance().shutdown();
  EM_ASM(if (window && window.close) window.close(););
  return failed;
}
