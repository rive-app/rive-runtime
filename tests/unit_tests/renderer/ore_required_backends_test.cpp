/*
 * Copyright 2026 Rive
 */

// A lane names the backends it must run in RIVE_ORE_REQUIRE_BACKENDS. A case
// of a backend fails when that backend does not start; only this one can fail
// for a name the binary was built without.

#include "ore_test_backends.hpp"

namespace
{
const std::vector<TestingWindow::Backend> kBuilt = {
#if defined(ORE_BACKEND_METAL)
    TestingWindow::Backend::metal,
#endif
#if defined(ORE_BACKEND_VK)
    TestingWindow::Backend::vk,
#endif
#if defined(ORE_BACKEND_D3D11)
    TestingWindow::Backend::d3d,
#endif
#if defined(ORE_BACKEND_D3D12)
    TestingWindow::Backend::d3d12,
#endif
#if defined(ORE_BACKEND_GL)
    ore_test::kGLBackends[0],
#endif
#if defined(ORE_BACKEND_WGPU)
    TestingWindow::Backend::wgpu,
#endif
#if defined(ORE_BACKEND_WGPU) && defined(RIVE_DAWN)
    TestingWindow::Backend::dawn,
#endif
};

void startOnly(TestingWindow*) {}
} // namespace

TEST_CASE("ore runs every backend this lane requires", "[ore]")
{
  for (const std::string& name : ore_test::requiredBackends())
  {
    bool built = false;
    for (auto backend : kBuilt)
    {
      if (name != TestingWindow::BackendName(backend))
        continue;
      built = true;
      const TestingWindow::Backend one[] = {backend};
      ore_test::runOnBackends(one, startOnly);
    }
    if (!built)
      FAIL_CHECK(name << " is required on this lane and is not built in");
  }
}
