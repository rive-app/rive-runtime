#include "rive/assets/script_module_asset.hpp"
#include "rive/simple_array.hpp"
#include <catch.hpp>
#include <string>

using namespace rive;

#if defined(WITH_RIVE_SCRIPTING) && !defined(WITH_RIVE_SCRIPT_LIBRARIES)
TEST_CASE(
    "a runtime built without script libraries refuses a module that links",
    "[scripting]")
{
  // An unsigned header, then a module holding only a rive.link section.
  const uint8_t bytes[] = {0, 0,   'a', 's', 'm', 1,   0,   0,   0,   0,  10,
                           9, 'r', 'i', 'v', 'e', '.', 'l', 'i', 'n', 'k'};
  SimpleArray<uint8_t> data(bytes, sizeof(bytes));
  ScriptModuleAsset asset;
  REQUIRE(asset.decode(data, nullptr));
  CHECK(!asset.awaitsLibraries());
  std::string error;
  CHECK(!asset.link(error));
  CHECK(error.find("built without") != std::string::npos);
}
#endif
