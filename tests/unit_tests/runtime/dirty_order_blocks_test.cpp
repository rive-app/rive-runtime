#include "rive/animation/state_machine_instance.hpp"
#include "rive/artboard.hpp"
#include "rive/file.hpp"
#include "rive/node.hpp"
#include "rive/shapes/shape.hpp"
#include "rive/transform_component.hpp"
#include "rive_file_reader.hpp"
#include <catch.hpp>

// updateComponents reads the dirt of only the blocks of the dependency order
// that hold some (Artboard::m_dirtyOrder). An order longer than 64 components
// shares each block's bit between several slots, so these use files whose
// default artboard is that long.

TEST_CASE("an update reads only the order blocks holding dirt", "[dirt]")
{
  auto file = ReadRiveFile("assets/car_widgets_v01.riv");
  auto artboard = file->artboardDefault();
  REQUIRE(artboard != nullptr);
  artboard->advance(0.0f);
  artboard->advance(0.0f);

  // The blocks are the smallest power of two that fits the order in 64.
  const size_t orderSize = artboard->dependencyOrder().size();
  const unsigned int blockSize = artboard->dirtyOrderBlockSize();
  REQUIRE(blockSize > 1);
  CHECK(orderSize <= 64 * size_t(blockSize));
  CHECK(orderSize > 32 * size_t(blockSize));

  // Settled: nothing is read.
  uint64_t visits = rive::Artboard::sm_updateComponentVisits.load();
  artboard->advance(0.0f);
  CHECK(rive::Artboard::sm_updateComponentVisits.load() == visits);

  // One shape moved: at most a block is read per component its move dirtied,
  // and far from the whole order.
  auto shapes = artboard->find<rive::Shape>();
  REQUIRE(!shapes.empty());
  rive::Shape* shape = shapes[shapes.size() / 2];
  visits = rive::Artboard::sm_updateComponentVisits.load();
  uint64_t notifications = rive::Artboard::sm_dirtNotifications.load();
  shape->x(shape->x() + 10.0f);
  artboard->advance(0.0f);
  uint64_t visited = rive::Artboard::sm_updateComponentVisits.load() - visits;
  uint64_t notified = rive::Artboard::sm_dirtNotifications.load() -
                      notifications;
  CHECK(visited > 0);
  CHECK(visited <= notified * blockSize);
  CHECK(visited < orderSize);
}

// Moves every seventh node and fades the whole artboard, once on an instance
// that has settled (so only the blocks the changes dirty are read) and once
// on a fresh one before its first update (which updates everything). Both
// have to land in the same place.
static void checkBlocksUpdateLikeEverything(const char* path)
{
  auto file = ReadRiveFile(path);
  auto settled = file->artboardDefault();
  auto fresh = file->artboardDefault();
  REQUIRE(settled != nullptr);
  REQUIRE(fresh != nullptr);
  settled->advance(0.0f);
  settled->advance(0.0f);
  REQUIRE(settled->dirtyOrderBlockSize() > 1);

  auto change = [](rive::ArtboardInstance* artboard) {
    auto nodes = artboard->find<rive::Node>();
    for (size_t i = 0; i < nodes.size(); i += 7)
    {
      nodes[i]->x(nodes[i]->x() + 13.0f);
      nodes[i]->y(nodes[i]->y() - 5.0f);
    }
    artboard->opacity(0.5f);
  };
  change(settled.get());
  change(fresh.get());
  settled->advance(0.0f);
  fresh->advance(0.0f);

  auto settledComponents = settled->find<rive::TransformComponent>();
  auto freshComponents = fresh->find<rive::TransformComponent>();
  REQUIRE(settledComponents.size() == freshComponents.size());
  REQUIRE(!settledComponents.empty());
  for (size_t i = 0; i < settledComponents.size(); i++)
  {
    const rive::Mat2D& a = settledComponents[i]->worldTransform();
    const rive::Mat2D& b = freshComponents[i]->worldTransform();
    for (int j = 0; j < 6; j++)
    {
      CHECK(a[j] == Approx(b[j]).margin(1e-4));
    }
    CHECK(
        settledComponents[i]->renderOpacity() ==
        Approx(freshComponents[i]->renderOpacity()));
  }
}

TEST_CASE("updating only dirty order blocks lands like a full update", "[dirt]")
{
  // Shapes and gradients.
  checkBlocksUpdateLikeEverything("assets/car_widgets_v01.riv");
  // Skins, IK and other constraints.
  checkBlocksUpdateLikeEverything("assets/zombie_skins.riv");
}

// An update that dirties an earlier slot restarts the pass from the first
// marked block. The block it stopped in stays marked, so the rest of that
// block still updates: TESTING builds abort when a settled pass leaves a
// dirty component in an unmarked block. This artboard's data binds restart
// passes in an order of several hundred components.
TEST_CASE("a pass restarted inside an order block still finishes it", "[dirt]")
{
  auto file = ReadRiveFile("assets/data_binding_test.riv");
  auto artboard = file->artboardNamed("artboard-5");
  REQUIRE(artboard != nullptr);
  REQUIRE(artboard->dirtyOrderBlockSize() > 1);
  auto machine = artboard->stateMachineAt(0);
  REQUIRE(machine != nullptr);
  for (int frame = 0; frame < 90; frame++)
  {
    machine->advanceAndApply(1.0f / 60.0f);
  }
  CHECK(!artboard->hasDirt(rive::ComponentDirt::Components));
}
