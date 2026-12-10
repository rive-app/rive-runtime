#include "catch.hpp"
#include "scripting_test_utilities.hpp"
#include "rive/animation/linear_animation_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/constraints/scrolling/scroll_constraint.hpp"
#include "rive/drawable.hpp"
#include "rive/drawing_pass.hpp"
#include "rive/layout_component.hpp"
#include "rive/lua/rive_lua_libs.hpp"
#include "rive/nested_artboard.hpp"
#include "rive/scripted/scripted_transition.hpp"
#include "rive/shapes/shape.hpp"
#include "rive/viewmodel/viewmodel_instance_number.hpp"
#include "rive_file_reader.hpp"
#include "utils/no_op_factory.hpp"
#include "utils/no_op_renderer.hpp"
#include "utils/serializing_factory.hpp"
#include "rive/shapes/paint/shape_paint.hpp"
#include <map>
#include <vector>

using namespace rive;

namespace
{
// Records draws by which of the instance's paints they use, so draws of two
// instances of one artboard compare, and the opacity each drew at.
struct PaintRecorder : public NoOpRenderer
{
  std::map<RenderPaint*, int> ids;
  // The pass each paint's drawable was set to.
  std::map<int, int> passes;
  std::vector<int> draws;
  std::vector<float> opacities;
  std::vector<float> opacityStack = {1.0f};
  void save() override { opacityStack.push_back(opacityStack.back()); }
  void restore() override { opacityStack.pop_back(); }
  void modulateOpacity(float opacity) override
  {
    opacityStack.back() *= opacity;
  }
  void drawPath(RenderPath*, RenderPaint* paint) override
  {
    auto id = ids.find(paint);
    draws.push_back(id == ids.end() ? -1 : id->second);
    opacities.push_back(opacityStack.back());
  }
};

// Calls `function(artboard, renderer)` with a fresh instance whose drawables
// are spread over passes -1, 0 and 1.
int callWithPasses(
    ScriptingTest& vm,
    File* file,
    PaintRecorder* renderer,
    const char* function)
{
  auto instance = file->artboard()->instance();
  int id = 0;
  for (auto object : instance->objects())
  {
    if (object != nullptr && object->is<ShapePaint>())
    {
      renderer->ids[object->as<ShapePaint>()->renderPaint()] = id++;
    }
  }
  int index = 0;
  for (auto drawable : instance->find<Drawable>())
  {
    if (drawable != instance.get())
    {
      drawable->drawingPass((index++ % 3) - 1);
    }
  }
  for (auto object : instance->objects())
  {
    if (object == nullptr || !object->is<ShapePaint>())
    {
      continue;
    }
    auto paint = object->as<ShapePaint>();
    Component* owner = paint->parent();
    while (owner != nullptr && !owner->is<Drawable>())
    {
      owner = owner->parent();
    }
    // The artboard's own paints draw in its pass, 0 at the root.
    if (owner != nullptr)
    {
      renderer->passes
          [renderer->ids[paint->renderPaint()]] = owner == instance.get()
                                                      ? 0
                                                      : owner->as<Drawable>()
                                                            ->drawingPass();
    }
  }
  lua_State* L = vm.state();
  lua_getglobal(L, function);
  lua_newrive<ScriptedArtboard>(
      L,
      L,
      file,
      std::move(instance),
      nullptr,
      nullptr);
  auto scriptedRenderer = lua_newrive<ScriptedRenderer>(L, renderer);
  int status = lua_pcall(L, 2, 0, 0);
  scriptedRenderer->end();
  return status;
}

// assets/drawing_passes.riv (source: assets/rml/drawing_passes/) fills each
// square with a color of its own.
constexpr ColorInt kBound = 0xFFE04040;
constexpr ColorInt kKeyed = 0xFF40C060;
constexpr ColorInt kRaised = 0xFF4060E0;
constexpr ColorInt kCover = 0xFF4060E0;
constexpr ColorInt kBase = 0xFF808080;
constexpr ColorInt kInnerHigh = 0xFFF0C040;
constexpr ColorInt kInnerMid = 0xFFC040F0;
constexpr ColorInt kInnerLow = 0xFF40F0F0;
constexpr ColorInt kPlain = 0xFF202020;

class ColorPaint : public RenderPaint
{
public:
  ColorInt value = 0;
  void color(ColorInt color) override { value = color; }
  void style(RenderPaintStyle) override {}
  void thickness(float) override {}
  void join(StrokeJoin) override {}
  void cap(StrokeCap) override {}
  void blendMode(BlendMode) override {}
  void shader(rcp<RenderShader>) override {}
  void shaderTransform(const Mat2D&) override {}
  void invalidateStroke() override {}
  void feather(float) override {}
  void modulatedImage(const RenderImage*, ImageSampler, const Mat2D&) override
  {}
};

// Paints that remember their color, in the instances scripts make too.
class ColorFactory : public NoOpFactory
{
public:
  rcp<RenderPaint> makeRenderPaint() override { return make_rcp<ColorPaint>(); }
};

// The colors a draw of the artboard fills, in order.
std::vector<ColorInt> colorsDrawn(Artboard* artboard)
{
  struct Recorder : public NoOpRenderer
  {
    std::vector<ColorInt> colors;
    void drawPath(RenderPath*, RenderPaint* paint) override
    {
      colors.push_back(static_cast<ColorPaint*>(paint)->value);
    }
  } recorder;
  artboard->draw(&recorder);
  return recorder.colors;
}

void settle(Artboard* artboard)
{
  for (int i = 0; i < 4; i++)
  {
    artboard->advance(0.0f);
  }
}

// Authored with its default view model bound, settled.
std::unique_ptr<ArtboardInstance> authored(
    File* file,
    rcp<ViewModelInstance>& viewModelInstance)
{
  auto artboard = file->artboardNamed("Authored");
  REQUIRE(artboard != nullptr);
  viewModelInstance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(viewModelInstance != nullptr);
  artboard->bindViewModelInstance(viewModelInstance);
  settle(artboard.get());
  return artboard;
}

void applyAt(LinearAnimationInstance* animation, Artboard* artboard, float time)
{
  animation->time(time);
  animation->apply();
  artboard->advance(0.0f);
}
} // namespace

TEST_CASE(
    "a script draws an artboard's drawing passes one at a time",
    "[scripting][drawing_pass]")
{
  ScriptingTest vm(R"(
passes = ""
function whole(artboard: Artboard, renderer: Renderer)
    artboard:advance(0)
    artboard:draw(renderer)
end
function onePassAtATime(artboard: Artboard, renderer: Renderer)
    artboard:advance(0)
    for _, pass in artboard:drawingPasses() do
        passes ..= pass .. " "
        artboard:drawPass(renderer, pass)
    end
end
function outOfRange(artboard: Artboard, renderer: Renderer)
    artboard:drawPass(renderer, 16)
end
)");
  lua_State* L = vm.state();
  auto file = ReadRiveFile(
      "assets/clipping_and_draw_order.riv",
      vm.serializer());
  REQUIRE(file->artboard() != nullptr);

  PaintRecorder whole;
  REQUIRE(callWithPasses(vm, file.get(), &whole, "whole") == LUA_OK);
  PaintRecorder byPass;
  REQUIRE(callWithPasses(vm, file.get(), &byPass, "onePassAtATime") == LUA_OK);
  lua_getglobal(L, "passes");
  CHECK(std::string(lua_tostring(L, -1)) == "-1 0 1 ");
  lua_pop(L, 1);
  // A whole draw already draws pass by pass.
  REQUIRE(!whole.draws.empty());
  CHECK(byPass.draws == whole.draws);

  PaintRecorder none;
  CHECK(callWithPasses(vm, file.get(), &none, "outOfRange") == LUA_ERRRUN);
  lua_pop(L, 1);
}

TEST_CASE(
    "a script tints one drawing pass of an artboard",
    "[scripting][drawing_pass]")
{
  ScriptingTest vm(R"(
function whole(artboard: Artboard, renderer: Renderer)
    artboard:advance(0)
    artboard:draw(renderer)
end
function tinted(artboard: Artboard, renderer: Renderer)
    artboard:advance(0)
    for _, pass in artboard:drawingPasses() do
        if pass == 1 then
            renderer:save()
            renderer:modulateOpacity(0.5)
            artboard:drawPass(renderer, pass)
            renderer:restore()
        else
            artboard:drawPass(renderer, pass)
        end
    end
end
)");
  auto file = ReadRiveFile(
      "assets/clipping_and_draw_order.riv",
      vm.serializer());
  REQUIRE(file->artboard() != nullptr);

  PaintRecorder whole;
  REQUIRE(callWithPasses(vm, file.get(), &whole, "whole") == LUA_OK);
  PaintRecorder tinted;
  REQUIRE(callWithPasses(vm, file.get(), &tinted, "tinted") == LUA_OK);
  REQUIRE(tinted.draws == whole.draws);
  REQUIRE(tinted.opacityStack.size() == 1);

  // Pass 1 draws at half its opacity, everything else as it was.
  int inPassOne = 0;
  for (size_t i = 0; i < tinted.draws.size(); i++)
  {
    INFO("draw " << i);
    auto pass = tinted.passes.find(tinted.draws[i]);
    REQUIRE(pass != tinted.passes.end());
    if (pass->second == 1)
    {
      inPassOne++;
      CHECK(tinted.opacities[i] == whole.opacities[i] * 0.5f);
    }
    else
    {
      CHECK(tinted.opacities[i] == whole.opacities[i]);
    }
  }
  CHECK(inPassOne > 0);
  CHECK(inPassOne < (int)tinted.draws.size());
}

TEST_CASE(
    "a file's drawing passes are read, keyed and bound",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &factory);
  rcp<ViewModelInstance> viewModelInstance;
  auto artboard = authored(file.get(), viewModelInstance);
  auto raised = artboard->find<Shape>("Raised");
  auto bound = artboard->find<Shape>("Bound");
  auto keyed = artboard->find<Shape>("Keyed");
  REQUIRE(raised != nullptr);
  REQUIRE(bound != nullptr);
  REQUIRE(keyed != nullptr);
  CHECK(raised->drawingPass() == 1);
  CHECK(keyed->drawingPass() == drawing_pass::autoValue);

  // Bound is at the view model's -2, Keyed in pass 0 until Lift applies, and
  // the instance's squares in passes 2, 0 and -1.
  CHECK(bound->resolvedDrawingPass() == -2);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kInnerLow,
                                         kBase,
                                         kInnerMid,
                                         kKeyed,
                                         kRaised,
                                         kInnerHigh,
                                     });

  // Lift keys pass 2 at frame 0, then holds -1 from frame 30.
  auto lift = artboard->animationNamed("Lift");
  REQUIRE(lift != nullptr);
  applyAt(lift.get(), artboard.get(), 0.0f);
  CHECK(keyed->resolvedDrawingPass() == 2);
  const std::vector<ColorInt> lifted = {
      kBound,
      kInnerLow,
      kBase,
      kInnerMid,
      kRaised,
      kInnerHigh,
      kKeyed,
  };
  CHECK(colorsDrawn(artboard.get()) == lifted);
  applyAt(lift.get(), artboard.get(), 0.25f);
  CHECK(colorsDrawn(artboard.get()) == lifted);
  applyAt(lift.get(), artboard.get(), 0.5f);
  CHECK(keyed->resolvedDrawingPass() == -1);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kInnerLow,
                                         kKeyed,
                                         kBase,
                                         kInnerMid,
                                         kRaised,
                                         kInnerHigh,
                                     });

  // A bound number rounds to a pass, and clamps to the range.
  auto pass = viewModelInstance->propertyValue("pass");
  REQUIRE(pass != nullptr);
  pass->as<ViewModelInstanceNumber>()->propertyValue(2.6f);
  settle(artboard.get());
  CHECK(bound->resolvedDrawingPass() == 3);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kInnerLow,
                                         kKeyed,
                                         kBase,
                                         kInnerMid,
                                         kRaised,
                                         kInnerHigh,
                                         kBound,
                                     });
  pass->as<ViewModelInstanceNumber>()->propertyValue(40.0f);
  settle(artboard.get());
  CHECK(bound->resolvedDrawingPass() == drawing_pass::max);
}

TEST_CASE("drawing passes in a file", "[scripting][drawing_pass][silver]")
{
  SerializingFactory silver;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &silver);
  rcp<ViewModelInstance> viewModelInstance;
  auto artboard = authored(file.get(), viewModelInstance);
  silver.frameSize(artboard->width(), artboard->height());
  auto renderer = silver.makeRenderer();
  artboard->draw(renderer.get());

  auto lift = artboard->animationNamed("Lift");
  REQUIRE(lift != nullptr);
  for (float time : {0.0f, 0.5f})
  {
    silver.addFrame();
    applyAt(lift.get(), artboard.get(), time);
    artboard->draw(renderer.get());
  }

  silver.addFrame();
  viewModelInstance->propertyValue("pass")
      ->as<ViewModelInstanceNumber>()
      ->propertyValue(3.0f);
  settle(artboard.get());
  artboard->draw(renderer.get());

  CHECK(silver.matches("drawing_passes"));
}

TEST_CASE(
    "a scripted transition draws its child by pass, and whole in flight",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &factory);
  auto artboard = file->artboardNamed("Transition");
  REQUIRE(artboard != nullptr);
  auto machine = artboard->defaultStateMachine();
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.0f);
  auto transition = artboard->find<ScriptedTransition>("Switch");
  auto plain = artboard->find<NestedArtboard>("B");
  REQUIRE(transition != nullptr);
  REQUIRE(plain != nullptr);

  // Idle on A, whose squares sit in passes -1, 0 and 2 around the cover.
  CHECK(
      artboard->contentDrawingPasses() ==
      (drawing_pass::bit(-1) | drawing_pass::bit(0) | drawing_pass::bit(2)));
  CHECK(
      colorsDrawn(artboard.get()) ==
      std::vector<ColorInt>{kInnerLow, kInnerMid, kCover, kInnerHigh});

  // In flight, the script composites A and B in the transition's own slot,
  // each in its own pass order, all under the cover. (The artboard's set
  // still holds A's passes: hidden content counts, as hiding it doesn't
  // mark the set.)
  transition->activeComponentId(artboard->idOf(plain));
  machine->advanceAndApply(0.1f);
  CHECK(transition->drawingPasses() == drawing_pass::bit(0));
  CHECK(
      colorsDrawn(artboard.get()) ==
      std::vector<ColorInt>{kInnerLow, kInnerMid, kInnerHigh, kPlain, kCover});

  // Idle on B.
  machine->advanceAndApply(1.0f);
  machine->advanceAndApply(0.0f);
  CHECK(colorsDrawn(artboard.get()) == std::vector<ColorInt>{kPlain, kCover});
}

TEST_CASE(
    "a list transition without a composite keeps its row's passes in flight",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/list_transition_passes.riv", &factory);
  auto artboard = file->artboardNamed("Listed");
  REQUIRE(artboard != nullptr);
  auto viewModelInstance = file->createDefaultViewModelInstance(artboard.get());
  REQUIRE(viewModelInstance != nullptr);
  auto machine = artboard->defaultStateMachine();
  REQUIRE(machine != nullptr);
  machine->bindViewModelInstance(viewModelInstance);
  machine->advanceAndApply(0.0f);
  auto transition = artboard->find<ScriptedTransition>("Rows");
  REQUIRE(transition != nullptr);
  // With no design children, nothing is picked until an index is.
  transition->updateByIndex(0);
  machine->advanceAndApply(0.0f);

  // Idle on the first row, whose squares sit in passes -1, 0 and 2.
  const uint32_t rowPasses = drawing_pass::bit(-1) | drawing_pass::bit(0) |
                             drawing_pass::bit(2);
  CHECK(transition->drawingPasses() == rowPasses);

  // In flight, nothing composites (the script has no draw), so draw() falls
  // back to the second row by pass, as idle: its passes stay, with the
  // transition's own (0). Only the passes: master's ScriptedDrawable::willDraw
  // keeps a transition without a draw from drawing at all.
  transition->updateByIndex(1);
  CHECK(machine->advanceAndApply(0.1f));
  CHECK(transition->drawingPasses() == rowPasses);

  // Idle on the second row.
  machine->advanceAndApply(1.0f);
  machine->advanceAndApply(0.0f);
  CHECK(transition->drawingPasses() == rowPasses);
}

TEST_CASE(
    "a scripted drawable draws an artboard's passes in its own slot",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &factory);
  auto artboard = file->artboardNamed("Probe");
  REQUIRE(artboard != nullptr);
  settle(artboard.get());

  // The instance it draws is its own, so its passes order it there alone,
  // all under the cover in pass 1.
  CHECK(
      artboard->contentDrawingPasses() ==
      (drawing_pass::bit(0) | drawing_pass::bit(1)));
  CHECK(
      colorsDrawn(artboard.get()) ==
      std::vector<ColorInt>{kInnerLow, kInnerMid, kInnerHigh, kCover});
}

TEST_CASE(
    "a scroll view raised above an overlay takes the scroll under it",
    "[scripting][drawing_pass][hittest]")
{
  auto file = ReadRiveFile("assets/drawing_passes.riv");
  auto artboard = file->artboardNamed("Scroll");
  REQUIRE(artboard != nullptr);
  auto machine = artboard->defaultStateMachine();
  REQUIRE(machine != nullptr);
  machine->advanceAndApply(0.0f);
  auto scroll = artboard->find<ScrollConstraint>("Scroll");
  auto viewport = artboard->find<LayoutComponent>("Viewport");
  REQUIRE(scroll != nullptr);
  REQUIRE(viewport != nullptr);

  ScrollEvent wheel;
  wheel.delta = Vec2D(0.0f, -20.0f);
  wheel.phase = ScrollPhase::update;
  wheel.precise = false;
  const Vec2D beside(50.0f, 100.0f);
  const Vec2D underOverlay(150.0f, 100.0f);
  CHECK(machine->hasScrollTargetAt(beside));
  CHECK(!machine->hasScrollTargetAt(underOverlay));
  CHECK(!machine->wantsScroll(underOverlay, wheel));
  CHECK(machine->pointerScroll(underOverlay, wheel) == HitResult::none);
  CHECK(scroll->offsetY() == 0.0f);

  viewport->drawingPass(1);
  machine->advanceAndApply(0.0f);
  CHECK(machine->hasScrollTargetAt(underOverlay));
  CHECK(machine->wantsScroll(underOverlay, wheel));
  CHECK(machine->pointerScroll(underOverlay, wheel) != HitResult::none);
  machine->advanceAndApply(0.0f);
  CHECK(scroll->offsetY() < 0.0f);
}

TEST_CASE(
    "a scoped instance draws its passes in its own slot, relative to it",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &factory);
  rcp<ViewModelInstance> viewModelInstance;
  auto artboard = authored(file.get(), viewModelInstance);
  auto inner = artboard->find<NestedArtboard>("Inner");
  REQUIRE(inner != nullptr);
  auto innerMid = inner->artboardInstance()->find<Shape>("Inner Mid");
  REQUIRE(innerMid != nullptr);

  // The instance's -1, auto and 2 order it within its slot in pass 0.
  inner->scopesDrawingPasses(true);
  artboard->advance(0.0f);
  CHECK(
      artboard->contentDrawingPasses() ==
      (drawing_pass::bit(-2) | drawing_pass::bit(0) | drawing_pass::bit(1)));
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kBase,
                                         kInnerLow,
                                         kInnerMid,
                                         kInnerHigh,
                                         kKeyed,
                                         kRaised,
                                     });

  // Raised to 1, all of it moves to pass 1; inside, auto is still 0.
  inner->drawingPass(1);
  artboard->advance(0.0f);
  CHECK(innerMid->resolvedDrawingPass() == 0);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kBase,
                                         kKeyed,
                                         kInnerLow,
                                         kInnerMid,
                                         kInnerHigh,
                                         kRaised,
                                     });

  // Unscoped, its content takes its place among the scene's passes again,
  // auto inheriting the host's 1.
  inner->scopesDrawingPasses(false);
  artboard->advance(0.0f);
  CHECK(innerMid->resolvedDrawingPass() == 1);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kInnerLow,
                                         kBase,
                                         kKeyed,
                                         kInnerMid,
                                         kRaised,
                                         kInnerHigh,
                                     });
}

TEST_CASE(
    "an artboard that scopes its passes draws them in its host's slot",
    "[scripting][drawing_pass]")
{
  ColorFactory factory;
  auto file = ReadRiveFile("assets/drawing_passes.riv", &factory);
  rcp<ViewModelInstance> viewModelInstance;
  auto artboard = authored(file.get(), viewModelInstance);
  auto inner = artboard->find<NestedArtboard>("Inner");
  REQUIRE(inner != nullptr);
  auto instance = inner->artboardInstance();

  // Set on the hosted artboard, the scope does what the host's would.
  instance->scopesDrawingPasses(true);
  artboard->advance(0.0f);
  CHECK(inner->drawingPasses() == drawing_pass::bit(0));
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kBase,
                                         kInnerLow,
                                         kInnerMid,
                                         kInnerHigh,
                                         kKeyed,
                                         kRaised,
                                     });
  instance->scopesDrawingPasses(false);
  artboard->advance(0.0f);
  CHECK(
      colorsDrawn(artboard.get()) == std::vector<ColorInt>{
                                         kBound,
                                         kInnerLow,
                                         kBase,
                                         kInnerMid,
                                         kKeyed,
                                         kRaised,
                                         kInnerHigh,
                                     });
}
