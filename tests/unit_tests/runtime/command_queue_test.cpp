/*
 * Copyright 2025 Rive
 */

#include "rive/animation/state_machine_input_instance.hpp"
#include "rive/animation/state_machine_instance.hpp"
#include "rive/animation/listener_types/listener_input_type_pointer_button.hpp"
#include "rive/animation/state_machine_listener.hpp"
#include "rive/command_queue.hpp"
#include "rive/command_server.hpp"
#include "rive/file.hpp"
#include "rive/input/gamepad_batch.hpp"
#include "rive/input/gamepad_snapshot.hpp"
#include "rive/input/standard_gamepad.hpp"
#include "rive/text/text_input.hpp"
#include "rive/semantic/semantic_role.hpp"
#include "rive/semantic/semantic_state.hpp"
#include "rive/semantic/semantic_trait.hpp"
#include "common/render_context_null.hpp"
#include <algorithm>
#include <fstream>
#include <optional>

namespace rive
{
bool operator==(const ViewModelEnum& left, const ViewModelEnum& right)
{
  if (left.name != right.name ||
      left.enumerants.size() != right.enumerants.size())
    return false;

  for (int i = 0; i < left.enumerants.size(); ++i)
  {
    if (left.enumerants[i] != right.enumerants[i])
      return false;
  }

  return true;
}
bool operator!=(const ViewModelEnum& left, const ViewModelEnum& right)
{
  return !(left == right);
}
bool operator==(const PropertyData& l, const PropertyData& r)
{
  return l.name == r.name && l.type == r.type;
}
bool operator==(
    const CommandQueue::FileListener::ViewModelPropertyData& l,
    const CommandQueue::FileListener::ViewModelPropertyData& r)
{
  return l.name == r.name && l.type == r.type && l.metaData == r.metaData;
}
bool operator!=(
    const CommandQueue::FileListener::ViewModelPropertyData& l,
    const CommandQueue::FileListener::ViewModelPropertyData& r)
{
  return !(l == r);
}
bool operator==(
    const CommandQueue::FileListener::FileAssetData& l,
    const CommandQueue::FileListener::FileAssetData& r)
{
  return l.name == r.name && l.uniqueName == r.uniqueName &&
         l.assetID == r.assetID && l.cdnUUID == r.cdnUUID &&
         l.cdnBaseURL == r.cdnBaseURL && l.fileExtension == r.fileExtension &&
         l.type == r.type;
}
bool operator!=(
    const CommandQueue::FileListener::FileAssetData& l,
    const CommandQueue::FileListener::FileAssetData& r)
{
  return !(l == r);
}
} // namespace rive

template <typename t, size_t arraySize>
bool operator==(
    const std::vector<t>& left,
    const std::array<t, arraySize>& right)
{
  if (left.size() != arraySize)
    return false;

  for (int i = 0; i < left.size(); ++i)
  {
    if (left[i] != right[i])
      return false;
  }

  return true;
}

template <typename t>
bool operator==(const std::vector<t>& left, const std::vector<t>& right)
{
  if (left.size() != right.size())
    return false;

  for (int i = 0; i < left.size(); ++i)
  {
    if (left[i] != right[i])
      return false;
  }

  return true;
}

#include "catch.hpp"
#include "malformed_deferred_artboard.hpp"
#include <rive/assets/audio_asset.hpp>
#include <rive/assets/blob_asset.hpp>
#include <rive/assets/file_asset.hpp>
#include <rive/assets/font_asset.hpp>
#include <rive/assets/image_asset.hpp>
#include <rive/assets/script_asset.hpp>

// MSVC compiles the unit tests as C++20, where u8 literals are char8_t.
#define U8(literal) reinterpret_cast<const char*>(u8##literal)

using namespace rive;

static void server_thread(rcp<CommandQueue> commandQueue)
{
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(std::move(commandQueue), nullContext.get());
  server.serveUntilDisconnect();
}

static void wait_for_server(CommandQueue* commandQueue)
{
  std::mutex mutex;
  std::condition_variable cv;
  bool complete = false;
  std::unique_lock<std::mutex> lock(mutex);
  commandQueue->runOnce([&](CommandServer*) {
    std::unique_lock<std::mutex> serverLock(mutex);
    complete = true;
    cv.notify_one();
  });
  while (!complete)
    cv.wait(lock);
}

class TestPODStream : public RefCnt<TestPODStream>
{
public:
  static constexpr int MAG_NUMBER = 0x99;
  int m_number = MAG_NUMBER;
};

TEST_CASE("POD Stream RCP", "[PODStream]")
{
  PODStream stream;
  rcp<TestPODStream> t1 = make_rcp<TestPODStream>();
  TestPODStream* orig = t1.get();
  stream << t1;

  CHECK(t1.get() != nullptr);
  CHECK(t1.get() == orig);

  rcp<TestPODStream> t2;
  stream >> t2;
  CHECK(t2.get() == orig);
  CHECK(t2->m_number == TestPODStream::MAG_NUMBER);

  rcp<TestPODStream> t3;
  stream << t3;
  rcp<TestPODStream> t4;
  stream >> t4;
  CHECK(t4.get() == nullptr);
}

TEST_CASE("file decoding policy is per load", "[CommandQueue]")
{
  std::ifstream stream("assets/two_artboards.riv", std::ios::binary);
  std::vector<uint8_t> bytes(std::istreambuf_iterator<char>(stream), {});
  REQUIRE(!bytes.empty());

  auto commandQueue = make_rcp<CommandQueue>();
  const bool deferDefaultArtboard = GENERATE(false, true);
  FileImportOptions options;
  options.deferDecoding = true;
  options.testing_deferDefaultArtboard = deferDefaultArtboard;

  FileHandle defaultFile = commandQueue->loadFile(bytes);
  FileHandle deferredFile = commandQueue->loadFile(
      bytes,
      nullptr,
      1,
#ifdef WITH_RIVE_SCRIPTING
      nullptr,
#endif
      options);
  // Change the caller's options before the server starts to verify snapshot
  // ownership.
  options = {};
  FileHandle eagerFile = commandQueue->loadFile(
      bytes,
      nullptr,
      2,
#ifdef WITH_RIVE_SCRIPTING
      nullptr,
#endif
      options);

  std::thread serverThread(server_thread, commandQueue);

  commandQueue->runOnce([=](CommandServer* server) {
    for (auto handle : {defaultFile, deferredFile, eagerFile})
    {
      auto file = server->getFile(handle);
      CHECK(file != nullptr);
      if (file == nullptr)
        continue;
      CHECK(file->artboardCount() == 2);
      if (file->artboardCount() != 2)
        continue;
      CHECK(file->artboardHeader(1)->name() == "One");
      CHECK(
          file->artboardHeader(0)->hasDeferredBody() ==
          (handle == deferredFile && deferDefaultArtboard));
      CHECK(
          file->artboardHeader(1)->hasDeferredBody() ==
          (handle == deferredFile));
    }
  });

  // Instancing consumes only this file's deferred body, on the server thread.
  ArtboardHandle artboard = commandQueue->instantiateArtboardNamed(
      deferredFile,
      "One");
  commandQueue->runOnce([=](CommandServer* server) {
    auto instance = server->getArtboardInstance(artboard);
    CHECK(instance != nullptr);
    if (instance != nullptr)
      CHECK(instance->name() == "One");
    auto file = server->getFile(deferredFile);
    if (file != nullptr && file->artboardCount() == 2)
      CHECK_FALSE(file->artboardHeader(1)->hasDeferredBody());
  });

  commandQueue->deleteArtboard(artboard);
  commandQueue->deleteFile(defaultFile);
  commandQueue->deleteFile(deferredFile);
  commandQueue->deleteFile(eagerFile);
  commandQueue->disconnect();
  serverThread.join();
}

// Records which artboard requests a file answered with an artboard and which
// with an error.
class TestArtboardOutcomeListener : public CommandQueue::FileListener
{
public:
  void onArtboardInstantiated(
      const FileHandle,
      uint64_t requestId,
      ArtboardHandle) override
  {
    m_instantiatedRequestIds.push_back(requestId);
  }

  void onFileError(const FileHandle, uint64_t requestId, std::string) override
  {
    m_errorRequestIds.push_back(requestId);
  }

  std::vector<uint64_t> m_instantiatedRequestIds;
  std::vector<uint64_t> m_errorRequestIds;
};

TEST_CASE(
    "an artboard that fails to decode reports a file error",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestArtboardOutcomeListener listener;
  FileImportOptions options;
  options.deferDecoding = true;
  FileHandle file = commandQueue->loadFile(
      lazy_decode_test::meshWithoutIndices(),
      &listener,
      1,
#ifdef WITH_RIVE_SCRIPTING
      nullptr,
#endif
      options);

  // "first" nests "second", whose deferred body fails to decode. The host
  // still instances, with its nested artboard empty.
  ArtboardHandle first = commandQueue->instantiateArtboardNamed(
      file,
      "first",
      nullptr,
      2);
  // "second" itself is reported as an error rather than an empty artboard,
  // and again on every later request.
  ArtboardHandle second = commandQueue->instantiateArtboardNamed(
      file,
      "second",
      nullptr,
      3);
  ArtboardHandle secondAgain = commandQueue->instantiateArtboardNamed(
      file,
      "second",
      nullptr,
      4);

  commandQueue->runOnce([=](CommandServer* server) {
    CHECK(server->getArtboardInstance(first) != nullptr);
    // A failed artboard is never stored.
    CHECK(server->getArtboardInstance(second) == nullptr);
    CHECK(server->getArtboardInstance(secondAgain) == nullptr);
  });

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(listener.m_instantiatedRequestIds == std::vector<uint64_t>{2});
  CHECK(listener.m_errorRequestIds == std::vector<uint64_t>{3, 4});

  commandQueue->deleteArtboard(first);
  commandQueue->deleteFile(file);
  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("artboard management", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/two_artboards.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  commandQueue->runOnce([fileHandle](CommandServer* server) {
    CHECK(fileHandle != RIVE_NULL_HANDLE);
    CHECK(server->getFile(fileHandle) != nullptr);
  });

  ArtboardHandle artboardHandle1 = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "One");
  ArtboardHandle artboardHandle2 = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Two");
  ArtboardHandle artboardHandle3 = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Three");
  commandQueue->runOnce([artboardHandle1, artboardHandle2, artboardHandle3](
                            CommandServer* server) {
    CHECK(artboardHandle1 != RIVE_NULL_HANDLE);
    CHECK(server->getArtboardInstance(artboardHandle1) != nullptr);
    CHECK(artboardHandle2 != RIVE_NULL_HANDLE);
    CHECK(server->getArtboardInstance(artboardHandle2) != nullptr);
    // An artboard named "Three" doesn't exist.
    CHECK(artboardHandle3 != RIVE_NULL_HANDLE);
    CHECK(server->getArtboardInstance(artboardHandle3) == nullptr);
  });

  // Deleting an invalid handle has no effect.
  commandQueue->deleteArtboard(artboardHandle3);
  commandQueue->deleteArtboard(artboardHandle2);
  commandQueue->runOnce([artboardHandle1, artboardHandle2, artboardHandle3](
                            CommandServer* server) {
    CHECK(server->getArtboardInstance(artboardHandle1) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle2) == nullptr);
    CHECK(server->getArtboardInstance(artboardHandle3) == nullptr);
  });

  // Deleting the file handle leaves existing artboards alive with their
  // retained file.
  commandQueue->deleteFile(fileHandle);
  commandQueue->runOnce([fileHandle, artboardHandle1](CommandServer* server) {
    CHECK(server->getFile(fileHandle) == nullptr);
    CHECK(server->getArtboardInstance(artboardHandle1) != nullptr);
  });

  commandQueue->deleteArtboard(artboardHandle1);
  commandQueue->runOnce([artboardHandle1](CommandServer* server) {
    CHECK(server->getArtboardInstance(artboardHandle1) == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("state machine management", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/multiple_state_machines.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  commandQueue->runOnce([fileHandle, artboardHandle](CommandServer* server) {
    CHECK(fileHandle != RIVE_NULL_HANDLE);
    CHECK(server->getFile(fileHandle) != nullptr);
    CHECK(artboardHandle != RIVE_NULL_HANDLE);
    CHECK(server->getArtboardInstance(artboardHandle) != nullptr);
  });

  StateMachineHandle sm1 = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "one");
  StateMachineHandle sm2 = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "two");
  StateMachineHandle sm3 = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "blahblah");
  commandQueue->runOnce([sm1, sm2, sm3](CommandServer* server) {
    CHECK(sm1 != RIVE_NULL_HANDLE);
    CHECK(server->getStateMachineInstance(sm1) != nullptr);
    CHECK(sm2 != RIVE_NULL_HANDLE);
    CHECK(server->getStateMachineInstance(sm2) != nullptr);
    // A state machine named "blahblah" doesn't exist.
    CHECK(sm3 != RIVE_NULL_HANDLE);
    CHECK(server->getStateMachineInstance(sm3) == nullptr);
  });

  commandQueue->deleteFile(fileHandle);
  commandQueue->runOnce(
      [fileHandle, artboardHandle, sm1, sm2](CommandServer* server) {
        CHECK(server->getFile(fileHandle) == nullptr);
        CHECK(server->getArtboardInstance(artboardHandle) != nullptr);
        CHECK(server->getStateMachineInstance(sm1) != nullptr);
        CHECK(server->getStateMachineInstance(sm2) != nullptr);
      });
  commandQueue->deleteArtboard(artboardHandle);
  commandQueue->deleteStateMachine(sm1);
  commandQueue->runOnce(
      [fileHandle, artboardHandle, sm1, sm2](CommandServer* server) {
        CHECK(server->getFile(fileHandle) == nullptr);
        CHECK(server->getArtboardInstance(artboardHandle) == nullptr);
        CHECK(server->getStateMachineInstance(sm1) == nullptr);
        // Because of the dependencies, this should delete the statemachine
        // as well.
        CHECK(server->getStateMachineInstance(sm2) == nullptr);
      });

  commandQueue->deleteStateMachine(sm2);
  commandQueue->runOnce([sm2](CommandServer* server) {
    CHECK(server->getStateMachineInstance(sm2) == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("default artboard & state machine", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->runOnce([artboardHandle, smHandle](CommandServer* server) {
    rive::ArtboardInstance* artboard = server->getArtboardInstance(
        artboardHandle);
    REQUIRE(artboard != nullptr);
    CHECK(artboard->name() == "New Artboard");
    rive::StateMachineInstance* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    CHECK(sm->name() == "State Machine 1");
  });

  // Using an empty string is the same as requesting the default.
  ArtboardHandle artboardHandle2 = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "");
  StateMachineHandle smHandle2 = commandQueue->instantiateStateMachineNamed(
      artboardHandle2,
      "");
  commandQueue->runOnce([artboardHandle2, smHandle2](CommandServer* server) {
    rive::ArtboardInstance* artboard = server->getArtboardInstance(
        artboardHandle2);
    REQUIRE(artboard != nullptr);
    CHECK(artboard->name() == "New Artboard");
    rive::StateMachineInstance* sm = server->getStateMachineInstance(smHandle2);
    REQUIRE(sm != nullptr);
    CHECK(sm->name() == "State Machine 1");
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("invalid handles", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));
  commandQueue->runOnce([goodFile, badFile](CommandServer* server) {
    CHECK(goodFile != RIVE_NULL_HANDLE);
    CHECK(server->getFile(goodFile) != nullptr);
    CHECK(badFile != RIVE_NULL_HANDLE);
    CHECK(server->getFile(badFile) == nullptr);
  });

  ArtboardHandle goodArtboard = commandQueue->instantiateArtboardNamed(
      goodFile,
      "New Artboard");
  ArtboardHandle badArtboard1 = commandQueue->instantiateDefaultArtboard(
      badFile);
  ArtboardHandle badArtboard2 = commandQueue->instantiateArtboardNamed(
      badFile,
      "New Artboard");
  ArtboardHandle badArtboard3 = commandQueue->instantiateArtboardNamed(
      goodFile,
      "blahblahblah");
  commandQueue->runOnce(
      [goodArtboard, badArtboard1, badArtboard2, badArtboard3](
          CommandServer* server) {
        CHECK(goodArtboard != RIVE_NULL_HANDLE);
        CHECK(server->getArtboardInstance(goodArtboard) != nullptr);
        CHECK(badArtboard1 != RIVE_NULL_HANDLE);
        CHECK(server->getArtboardInstance(badArtboard1) == nullptr);
        CHECK(badArtboard2 != RIVE_NULL_HANDLE);
        CHECK(server->getArtboardInstance(badArtboard2) == nullptr);
        CHECK(badArtboard3 != RIVE_NULL_HANDLE);
        CHECK(server->getArtboardInstance(badArtboard3) == nullptr);
      });

  StateMachineHandle goodSM = commandQueue->instantiateStateMachineNamed(
      goodArtboard,
      "State Machine 1");
  StateMachineHandle badSM1 = commandQueue->instantiateStateMachineNamed(
      badArtboard2,
      "State Machine 1");
  StateMachineHandle badSM2 = commandQueue->instantiateStateMachineNamed(
      goodArtboard,
      "blahblahblah");
  StateMachineHandle badSM3 = commandQueue->instantiateDefaultStateMachine(
      badArtboard3);
  commandQueue->runOnce(
      [goodSM, badSM1, badSM2, badSM3](CommandServer* server) {
        CHECK(goodSM != RIVE_NULL_HANDLE);
        CHECK(server->getStateMachineInstance(goodSM) != nullptr);
        CHECK(badSM1 != RIVE_NULL_HANDLE);
        CHECK(server->getStateMachineInstance(badSM1) == nullptr);
        CHECK(badSM2 != RIVE_NULL_HANDLE);
        CHECK(server->getStateMachineInstance(badSM2) == nullptr);
        CHECK(badSM3 != RIVE_NULL_HANDLE);
        CHECK(server->getStateMachineInstance(badSM3) == nullptr);
      });

  commandQueue->deleteStateMachine(badSM3);
  commandQueue->deleteStateMachine(badSM2);
  commandQueue->deleteStateMachine(badSM1);
  commandQueue->deleteArtboard(badArtboard3);
  commandQueue->deleteArtboard(badArtboard2);
  commandQueue->deleteArtboard(badArtboard1);
  commandQueue->deleteFile(badFile);
  commandQueue->runOnce(
      [goodFile, goodArtboard, goodSM](CommandServer* server) {
        CHECK(server->getFile(goodFile) != nullptr);
        CHECK(server->getArtboardInstance(goodArtboard) != nullptr);
        CHECK(server->getStateMachineInstance(goodSM) != nullptr);
      });

  commandQueue->deleteStateMachine(goodSM);
  commandQueue->deleteArtboard(goodArtboard);
  commandQueue->deleteFile(goodFile);
  commandQueue->runOnce(
      [goodFile, goodArtboard, goodSM](CommandServer* server) {
        CHECK(server->getFile(goodFile) == nullptr);
        CHECK(server->getArtboardInstance(goodArtboard) == nullptr);
        CHECK(server->getStateMachineInstance(goodSM) == nullptr);
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("draw loops", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::atomic_uint64_t frameNumber1 = 0, frameNumber2 = 0;
  std::atomic_uint64_t lastFrameNumber1, lastFrameNumber2;
  auto drawLoop1 = [&frameNumber1](DrawKey, CommandServer*) { ++frameNumber1; };
  auto drawLoop2 = [&frameNumber2](DrawKey, CommandServer*) { ++frameNumber2; };
  DrawKey loopHandle1 = commandQueue->createDrawKey();
  DrawKey loopHandle2 = commandQueue->createDrawKey();

  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 == 0);
    CHECK(frameNumber2 == 0);
    lastFrameNumber1 = frameNumber1.load();
    lastFrameNumber2 = frameNumber2.load();
  });

  commandQueue->draw(loopHandle1, drawLoop1);
  commandQueue->draw(loopHandle2, drawLoop2);

  do
  {
    wait_for_server(commandQueue.get());
  } while (frameNumber1 == lastFrameNumber1 ||
           frameNumber2 == lastFrameNumber2);

  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 > lastFrameNumber1);
    CHECK(frameNumber2 > lastFrameNumber2);
  });

  commandQueue->runOnce([&](CommandServer*) {
    lastFrameNumber1 = frameNumber1.load();
    lastFrameNumber2 = frameNumber2.load();
  });

  commandQueue->draw(loopHandle2, drawLoop2);

  do
  {
    wait_for_server(commandQueue.get());
  } while (frameNumber2 == lastFrameNumber2);
  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 == lastFrameNumber1);
    CHECK(frameNumber2 > lastFrameNumber2);
  });

  commandQueue->runOnce([&](CommandServer*) {
    lastFrameNumber1 = frameNumber1.load();
    lastFrameNumber2 = frameNumber2.load();
  });

  commandQueue->draw(loopHandle1, drawLoop1);

  do
  {
    wait_for_server(commandQueue.get());
  } while (frameNumber1 == lastFrameNumber1);
  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 > lastFrameNumber1);
    CHECK(frameNumber2 == lastFrameNumber2);
  });

  commandQueue->runOnce([&](CommandServer*) {
    lastFrameNumber1 = frameNumber1.load();
    lastFrameNumber2 = frameNumber2.load();
  });

  for (int i = 0; i < 10; ++i)
  {
    wait_for_server(commandQueue.get());
  }
  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 == lastFrameNumber1);
    CHECK(frameNumber2 == lastFrameNumber2);
  });

  commandQueue->draw(loopHandle1, drawLoop1);
  commandQueue->draw(loopHandle2, drawLoop2);

  do
  {
    wait_for_server(commandQueue.get());
  } while (frameNumber1 == lastFrameNumber1 ||
           frameNumber2 == lastFrameNumber2);
  commandQueue->runOnce([&](CommandServer*) {
    CHECK(frameNumber1 > lastFrameNumber1);
    CHECK(frameNumber2 > lastFrameNumber2);
  });

  // Leave the draw loops running; test tearing down the command buffer with
  // active draw loops.
  commandQueue->disconnect();
  serverThread.join();
}

class TestAssetsFileLoader : public rive::FileAssetLoader
{
public:
  bool loadContents(
      FileAsset& asset,
      Span<const uint8_t> inBandBytes,
      Factory* factory) override
  {
    CHECK(
        (asset.is<ImageAsset>() || asset.is<AudioAsset>() ||
         asset.is<FontAsset>() || asset.is<ScriptAsset>()));
    m_called = true;
    return false;
  }

  bool m_called = false;
};

static void server_thread_file_loader(
    rcp<CommandQueue> commandQueue,
    rcp<rive::FileAssetLoader> loader)
{
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(
      std::move(commandQueue),
      nullContext.get(),
      std::move(loader));
  server.serveUntilDisconnect();
}

TEST_CASE("test support for all asset types", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  auto loader = make_rcp<TestAssetsFileLoader>();
  std::thread serverThread(server_thread_file_loader, commandQueue, loader);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  wait_for_server(commandQueue.get());

  CHECK(loader->m_called);

  commandQueue->disconnect();
  serverThread.join();
};

TEST_CASE("wait for server race condition", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  auto lambda = [](CommandServer*) {
    std::this_thread::sleep_for(std::chrono::microseconds(10));
  };
  auto drawLambda = [](DrawKey, CommandServer*) {
    std::this_thread::sleep_for(std::chrono::microseconds(10));
  };

  commandQueue->runOnce(lambda);

  commandQueue->draw(reinterpret_cast<DrawKey>(0), drawLambda);
  commandQueue->draw(reinterpret_cast<DrawKey>(1), drawLambda);
  commandQueue->draw(reinterpret_cast<DrawKey>(2), drawLambda);
  commandQueue->draw(reinterpret_cast<DrawKey>(3), drawLambda);
  commandQueue->draw(reinterpret_cast<DrawKey>(4), drawLambda);

  for (size_t i = 0; i < 100; ++i)

  {
    commandQueue->draw(reinterpret_cast<DrawKey>(i), drawLambda);
    commandQueue->runOnce(lambda);
  }
  for (size_t i = 0; i < 10; ++i)

  {
    wait_for_server(commandQueue.get());
  }

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("stopMesssages command", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  int test = 0;

  commandQueue->runOnce([&](CommandServer*) { ++test; });
  commandQueue->testing_commandLoopBreak();

  for (int i = 0; i < 10; i++)
  {
    commandQueue->runOnce([&](CommandServer*) { ++test; });
    if (i == 5)
      commandQueue->testing_commandLoopBreak();
  }

  server.processCommands();

  CHECK(test == 1);
  server.processCommands();
  CHECK(test == 7);
  server.processCommands();
  CHECK(test == 11);

  commandQueue->disconnect();
}

class RuntimeMessageTestListener : public CommandQueue::RuntimeMessageListener
{
public:
  struct ReceivedMessage
  {
    uint32_t tag;
    std::vector<uint8_t> payload;
  };

  explicit RuntimeMessageTestListener(CommandQueue* commandQueue = nullptr)
      : m_commandQueue(commandQueue)
  {}

  void onRuntimeMessage(uint32_t tag, std::vector<uint8_t> payload) override
  {
    m_receivedMessages.push_back({tag, std::move(payload)});

    if (m_postMessageWhileProcessing && m_receivedMessages.size() == 1)
    {
      std::mutex mutex;
      std::condition_variable cv;
      bool complete = false;
      std::unique_lock<std::mutex> lock(mutex);
      m_commandQueue->runOnce([&](CommandServer* server) {
        server->postRuntimeMessage(m_followupTag, m_followupPayload);
        std::unique_lock<std::mutex> serverLock(mutex);
        complete = true;
        cv.notify_one();
      });
      while (!complete)
        cv.wait(lock);
    }
  }

  std::vector<ReceivedMessage> m_receivedMessages;
  bool m_postMessageWhileProcessing = false;
  uint32_t m_followupTag = 0;
  std::vector<uint8_t> m_followupPayload;

private:
  CommandQueue* m_commandQueue;
};

TEST_CASE("runtime messages are delivered in order", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  RuntimeMessageTestListener listener;
  commandQueue->setGlobalRuntimeMessageListener(&listener);

  commandQueue->runOnce([](CommandServer* server) {
    server->postRuntimeMessage(7, {1, 2, 3});
    server->postRuntimeMessage(11, {});
    server->postRuntimeMessage(13, {9});
  });

  server.processCommands();
  commandQueue->processMessages();

  std::vector<uint8_t> expectedFirstPayload = {1, 2, 3};
  std::vector<uint8_t> expectedThirdPayload = {9};
  REQUIRE(listener.m_receivedMessages.size() == 3);
  CHECK(listener.m_receivedMessages[0].tag == 7);
  CHECK(listener.m_receivedMessages[0].payload == expectedFirstPayload);
  CHECK(listener.m_receivedMessages[1].tag == 11);
  CHECK(listener.m_receivedMessages[1].payload.empty());
  CHECK(listener.m_receivedMessages[2].tag == 13);
  CHECK(listener.m_receivedMessages[2].payload == expectedThirdPayload);

  commandQueue->disconnect();
}

TEST_CASE("runtime messages without a listener are discarded", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());
  RuntimeMessageTestListener listener;

  SECTION("no listener was registered") {}
  SECTION("listener is cleared before delivery")
  {
    commandQueue->setGlobalRuntimeMessageListener(&listener);
  }

  commandQueue->runOnce([](CommandServer* server) {
    server->postRuntimeMessage(1, {1, 2, 3});
    server->postRuntimeMessage(2, {});
  });
  server.processCommands();
  commandQueue->setGlobalRuntimeMessageListener(nullptr);
  commandQueue->processMessages();
  CHECK(listener.m_receivedMessages.empty());

  commandQueue->setGlobalRuntimeMessageListener(&listener);
  commandQueue->runOnce(
      [](CommandServer* server) { server->postRuntimeMessage(3, {4, 5}); });
  server.processCommands();
  commandQueue->processMessages();

  // Discarding messages must consume their payloads too, keeping the two
  // streams aligned for subsequent delivery.
  REQUIRE(listener.m_receivedMessages.size() == 1);
  CHECK(listener.m_receivedMessages[0].tag == 3);
  std::vector<uint8_t> expectedPayload = {4, 5};
  CHECK(listener.m_receivedMessages[0].payload == expectedPayload);

  commandQueue->setGlobalRuntimeMessageListener(nullptr);
  commandQueue->disconnect();
}

TEST_CASE(
    "runtime messages can be posted from draw callbacks",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());
  RuntimeMessageTestListener listener;
  commandQueue->setGlobalRuntimeMessageListener(&listener);

  auto drawKey = commandQueue->createDrawKey();
  commandQueue->draw(drawKey, [](DrawKey, CommandServer* server) {
    server->postRuntimeMessage(7, {1, 2, 3});
  });
  server.processCommands();
  CHECK(listener.m_receivedMessages.empty());
  commandQueue->processMessages();

  REQUIRE(listener.m_receivedMessages.size() == 1);
  CHECK(listener.m_receivedMessages[0].tag == 7);
  std::vector<uint8_t> expectedPayload = {1, 2, 3};
  CHECK(listener.m_receivedMessages[0].payload == expectedPayload);

  commandQueue->setGlobalRuntimeMessageListener(nullptr);
  commandQueue->disconnect();
}

TEST_CASE(
    "runtime messages posted while processing wait until the next pass",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  RuntimeMessageTestListener listener(commandQueue.get());
  listener.m_postMessageWhileProcessing = true;
  listener.m_followupTag = 2;
  listener.m_followupPayload = {4, 5, 6};
  commandQueue->setGlobalRuntimeMessageListener(&listener);

  commandQueue->runOnce(
      [](CommandServer* server) { server->postRuntimeMessage(1, {1, 2, 3}); });
  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  // Capture the first pass, then stop the worker before any fatal assertions
  // so a failed REQUIRE cannot destroy a joinable thread.
  auto initialMessages = listener.m_receivedMessages;
  commandQueue->processMessages();
  commandQueue->disconnect();
  serverThread.join();

  std::vector<uint8_t> expectedInitialPayload = {1, 2, 3};
  REQUIRE(initialMessages.size() == 1);
  CHECK(initialMessages[0].tag == 1);
  CHECK(initialMessages[0].payload == expectedInitialPayload);

  std::vector<uint8_t> expectedFollowupPayload = {4, 5, 6};
  REQUIRE(listener.m_receivedMessages.size() == 2);
  CHECK(listener.m_receivedMessages[1].tag == 2);
  CHECK(listener.m_receivedMessages[1].payload == expectedFollowupPayload);
}

TEST_CASE("draw happens once per poll", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());
  int test = 0;

  auto drawLamda = [&test](DrawKey, CommandServer*) { ++test; };

  commandQueue->draw(0, drawLamda);
  commandQueue->draw(0, drawLamda);
  commandQueue->draw(0, drawLamda);
  commandQueue->draw(0, drawLamda);
  commandQueue->draw(0, drawLamda);

  server.processCommands();

  CHECK(test == 1);
  commandQueue->draw(0, drawLamda);
  server.processCommands();
  CHECK(test == 2);
  server.processCommands();
  CHECK(test == 2);

  commandQueue->disconnect();
}

TEST_CASE("cancelDraw prevents pending draw from running", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  int drawCount = 0;
  auto drawLambda = [&drawCount](DrawKey, CommandServer*) { ++drawCount; };
  DrawKey drawKey = commandQueue->createDrawKey();

  commandQueue->draw(drawKey, drawLambda);
  commandQueue->cancelDraw(drawKey);

  server.processCommands();

  CHECK(drawCount == 0);

  commandQueue->disconnect();
}

TEST_CASE("cancelDraw only cancels the matching draw key", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  int drawCountA = 0;
  int drawCountB = 0;
  auto drawLambdaA = [&drawCountA](DrawKey, CommandServer*) { ++drawCountA; };
  auto drawLambdaB = [&drawCountB](DrawKey, CommandServer*) { ++drawCountB; };
  DrawKey drawKeyA = commandQueue->createDrawKey();
  DrawKey drawKeyB = commandQueue->createDrawKey();

  commandQueue->draw(drawKeyA, drawLambdaA);
  commandQueue->draw(drawKeyB, drawLambdaB);
  commandQueue->cancelDraw(drawKeyA);

  server.processCommands();

  CHECK(drawCountA == 0);
  CHECK(drawCountB == 1);

  commandQueue->draw(drawKeyA, drawLambdaA);
  server.processCommands();

  CHECK(drawCountA == 1);
  CHECK(drawCountB == 1);

  commandQueue->disconnect();
}

TEST_CASE("disconnect", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());
  CHECK(!server.getWasDisconnected());

  CHECK(server.processCommands());
  commandQueue->disconnect();
  CHECK(!server.processCommands());
}

TEST_CASE("global asset set / remove", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();

  CommandServer server(commandQueue, nullContext.get());

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);

  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("image", imageHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalImageNamed("image") == imageHandle);
  });

  commandQueue->removeGlobalImageAsset("image");
  commandQueue->removeGlobalFontAsset("font");

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalImageContains("image"));
  });

  // should not add nullptr or invalid values to maps
  commandQueue->addGlobalImageAsset("image", nullptr);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalImageContains("image"));
  });

  auto badImageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024, 0));

  commandQueue->addGlobalImageAsset("image", badImageHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalImageContains("image"));
  });

  commandQueue->removeGlobalImageAsset("blah");
  commandQueue->removeGlobalFontAsset("blah");
  commandQueue->removeGlobalAudioAsset("blah");

  commandQueue->addGlobalImageAsset("image", imageHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalImageNamed("image") == imageHandle);
  });

  commandQueue->deleteImage(imageHandle);

  // These should be removed automatically
  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalImageContains("image"));
  });

#ifdef WITH_RIVE_AUDIO
  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);

  auto audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  commandQueue->addGlobalAudioAsset("audio", audioHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalAudioNamed("audio") == audioHandle);
  });

  commandQueue->removeGlobalAudioAsset("audio");

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalAudioContains("audio"));
  });

  // should not add nullptr or invalid values to maps
  commandQueue->addGlobalAudioAsset("audio", nullptr);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalAudioContains("audio"));
  });

  auto badAudioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(1024, 0));

  commandQueue->addGlobalAudioAsset("audio", badAudioHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalAudioContains("audio"));
  });

  commandQueue->addGlobalAudioAsset("audio", audioHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalAudioNamed("audio") == audioHandle);
  });

  commandQueue->deleteAudio(audioHandle);

  // These should be removed automatically
  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalImageContains("image"));
    CHECK(!server->testing_globalFontContains("font"));
    CHECK(!server->testing_globalAudioContains("audio"));
  });
#endif

#ifdef WITH_RIVE_TEXT
  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);

  auto fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  commandQueue->addGlobalFontAsset("font", fontHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalFontNamed("font") == fontHandle);
  });

  commandQueue->removeGlobalFontAsset("font");

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalFontContains("font"));
  });

  // should not add nullptr or invalid values to maps
  commandQueue->addGlobalFontAsset("font", nullptr);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalFontContains("font"));
  });

  auto badFontHandle = commandQueue->decodeFont(std::vector<uint8_t>(1024, 0));

  commandQueue->addGlobalFontAsset("font", badFontHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalFontContains("font"));
  });

  commandQueue->addGlobalFontAsset("font", fontHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->testing_globalFontNamed("font") == fontHandle);
  });

  commandQueue->deleteFont(fontHandle);

  // These should be removed automatically
  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(!server->testing_globalFontContains("font"));
  });
#endif

  server.processCommands();
  commandQueue->disconnect();
}

TEST_CASE("View Models", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto bviewModel = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Test All");
  auto dviewModel = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      "Test All");
  auto nviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Test All",
      "Test Alternate");
  auto neviewModel = commandQueue->referenceNestedViewModelInstance(
      bviewModel,
      "Test Nested");
  commandQueue->insertViewModelInstanceListViewModel(
      bviewModel,
      "Test List",
      neviewModel,
      0);
  auto listViewModel = commandQueue->referenceListViewModelInstance(
      bviewModel,
      "Test List",
      0);
  commandQueue->runOnce(
      [bviewModel, dviewModel, nviewModel, neviewModel, listViewModel](
          CommandServer* server) {
        CHECK(server->getViewModelInstance(bviewModel) != nullptr);
        CHECK(server->getViewModelInstance(dviewModel) != nullptr);
        CHECK(server->getViewModelInstance(nviewModel) != nullptr);
        CHECK(server->getViewModelInstance(neviewModel) != nullptr);
        CHECK(server->getViewModelInstance(listViewModel) != nullptr);
        CHECK(
            server->getViewModelInstance(listViewModel) ==
            server->getViewModelInstance(neviewModel));
        auto list = server->getViewModelInstance(bviewModel)
                        ->propertyList("Test List");
        CHECK(list != nullptr);
        CHECK(
            list->instanceAt(0).get() ==
            server->getViewModelInstance(listViewModel));
      });

  commandQueue->removeViewModelInstanceListViewModel(
      bviewModel,
      "Test List",
      neviewModel);

  commandQueue->runOnce([bviewModel](CommandServer* server) {
    auto list = server->getViewModelInstance(bviewModel)
                    ->propertyList("Test List");
    CHECK(list != nullptr);
    CHECK(list->size() == 0);
  });

  auto bbviewModel = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Blah");
  auto bdviewModel = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      "Blah");
  auto bnviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Blah",
      "Blah");
  auto bnnviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Blah",
      "Test Alternate");
  auto bnbviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Test All",
      "Blah");

  commandQueue->removeViewModelInstanceListViewModel(
      bviewModel,
      "Blah",
      neviewModel);

  commandQueue->removeViewModelInstanceListViewModel(
      bviewModel,
      "Test List",
      bnbviewModel);
  auto badPathNeviewModel = commandQueue->referenceNestedViewModelInstance(
      bviewModel,
      "Blah");

  auto badNeviewModel = commandQueue->referenceNestedViewModelInstance(
      bnnviewModel,
      "Test Nested");

  auto badListViewModel = commandQueue->referenceListViewModelInstance(
      bviewModel,
      "Blah",
      0);

  auto badListViewModel2 = commandQueue->referenceListViewModelInstance(
      bviewModel,
      "Test List",
      5);

  commandQueue->runOnce([bbviewModel,
                         bdviewModel,
                         bnviewModel,
                         bnnviewModel,
                         bnbviewModel,
                         badPathNeviewModel,
                         badNeviewModel,
                         badListViewModel,
                         badListViewModel2](CommandServer* server) {
    CHECK(server->getViewModelInstance(bbviewModel) == nullptr);
    CHECK(server->getViewModelInstance(bdviewModel) == nullptr);
    CHECK(server->getViewModelInstance(bnviewModel) == nullptr);
    CHECK(server->getViewModelInstance(bnnviewModel) == nullptr);
    CHECK(server->getViewModelInstance(bnbviewModel) == nullptr);
    CHECK(server->getViewModelInstance(badPathNeviewModel) == nullptr);
    CHECK(server->getViewModelInstance(badNeviewModel) == nullptr);
    CHECK(server->getViewModelInstance(badListViewModel) == nullptr);
    CHECK(server->getViewModelInstance(badListViewModel2) == nullptr);
  });

  auto artboard = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Test Artboard");

  auto abviewModel = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      artboard);
  auto adviewModel = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboard);
  auto anviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      artboard,
      "Test Alternate");

  commandQueue->runOnce(
      [abviewModel, adviewModel, anviewModel](CommandServer* server) {
        CHECK(server->getViewModelInstance(abviewModel) != nullptr);
        CHECK(server->getViewModelInstance(adviewModel) != nullptr);
        CHECK(server->getViewModelInstance(anviewModel) != nullptr);
      });

  auto badArtboard = commandQueue->instantiateArtboardNamed(fileHandle, "Blah");

  auto babviewModel = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      badArtboard);
  auto badviewModel = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      badArtboard);
  auto banviewModel = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      badArtboard,
      "Test Alternate");

  commandQueue->runOnce(
      [babviewModel, badviewModel, banviewModel](CommandServer* server) {
        CHECK(server->getViewModelInstance(babviewModel) == nullptr);
        CHECK(server->getViewModelInstance(badviewModel) == nullptr);
        CHECK(server->getViewModelInstance(banviewModel) == nullptr);
      });

  commandQueue->deleteViewModelInstance(badNeviewModel);
  commandQueue->deleteViewModelInstance(bviewModel);

  commandQueue->runOnce([neviewModel](CommandServer* server) {
    CHECK(server->getViewModelInstance(neviewModel) != nullptr);
  });

  commandQueue->deleteViewModelInstance(neviewModel);
  commandQueue->runOnce([neviewModel](CommandServer* server) {
    CHECK(server->getViewModelInstance(neviewModel) == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

class ViewModelListedListenerCallback : public CommandQueue::FileListener
{
public:
  virtual void onViewModelsListed(
      const FileHandle fileHandle,
      uint64_t requestId,
      std::vector<std::string> viewModelNames) override
  {
    CHECK(requestId == m_requestId);
    CHECK(m_fileHandle == fileHandle);
    CHECK(viewModelNames.size() == std::size(m_expectedViewModelNames));

    for (int i = 0; i < std::size(m_expectedViewModelNames); ++i)
    {
      CHECK(viewModelNames[i] == m_expectedViewModelNames[i]);
    }

    m_hasCallback = true;
  }

  std::array<std::string, 6> m_expectedViewModelNames = {
      "ListViewModel",
      "Empty VM",
      "Test All",
      "Nested VM",
      "State Transition",
      "Alternate VM"};
  bool m_hasCallback = false;
  FileHandle m_fileHandle = RIVE_NULL_HANDLE;
  uint64_t m_requestId;
};

TEST_CASE("View Model Listed Listener", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  {
    ViewModelListedListenerCallback listener;

    std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
    FileHandle fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
        &listener);

    listener.m_requestId = 2;
    listener.m_fileHandle = fileHandle;

    commandQueue->requestViewModelNames(fileHandle, listener.m_requestId);

    wait_for_server(commandQueue.get());

    commandQueue->processMessages();

    CHECK(listener.m_hasCallback);
  }

  {
    ViewModelListedListenerCallback listener;

    FileHandle fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(1024 * 1024, {}),
        &listener);

    listener.m_requestId = 2;
    listener.m_fileHandle = fileHandle;

    commandQueue->requestViewModelNames(fileHandle, listener.m_requestId);

    wait_for_server(commandQueue.get());

    commandQueue->processMessages();

    CHECK(!listener.m_hasCallback);
  }

  commandQueue->disconnect();
  serverThread.join();
}

class TestViewModelFileListener : public CommandQueue::FileListener
{
public:
  virtual void onViewModelInstanceNamesListed(
      const FileHandle handle,
      uint64_t requestId,
      std::string viewModelName,
      std::vector<std::string> instanceNames) override
  {
    CHECK(requestId == m_instanceRequestId);
    CHECK(m_handle == handle);
    CHECK(m_viewModelName == viewModelName);
    CHECK(instanceNames.size() == std::size(m_expectedInstanceNames));

    for (int i = 0; i < std::size(m_expectedInstanceNames); ++i)
    {
      CHECK(instanceNames[i] == m_expectedInstanceNames[i]);
    }

    m_hasInstanceCallback = true;
  }

  virtual void onViewModelPropertiesListed(
      const FileHandle handle,
      uint64_t requestId,
      std::string viewModelName,
      std::vector<CommandQueue::FileListener::ViewModelPropertyData> properties)
      override
  {
    CHECK(requestId == m_propertyRequestId);
    CHECK(m_handle == handle);
    CHECK(m_viewModelName == viewModelName);
    CHECK(properties.size() == std::size(m_expectedProperties));

    for (int i = 0; i < std::size(m_expectedProperties); ++i)
    {
      CHECK(properties[i] == m_expectedProperties[i]);
    }

    m_hasPropertyCallback = true;
  }

  std::array<std::string, 2> m_expectedInstanceNames = {
      "Test Default",
      "Test Alternate"};
  std::array<CommandQueue::FileListener::ViewModelPropertyData, 10>
      m_expectedProperties = {
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::artboard,
              "Test Artboard"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::list,
              "Test List"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::assetImage,
              "Test Image"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::number,
              "Test Num"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::string,
              "Test String"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::enumType,
              "Test Enum",
              "Test Enum Values"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::boolean,
              "Test Bool"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::color,
              "Test Color"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::trigger,
              "Test Trigger"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::viewModel,
              "Test Nested",
              "Nested VM"}};

  bool m_hasInstanceCallback = false;
  bool m_hasPropertyCallback = false;
  FileHandle m_handle = RIVE_NULL_HANDLE;
  std::string m_viewModelName = "Test All";
  uint64_t m_instanceRequestId = 2;
  uint64_t m_propertyRequestId = 3;
};

TEST_CASE("View Model Listener", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  {
    TestViewModelFileListener listener;

    std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
    listener.m_handle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
        &listener);

    commandQueue->requestViewModelInstanceNames(
        listener.m_handle,
        listener.m_viewModelName,
        listener.m_instanceRequestId);
    commandQueue->requestViewModelPropertyDefinitions(
        listener.m_handle,
        listener.m_viewModelName,
        listener.m_propertyRequestId);

    wait_for_server(commandQueue.get());

    commandQueue->processMessages();

    CHECK(listener.m_hasInstanceCallback);
    CHECK(listener.m_hasPropertyCallback);
  }

  {
    TestViewModelFileListener listener;

    listener.m_handle = commandQueue->loadFile(
        std::vector<uint8_t>(1024 * 1024, {}));

    commandQueue->requestViewModelInstanceNames(
        listener.m_handle,
        listener.m_viewModelName,
        listener.m_instanceRequestId);
    commandQueue->requestViewModelPropertyDefinitions(
        listener.m_handle,
        listener.m_viewModelName,
        listener.m_propertyRequestId);

    wait_for_server(commandQueue.get());

    commandQueue->processMessages();

    CHECK(!listener.m_hasInstanceCallback);
    CHECK(!listener.m_hasPropertyCallback);
  }

  commandQueue->disconnect();
  serverThread.join();
}

class TestViewModelInstanceListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelDeleted(
      const ViewModelInstanceHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_deleteRequestId);
    CHECK(m_handle == handle);
    m_hasDeleteCallback = true;
  }

  bool m_hasDeleteCallback = false;

  ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_deleteRequestId = std::rand();
};

TEST_CASE("View Model Instance Listener", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestViewModelInstanceListener bListener;
  TestViewModelInstanceListener dListener;
  TestViewModelInstanceListener nListener;

  TestViewModelInstanceListener badListener;

  TestViewModelInstanceListener aListener;
  TestViewModelInstanceListener adListener;
  TestViewModelInstanceListener anListener;
  TestViewModelInstanceListener badAListener;

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  bListener.m_handle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Test All",
      &bListener);
  dListener.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      "Test All",
      &dListener);
  nListener.m_handle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Test All",
      "Test Alternate",
      &nListener);

  badListener.m_handle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Blah",
      "Blah",
      &badListener);

  auto artboard = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Test Artboard");

  auto badArtboard = commandQueue->instantiateArtboardNamed(fileHandle, "Blah");

  aListener.m_handle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      artboard,
      &aListener);
  adListener.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboard,
      &adListener);
  anListener.m_handle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      artboard,
      "Test Alternate",
      &anListener);

  badAListener.m_handle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      badArtboard,
      "Test Alternate",
      &badAListener);

  commandQueue->deleteViewModelInstance(
      bListener.m_handle,
      bListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      dListener.m_handle,
      dListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      nListener.m_handle,
      nListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      badListener.m_handle,
      badListener.m_deleteRequestId);

  commandQueue->deleteViewModelInstance(
      aListener.m_handle,
      aListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      adListener.m_handle,
      adListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      anListener.m_handle,
      anListener.m_deleteRequestId);
  commandQueue->deleteViewModelInstance(
      badAListener.m_handle,
      badAListener.m_deleteRequestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(bListener.m_hasDeleteCallback);
  CHECK(dListener.m_hasDeleteCallback);
  CHECK(nListener.m_hasDeleteCallback);
  CHECK(badListener.m_hasDeleteCallback);

  CHECK(aListener.m_hasDeleteCallback);
  CHECK(adListener.m_hasDeleteCallback);
  CHECK(anListener.m_hasDeleteCallback);
  CHECK(badAListener.m_hasDeleteCallback);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("External Resources", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  rcp<RenderImage> externalImage = nullptr;
  rcp<AudioSource> externalAudio = nullptr;
  rcp<Font> externalFont = nullptr;

  commandQueue->runOnce(
      [&externalImage, &externalAudio, &externalFont](CommandServer* server) {
        std::ifstream imageStream("assets/batdude.png", std::ios::binary);
        std::vector<uint8_t> imageStreamData(
            std::istreambuf_iterator<char>(imageStream),
            {});

        std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
        std::vector<uint8_t> audioStreamData(
            std::istreambuf_iterator<char>(audioStream),
            {});

        std::ifstream fontStream(
            "assets/fonts/OpenSans-Italic.ttf",
            std::ios::binary);
        std::vector<uint8_t> fontStreamData(
            std::istreambuf_iterator<char>(fontStream),
            {});

        auto factory = server->factory();

        externalImage = factory->decodeImage(imageStreamData);
        externalAudio = factory->decodeAudio(audioStreamData);
        externalFont = factory->decodeFont(fontStreamData);
      });

  wait_for_server(commandQueue.get());

  CHECK(externalImage);
  CHECK(externalAudio);
  CHECK(externalFont);

  rcp<BlobAsset> externalBlob = make_rcp<BlobAsset>();
  std::vector<uint8_t> blobData = {1, 2, 3, 4, 5};
  SimpleArray<uint8_t> blobBytes(blobData.data(), blobData.size());
  externalBlob->decode(blobBytes, nullptr);

  RenderImageHandle externalImageHandle = commandQueue->addExternalImage(
      externalImage);
  AudioSourceHandle externalAudioHandle = commandQueue->addExternalAudio(
      externalAudio);
  FontHandle externalFontHandle = commandQueue->addExternalFont(externalFont);
  BlobAssetHandle externalBlobHandle = commandQueue->addExternalBlob(
      externalBlob);

  commandQueue->runOnce([externalImageHandle,
                         externalImage,
                         externalAudioHandle,
                         externalAudio,
                         externalFontHandle,
                         externalFont,
                         externalBlobHandle,
                         externalBlob](CommandServer* server) {
    auto image = server->getImage(externalImageHandle);
    CHECK(image == externalImage.get());
    auto audio = server->getAudioSource(externalAudioHandle);
    CHECK(audio == externalAudio.get());
    auto font = server->getFont(externalFontHandle);
    CHECK(font == externalFont.get());
    auto blob = server->getBlob(externalBlobHandle);
    CHECK(blob == externalBlob.get());
  });

  commandQueue->deleteImage(externalImageHandle);
  commandQueue->deleteAudio(externalAudioHandle);
  commandQueue->deleteFont(externalFontHandle);
  commandQueue->deleteBlob(externalBlobHandle);

  commandQueue->runOnce([externalImageHandle,
                         externalAudioHandle,
                         externalFontHandle,
                         externalBlobHandle](CommandServer* server) {
    auto image = server->getImage(externalImageHandle);
    CHECK(image == nullptr);
    auto audio = server->getAudioSource(externalAudioHandle);
    CHECK(audio == nullptr);
    auto font = server->getFont(externalFontHandle);
    CHECK(font == nullptr);
    auto blob = server->getBlob(externalBlobHandle);
    CHECK(blob == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("RenderImage", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/batdude.png", std::ios::binary);
  RenderImageHandle imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  RenderImageHandle badImageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024, {}));

  commandQueue->runOnce([imageHandle, badImageHandle](CommandServer* server) {
    auto image = server->getImage(imageHandle);
    CHECK(image != nullptr);
    auto badImage = server->getImage(badImageHandle);
    CHECK(badImage == nullptr);
  });

  commandQueue->deleteImage(imageHandle);
  commandQueue->deleteImage(badImageHandle);

  commandQueue->runOnce([imageHandle, badImageHandle](CommandServer* server) {
    auto image = server->getImage(imageHandle);
    CHECK(image == nullptr);
    auto badImage = server->getImage(badImageHandle);
    CHECK(badImage == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("BlobAsset", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::vector<uint8_t> blobData = {0x10, 0x20, 0x30, 0x40};
  BlobAssetHandle blobHandle = commandQueue->decodeBlob(blobData);
  // Blobs are raw bytes, so unlike images an empty payload is still valid.
  BlobAssetHandle emptyBlobHandle = commandQueue->decodeBlob(
      std::vector<uint8_t>());

  commandQueue->runOnce([blobHandle, emptyBlobHandle, blobData](
                            CommandServer* server) {
    auto blob = server->getBlob(blobHandle);
    CHECK(blob != nullptr);
    CHECK(blob->bytes().size() == blobData.size());
    CHECK(std::equal(blobData.begin(), blobData.end(), blob->bytes().begin()));
    auto emptyBlob = server->getBlob(emptyBlobHandle);
    CHECK(emptyBlob != nullptr);
    CHECK(emptyBlob->bytes().empty());
  });

  commandQueue->deleteBlob(blobHandle);
  commandQueue->deleteBlob(emptyBlobHandle);

  commandQueue->runOnce([blobHandle, emptyBlobHandle](CommandServer* server) {
    auto blob = server->getBlob(blobHandle);
    CHECK(blob == nullptr);
    auto emptyBlob = server->getBlob(emptyBlobHandle);
    CHECK(emptyBlob == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

class TestBlobAssetListener : public CommandQueue::BlobAssetListener
{
public:
  virtual void onBlobAssetDecoded(
      const BlobAssetHandle handle,
      uint64_t requestId) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(!m_hasDecodedCallback);
    m_hasDecodedCallback = true;
  }

  virtual void onBlobAssetError(
      const BlobAssetHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(error.size());
    CHECK(!m_hasErrorCallback);
    m_hasErrorCallback = true;
  }

  virtual void onBlobAssetDeleted(
      const BlobAssetHandle handle,
      uint64_t requestId) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_deleteRequestId);
    CHECK(!m_hasDeletedCallback);
    m_hasDeletedCallback = true;
  }

  BlobAssetHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_requestId = 0x10;
  uint64_t m_deleteRequestId = 0x11;
  bool m_hasDecodedCallback = false;
  bool m_hasErrorCallback = false;
  bool m_hasDeletedCallback = false;
};

TEST_CASE("blob asset listener callbacks", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestBlobAssetListener decodeListener;
  decodeListener.m_handle = commandQueue->decodeBlob(
      std::vector<uint8_t>{1, 2, 3},
      &decodeListener,
      decodeListener.m_requestId);

  rcp<BlobAsset> externalBlob = make_rcp<BlobAsset>();
  TestBlobAssetListener externalListener;
  externalListener.m_handle = commandQueue->addExternalBlob(
      externalBlob,
      &externalListener,
      externalListener.m_requestId);

  // A null external blob should report an error.
  TestBlobAssetListener errorListener;
  errorListener.m_handle = commandQueue->addExternalBlob(
      nullptr,
      &errorListener,
      errorListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(decodeListener.m_hasDecodedCallback);
  CHECK(externalListener.m_hasDecodedCallback);
  CHECK(!errorListener.m_hasDecodedCallback);
  CHECK(errorListener.m_hasErrorCallback);

  commandQueue->deleteBlob(
      decodeListener.m_handle,
      decodeListener.m_deleteRequestId);
  commandQueue->deleteBlob(
      externalListener.m_handle,
      externalListener.m_deleteRequestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(decodeListener.m_hasDeletedCallback);
  CHECK(externalListener.m_hasDeletedCallback);

  commandQueue->disconnect();
  serverThread.join();
}
#ifdef WITH_RIVE_AUDIO
class AudioSourceDeletedListener : public CommandQueue::AudioSourceListener
{
public:
  virtual void onAudioSourceDeleted(
      const AudioSourceHandle handle,
      uint64_t requestId)
  {
    CHECK(m_handle == handle);
    CHECK(m_requestId == requestId);
    CHECK(!m_hasCallback);
    m_hasCallback = true;
  }

  AudioSourceHandle m_handle;
  bool m_hasCallback = false;
  uint64_t m_requestId = 0x10;
};

TEST_CASE("AudioSource", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/audio/what.wav", std::ios::binary);

  AudioSourceDeletedListener listener;

  AudioSourceHandle audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener,
      10);
  listener.m_handle = audioHandle;
  AudioSourceHandle badAudioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(1024, {}));

  commandQueue->runOnce([audioHandle, badAudioHandle](CommandServer* server) {
    auto audio = server->getAudioSource(audioHandle);
    CHECK(audio != nullptr);
    auto badAudio = server->getAudioSource(badAudioHandle);
    CHECK(badAudio == nullptr);
  });

  commandQueue->deleteAudio(audioHandle, listener.m_requestId);
  commandQueue->deleteAudio(badAudioHandle);

  commandQueue->runOnce([audioHandle, badAudioHandle](CommandServer* server) {
    auto audio = server->getAudioSource(audioHandle);
    CHECK(audio == nullptr);
    auto badAudio = server->getAudioSource(badAudioHandle);
    CHECK(badAudio == nullptr);
  });

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(listener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}
#endif

#if WITH_RIVE_TEXT

class FontDeletedListener : public CommandQueue::FontListener
{
public:
  virtual void onFontDeleted(const FontHandle handle, uint64_t requestId)
  {
    CHECK(m_handle == handle);
    CHECK(m_requestId == requestId);
    CHECK(!m_hasCallback);
    m_hasCallback = true;
  }

  FontHandle m_handle;
  bool m_hasCallback = false;
  uint64_t m_requestId = 0x10;
};

TEST_CASE("Font", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FontDeletedListener listener;

  std::ifstream stream("assets/fonts/OpenSans-Italic.ttf", std::ios::binary);
  FontHandle fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener,
      10);
  listener.m_handle = fontHandle;
  FontHandle badFontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(1024, {}));

  commandQueue->runOnce([fontHandle, badFontHandle](CommandServer* server) {
    auto font = server->getFont(fontHandle);
    CHECK(font != nullptr);
    auto badFont = server->getFont(badFontHandle);
    CHECK(badFont == nullptr);
  });

  commandQueue->deleteFont(fontHandle, listener.m_requestId);
  commandQueue->deleteFont(badFontHandle);

  commandQueue->runOnce([fontHandle, badFontHandle](CommandServer* server) {
    auto font = server->getFont(fontHandle);
    CHECK(font == nullptr);
    auto badFont = server->getFont(badFontHandle);
    CHECK(badFont == nullptr);
  });

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(listener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}
#endif

namespace rive
{
bool operator==(
    const CommandQueue::ViewModelInstanceData& l,
    const CommandQueue::ViewModelInstanceData& r)

{
  bool ret = l.metaData == r.metaData;
  switch (l.metaData.type)
  {
    case DataType::boolean:
      ret &= l.boolValue == r.boolValue;
      break;
    case DataType::number:
      ret &= l.numberValue == r.numberValue;
      break;
    case DataType::color:
      ret &= l.colorValue == r.colorValue;
      break;
    case DataType::string:
    case DataType::enumType:
      ret &= l.stringValue == r.stringValue;
      break;
    default:
      break;
  }

  return ret;
}
} // namespace rive

class ViewModelPropertyListener : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    ++m_receivedErrors;
  }
  virtual void onViewModelDeleted(
      const ViewModelInstanceHandle handle,
      uint64_t requestId) override
  {
    CHECK(handle == m_handle);
    CHECK(!n_wasDeleted);
    n_wasDeleted = true;
  }

  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    // the callback order should be garunteed.
    // so getting these in the order they are requested should work
    CHECK(m_expectedData.size());
    CHECK(m_expectedRequestIds.size());
    auto expectedData = m_expectedData.front();
    m_expectedData.pop_front();
    auto expectedRequestId = m_expectedRequestIds.front();
    m_expectedRequestIds.pop_front();

    CHECK(handle == m_handle);
    CHECK(data == expectedData);
    CHECK(requestId == expectedRequestId);
  }

  void pushExpectation(CommandQueue* queue, std::string name, float value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceNumber(m_handle, name, value, m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyNumber(name);
      CHECK(property != nullptr);
      CHECK(property->value() == value);
    });
    m_expectedData.push_back(
        {.metaData = {DataType::number, name}, .numberValue = value});
    m_expectedRequestIds.push_back(m_requestIdx);
    queue->requestViewModelInstanceNumber(m_handle, name, m_requestIdx);
  }

  void pushExpectation(CommandQueue* queue, std::string name, ColorInt value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceColor(m_handle, name, value, m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyColor(name);
      CHECK(property != nullptr);
      CHECK(property->value() == value);
    });
    m_expectedData.push_back(
        {.metaData = {DataType::color, name}, .colorValue = value});
    m_expectedRequestIds.push_back(m_requestIdx);
    queue->requestViewModelInstanceColor(m_handle, name, m_requestIdx);
  }

  void pushExpectation(CommandQueue* queue, std::string name, bool value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceBool(m_handle, name, value, m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyBoolean(name);
      CHECK(property != nullptr);
      CHECK(property->value() == value);
    });
    m_expectedData.push_back(
        {.metaData = {DataType::boolean, name}, .boolValue = value});
    m_expectedRequestIds.push_back(m_requestIdx);
    queue->requestViewModelInstanceBool(m_handle, name, m_requestIdx);
  }

  void pushExpectation(
      CommandQueue* queue,
      std::string name,
      ViewModelInstanceHandle value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceNestedViewModel(
        m_handle,
        name,
        value,
        m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      auto nested = server->getViewModelInstance(value);
      CHECK(instance != nullptr);
      CHECK(nested != nullptr);
      auto property = instance->propertyViewModel(name);
      CHECK(property != nullptr);
      CHECK(property.get() == nested);
    });

    // There is no requesting for nested view models
  }

  void pushStringExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceString(m_handle, name, value, m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyString(name);
      CHECK(property != nullptr);
      CHECK(property->value() == value);
    });
    m_expectedData.push_back(
        {.metaData = {DataType::string, name}, .stringValue = value});
    m_expectedRequestIds.push_back(m_requestIdx);
    queue->requestViewModelInstanceString(m_handle, name, m_requestIdx);
  }

  void pushEnumExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceEnum(m_handle, name, value, m_requestIdx);
    queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyEnum(name);
      CHECK(property != nullptr);
      CHECK(property->value() == value);
    });
    m_expectedData.push_back(
        {.metaData = {DataType::enumType, name}, .stringValue = value});
    m_expectedRequestIds.push_back(m_requestIdx);
    queue->requestViewModelInstanceEnum(m_handle, name, m_requestIdx);
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, float value)
  {
    queue->setViewModelInstanceNumber(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, ColorInt value)
  {
    queue->setViewModelInstanceColor(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, bool value)
  {
    queue->setViewModelInstanceBool(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(
      CommandQueue* queue,
      std::string name,
      ViewModelInstanceHandle value)
  {
    queue->setViewModelInstanceNestedViewModel(
        m_handle,
        name,
        value,
        m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadStringExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    queue->setViewModelInstanceString(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadEnumExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    queue->setViewModelInstanceEnum(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  // one data and id per callback
  std::deque<CommandQueue::ViewModelInstanceData> m_expectedData;
  std::deque<uint64_t> m_expectedRequestIds;
  // all of the handles should be the same
  ViewModelInstanceHandle m_handle;
  bool n_wasDeleted = false;

  uint64_t m_requestIdx = 1;

  uint64_t m_expectedErrors = 0;
  uint64_t m_receivedErrors = 0;
};

/** Records failed reads without inspecting an invalid scalar payload. */
class FailedPropertyReadListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  /**
   * Records each error's request ID and verifies its instance and diagnostic.
   */
  void onViewModelInstanceError(
      ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == expectedHandle);
    CHECK(
        error.find("Could not find view model property") != std::string::npos);
    errorIds.push_back(requestId);
  }

  /**
   * Records value responses so failed requests cannot silently emit values.
   */
  void onViewModelDataReceived(
      ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == expectedHandle);
    CHECK(data.metaData.name == expectedPath);
    CHECK(data.metaData.type == expectedType);
    valueIds.push_back(requestId);
  }

  ViewModelInstanceHandle expectedHandle;
  std::string expectedPath;
  DataType expectedType;
  std::vector<uint64_t> errorIds;
  std::vector<uint64_t> valueIds;
};

TEST_CASE(
    "Failed property reads emit only errors and preserve later commands",
    "[CommandQueue]")
{
  using Getter = void (
      CommandQueue::*)(ViewModelInstanceHandle, std::string, uint64_t);
  struct ReadCase
  {
    DataType type;
    Getter getter;
    const char* validPath;
    const char* wrongTypePath;
  };
  const ReadCase cases[] = {
      {DataType::boolean,
       &CommandQueue::requestViewModelInstanceBool,
       "Test Bool",
       "Test Num"},
      {DataType::number,
       &CommandQueue::requestViewModelInstanceNumber,
       "Test Num",
       "Test Bool"},
      {DataType::color,
       &CommandQueue::requestViewModelInstanceColor,
       "Test Color",
       "Test Bool"},
      {DataType::string,
       &CommandQueue::requestViewModelInstanceString,
       "Test String",
       "Test Bool"},
      {DataType::enumType,
       &CommandQueue::requestViewModelInstanceEnum,
       "Test Enum",
       "Test Bool"},
  };
  const auto& read = cases[GENERATE(0, 1, 2, 3, 4)];
  CAPTURE(read.validPath);

  auto queue = make_rcp<CommandQueue>();
  auto context = RenderContextNULL::MakeContext();
  FailedPropertyReadListener listener;
  CommandServer server(queue, context.get());
  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  REQUIRE(stream.is_open());
  auto file = queue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto artboard = queue->instantiateDefaultArtboard(file);
  auto instance = queue->instantiateDefaultViewModelInstance(
      file,
      artboard,
      &listener);
  listener.expectedHandle = instance;
  listener.expectedPath = read.validPath;
  listener.expectedType = read.type;

  // Draws queued before a failed read must still reach the batch epilogue.
  bool drew = false;
  queue->draw(queue->createDrawKey(), [&](DrawKey, CommandServer*) {
    drew = true;
  });
  uint64_t requestId = 0;
  std::vector<uint64_t> expectedErrors;
  for (const char* path :
       {"nonexistent",
        "Test Nested/nonexistent",
        "nonexistent/child",
        read.wrongTypePath})
  {
    CAPTURE(path);
    expectedErrors.push_back(++requestId);
    (queue.get()->*read.getter)(instance, path, requestId);
  }
  // A valid read in the same batch must survive all preceding lookup
  // failures.
  const auto validRequestId = ++requestId;
  (queue.get()->*read.getter)(instance, read.validPath, validRequestId);
  bool reachedLaterCommand = false;
  queue->runOnce([&](CommandServer*) { reachedLaterCommand = true; });
  server.processCommands();
  queue->processMessages();

  CHECK(reachedLaterCommand);
  CHECK(drew);
  CHECK(listener.errorIds == expectedErrors);
  CHECK(listener.valueIds == std::vector<uint64_t>{validRequestId});

  queue->deleteViewModelInstance(instance);
  queue->deleteArtboard(artboard);
  queue->deleteFile(file);
  queue->disconnect();
  server.processCommands();
  queue->processMessages();
}

TEST_CASE("View Model Property Set/Get", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelPropertyListener tester;

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);
  auto blankHandle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Nested VM");
  auto alternateHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Nested VM",
      "Alternate Nested");

  tester.pushExpectation(commandQueue.get(), "Test Bool", true);
  tester.pushExpectation(commandQueue.get(), "Test Num", 10.0f);
  tester.pushExpectation(
      commandQueue.get(),
      "Test Nested/Nested Number",
      10.0f);
  tester.pushExpectation(commandQueue.get(), "Test Nested", blankHandle);
  tester.pushExpectation(
      commandQueue.get(),
      "Test Nested/Nested Number",
      10.0f);
  commandQueue->runOnce(
      [rootHandle = tester.m_handle, blankHandle](CommandServer* server) {
        auto root = server->getViewModelInstance(rootHandle);
        auto nested = server->getViewModelInstance(blankHandle);
        CHECK(root != nullptr);
        CHECK(nested != nullptr);
        auto rootProperty = root->propertyNumber("Test Nested/Nested Number");
        CHECK(rootProperty != nullptr);
        CHECK(rootProperty->value() == 10.0f);
        auto nestedProperty = nested->propertyNumber("Nested Number");
        CHECK(nestedProperty != nullptr);
        CHECK(nestedProperty->value() == 10.0f);
      });
  tester.pushExpectation(
      commandQueue.get(),
      "Test Color",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushEnumExpectation(commandQueue.get(), "Test Enum", "Value 2");
  tester.pushStringExpectation(
      commandQueue.get(),
      "Test String",
      "Some String");

  // Images don't have a "get" equivalent so we test it with a run once
  // directly.
  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));
  commandQueue->setViewModelInstanceImage(
      tester.m_handle,
      "Test Image",
      imageHandle);

  commandQueue->runOnce(
      [imageHandle, handle = tester.m_handle](CommandServer* server) {
        auto image = server->getImage(imageHandle);
        CHECK(image != nullptr);
        auto viewModel = server->getViewModelInstance(handle);
        CHECK(viewModel != nullptr);
        auto imageProperty = viewModel->propertyImage("Test Image");
        CHECK(imageProperty != nullptr);
        CHECK(imageProperty->testing_value() == image);
      });

  // Same for artboards.
  auto bindableArtboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  commandQueue->setViewModelInstanceArtboard(
      tester.m_handle,
      "Test Artboard",
      bindableArtboardHandle);

  commandQueue->runOnce([bindableArtboardHandle,
                         handle = tester.m_handle](CommandServer* server) {
    auto bindableArtboard = server->getBindableArtboard(bindableArtboardHandle);
    CHECK(bindableArtboard != nullptr);
    auto viewModel = server->getViewModelInstance(handle);
    CHECK(viewModel != nullptr);
    auto artboardProperty = viewModel->propertyArtboard("Test Artboard");
    CHECK(artboardProperty != nullptr);
    CHECK(artboardProperty->testing_value() == bindableArtboard);
  });
  commandQueue->deleteArtboard(bindableArtboardHandle);

  auto badImageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024 * 1024, {}));
  commandQueue->setViewModelInstanceImage(
      tester.m_handle,
      "Test Image",
      badImageHandle);
  ++tester.m_expectedErrors;

  auto badArtboardHandle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Blah");
  commandQueue->setViewModelInstanceArtboard(
      tester.m_handle,
      "Test Artboard",
      badArtboardHandle);
  ++tester.m_expectedErrors;

  commandQueue->runOnce([imageHandle, badImageHandle, handle = tester.m_handle](
                            CommandServer* server) {
    auto image = server->getImage(imageHandle);
    auto badImage = server->getImage(badImageHandle);
    CHECK(image != nullptr);
    CHECK(badImage == nullptr);
    auto viewModel = server->getViewModelInstance(handle);
    CHECK(viewModel != nullptr);
    auto imageProperty = viewModel->propertyImage("Test Image");
    CHECK(imageProperty != nullptr);
    CHECK(imageProperty->testing_value() == image);
  });

  commandQueue->setViewModelInstanceImage(tester.m_handle, "Blah", imageHandle);
  // Account for bad image request.
  ++tester.m_expectedErrors;

  commandQueue->setViewModelInstanceArtboard(
      tester.m_handle,
      "Blah",
      artboardHandle);
  // Account for bad artboard request.
  ++tester.m_expectedErrors;

  commandQueue->runOnce(
      [imageHandle, handle = tester.m_handle](CommandServer* server) {
        auto image = server->getImage(imageHandle);
        CHECK(image != nullptr);
        auto viewModel = server->getViewModelInstance(handle);
        CHECK(viewModel != nullptr);
        auto imageProperty = viewModel->propertyImage("Test Image");
        CHECK(imageProperty != nullptr);
        CHECK(imageProperty->testing_value() == image);
      });

  // Setting a null image handle should clear the property.
  commandQueue->setViewModelInstanceImage(
      tester.m_handle,
      "Test Image",
      RIVE_NULL_HANDLE);

  commandQueue->runOnce([handle = tester.m_handle](CommandServer* server) {
    auto viewModel = server->getViewModelInstance(handle);
    CHECK(viewModel != nullptr);
    auto imageProperty = viewModel->propertyImage("Test Image");
    CHECK(imageProperty != nullptr);
    CHECK(imageProperty->testing_value() == nullptr);
  });

  // Setting a null artboard handle should clear the property.
  commandQueue->setViewModelInstanceArtboard(
      tester.m_handle,
      "Test Artboard",
      RIVE_NULL_HANDLE);

  commandQueue->runOnce([handle = tester.m_handle](CommandServer* server) {
    auto viewModel = server->getViewModelInstance(handle);
    CHECK(viewModel != nullptr);
    auto artboardProperty = viewModel->propertyArtboard("Test Artboard");
    CHECK(artboardProperty != nullptr);
    CHECK(artboardProperty->testing_value() == nullptr);
  });

  // We should set / get in order as it goes through the list.
  for (int i = 0; i < 10; ++i)
  {
    tester.pushExpectation(
        commandQueue.get(),
        "Test Bool",
        static_cast<bool>(i % 2));
    tester.pushExpectation(
        commandQueue.get(),
        "Test Num",
        static_cast<float>(i));
    tester.pushExpectation(
        commandQueue.get(),
        "Test Nested",
        i % 2 ? blankHandle : alternateHandle);
    tester.pushExpectation(
        commandQueue.get(),
        "Test Color",
        rive::colorARGB(i, i, i, i));
    tester.pushEnumExpectation(
        commandQueue.get(),
        "Test Enum",
        i % 2 ? "Value 2" : "Value 1");
    tester.pushStringExpectation(
        commandQueue.get(),
        "Test String",
        std::to_string(i));
  }

  // Bad values

  commandQueue->deleteViewModelInstance(blankHandle);
  commandQueue->deleteViewModelInstance(alternateHandle);

  // Good property path bad value
  tester.pushBadEnumExpectation(commandQueue.get(), "Test Enum", "Blah");
  tester.pushBadExpectation(commandQueue.get(), "Test Nested", blankHandle);

  // Bad everything
  tester.pushBadExpectation(commandQueue.get(), "Blah", true);
  tester.pushBadExpectation(commandQueue.get(), "Blah", 10.0f);
  tester.pushBadExpectation(commandQueue.get(), "Blah", alternateHandle);
  tester.pushBadExpectation(
      commandQueue.get(),
      "Blah",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushBadEnumExpectation(commandQueue.get(), "Blah", "Value 2");
  tester.pushBadStringExpectation(commandQueue.get(), "Blah", "Some String");

  // Delete the instance, the callback should continue fine and a delete
  // should be received
  commandQueue->deleteViewModelInstance(tester.m_handle);

  // Call sets on deleted handle
  tester.pushBadExpectation(commandQueue.get(), "Test Bool", true);
  tester.pushBadExpectation(commandQueue.get(), "Test Num", 10.0f);
  tester.pushBadExpectation(
      commandQueue.get(),
      "Test Color",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushBadEnumExpectation(commandQueue.get(), "Test Enum", "Value 2");
  tester.pushBadStringExpectation(
      commandQueue.get(),
      "Test String",
      "Some String");

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  // We expect there should be no expected values left
  CHECK(tester.m_expectedData.size() == 0);
  CHECK(tester.m_expectedRequestIds.size() == 0);

  CHECK(tester.m_expectedErrors == tester.m_receivedErrors);

  // We should have received the deleted event
  CHECK(tester.n_wasDeleted);

  commandQueue->disconnect();
  serverThread.join();
}

#if WITH_RIVE_TEXT
class FontDataBindingListener : public CommandQueue::ViewModelInstanceListener
{
public:
  void onViewModelInstanceError(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    ++m_receivedErrors;
  }

  void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == m_handle);
    m_receivedRequestIds.push_back(requestId);
    m_receivedData.push_back(std::move(data));
  }

  ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_subscriptionRequestId = 42;
  size_t m_receivedErrors = 0;
  std::vector<uint64_t> m_receivedRequestIds;
  std::vector<CommandQueue::ViewModelInstanceData> m_receivedData;
};

class FontPropertyDefinitionListener : public CommandQueue::FileListener
{
public:
  void onViewModelsListed(
      const FileHandle handle,
      uint64_t requestId,
      std::vector<std::string> viewModelNames) override
  {
    CHECK(handle == m_handle);
    m_viewModelNames = std::move(viewModelNames);
  }

  void onViewModelPropertiesListed(
      const FileHandle handle,
      uint64_t requestId,
      std::string viewModelName,
      std::vector<ViewModelPropertyData> properties) override
  {
    CHECK(handle == m_handle);
    auto result = m_properties.emplace(
        std::move(viewModelName),
        std::move(properties));
    CHECK(result.second);
  }

  FileHandle m_handle = RIVE_NULL_HANDLE;
  std::vector<std::string> m_viewModelNames;
  std::unordered_map<std::string, std::vector<ViewModelPropertyData>>
      m_properties;
};

struct FontDataBindingFixture
{
  rcp<CommandQueue> commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  std::unique_ptr<CommandServer> server = std::make_unique<CommandServer>(
      commandQueue,
      nullContext.get());
  FontDataBindingListener listener;
  FontHandle fontHandle = RIVE_NULL_HANDLE;
  FontHandle alternateFontHandle = RIVE_NULL_HANDLE;

  FontDataBindingFixture()
  {
    std::ifstream riveStream(
        "assets/data_bind_font_test.riv",
        std::ios::binary);
    auto fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(riveStream), {}));
    auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
    listener.m_handle = commandQueue->instantiateDefaultViewModelInstance(
        fileHandle,
        artboardHandle,
        &listener);

    std::ifstream fontStream("assets/kablammo.ttf", std::ios::binary);
    fontHandle = commandQueue->decodeFont(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));
    std::ifstream alternateFontStream("assets/nabla.ttf", std::ios::binary);
    alternateFontHandle = commandQueue->decodeFont(std::vector<uint8_t>(
        std::istreambuf_iterator<char>(alternateFontStream),
        {}));
    pump();
  }

  ViewModelInstanceAssetFontRuntime* property()
  {
    auto viewModel = server->getViewModelInstance(listener.m_handle);
    return viewModel == nullptr ? nullptr
                                : viewModel->propertyFont("fontProperty");
  }

  void pump()
  {
    server->processCommands();
    commandQueue->processMessages();
  }
};

TEST_CASE(
    "Setting, replacing, and clearing a view model font property handles valid values",
    "[CommandQueue][font data binding]")
{
  FontDataBindingFixture fixture;
  auto property = fixture.property();
  REQUIRE(property != nullptr);

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      fixture.fontHandle);
  fixture.pump();
  REQUIRE(
      property->testing_value() == fixture.server->getFont(fixture.fontHandle));

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      fixture.alternateFontHandle);
  fixture.pump();

  CHECK(
      property->testing_value() ==
      fixture.server->getFont(fixture.alternateFontHandle));

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      RIVE_NULL_HANDLE);
  fixture.pump();

  CHECK(property->testing_value() == nullptr);
}

TEST_CASE(
    "An invalid FontHandle preserves the font property and reports an error",
    "[CommandQueue][font data binding]")
{
  FontDataBindingFixture fixture;
  auto property = fixture.property();
  REQUIRE(property != nullptr);

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      fixture.fontHandle);
  fixture.pump();
  auto boundFont = property->testing_value();
  REQUIRE(boundFont != nullptr);

  fixture.commandQueue->deleteFont(fixture.alternateFontHandle);
  fixture.pump();
  REQUIRE(fixture.server->getFont(fixture.alternateFontHandle) == nullptr);

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      fixture.alternateFontHandle);
  fixture.pump();

  CHECK(property->testing_value() == boundFont);
  CHECK(fixture.listener.m_receivedErrors == 1);
}

TEST_CASE(
    "Setting a missing view model font property reports an error",
    "[CommandQueue][font data binding]")
{
  FontDataBindingFixture fixture;

  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "missingFontProperty",
      fixture.fontHandle);
  fixture.pump();

  CHECK(fixture.listener.m_receivedErrors == 1);
}

TEST_CASE(
    "View model font subscriptions report assetFont metadata",
    "[CommandQueue][font data binding]")
{
  FontDataBindingFixture fixture;

  fixture.commandQueue->subscribeToViewModelProperty(
      fixture.listener.m_handle,
      "fontProperty",
      DataType::assetFont,
      fixture.listener.m_subscriptionRequestId);
  fixture.commandQueue->setViewModelInstanceFont(
      fixture.listener.m_handle,
      "fontProperty",
      fixture.fontHandle);
  fixture.pump();

  REQUIRE(fixture.listener.m_receivedData.size() == 1);
  REQUIRE(fixture.listener.m_receivedRequestIds.size() == 1);
  CHECK(
      fixture.listener.m_receivedRequestIds[0] ==
      fixture.listener.m_subscriptionRequestId);
  CHECK(
      fixture.listener.m_receivedData[0].metaData.type == DataType::assetFont);
  CHECK(fixture.listener.m_receivedData[0].metaData.name == "fontProperty");
}

TEST_CASE(
    "View model property definitions report font properties as assetFont",
    "[CommandQueue][font data binding]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  auto nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());
  FontPropertyDefinitionListener listener;

  std::ifstream riveStream("assets/data_bind_font_test.riv", std::ios::binary);
  listener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(riveStream), {}),
      &listener);
  commandQueue->requestViewModelNames(listener.m_handle);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(!listener.m_viewModelNames.empty());
  for (const auto& viewModelName : listener.m_viewModelNames)
  {
    commandQueue->requestViewModelPropertyDefinitions(
        listener.m_handle,
        viewModelName);
  }
  server.processCommands();
  commandQueue->processMessages();

  size_t fontPropertyCount = 0;
  for (const auto& entry : listener.m_properties)
  {
    for (const auto& property : entry.second)
    {
      if (property.name == "fontProperty")
      {
        ++fontPropertyCount;
        CHECK(property.type == DataType::assetFont);
      }
    }
  }
  CHECK(fontPropertyCount == 1);
}
#endif

class ViewModelPropertySubscriptionListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    ++m_receivedErrors;
  }

  virtual void onViewModelDeleted(
      const ViewModelInstanceHandle handle,
      uint64_t requestId) override
  {
    CHECK(handle == m_handle);
    CHECK(!n_wasDeleted);
    n_wasDeleted = true;
  }

  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    // We only get one sub callback per value, so instead of a dequeue we
    // use a map of names to values that we expect, it should always be the
    // last value set.
    CHECK(m_expectedData.size());
    auto itr = m_expectedData.find(data.metaData.name);
    CHECK(itr != m_expectedData.end());
    auto& expectedData = itr->second;

    CHECK(handle == m_handle);
    CHECK(data == expectedData);

    ++m_receivedCallbacks;
  }

  void pushTriggerExpectation(CommandQueue* queue, std::string name)
  {
    ++m_requestIdx;
    m_expectedData[name] = {.metaData = {DataType::trigger, name}};
    queue->fireViewModelTrigger(m_handle, name, m_requestIdx);
  }

  void pushExpectation(CommandQueue* queue, std::string name, float value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceNumber(m_handle, name, value, m_requestIdx);
    m_expectedData[name] = {
        .metaData = {DataType::number, name},
        .numberValue = value};
  }

  void pushExpectation(CommandQueue* queue, std::string name, ColorInt value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceColor(m_handle, name, value, m_requestIdx);
    m_expectedData[name] = {
        .metaData = {DataType::color, name},
        .colorValue = value};
  }

  void pushExpectation(CommandQueue* queue, std::string name, bool value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceBool(m_handle, name, value, m_requestIdx);
    m_expectedData[name] = {
        .metaData = {DataType::boolean, name},
        .boolValue = value};
  }

  void pushExpectation(
      CommandQueue* queue,
      std::string name,
      ViewModelInstanceHandle value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceNestedViewModel(
        m_handle,
        name,
        value,
        m_requestIdx);
    // there is no subscription for view models, you must subscribe to the
    // nested property instead
  }

  void pushListExpectation(
      CommandQueue* queue,
      std::string name,
      ViewModelInstanceHandle value)
  {
    ++m_requestIdx;
    queue->appendViewModelInstanceListViewModel(
        m_handle,
        name,
        value,
        m_requestIdx);
    // there is no value for view models list subscription callbacks
    m_expectedData[name] = {.metaData = {DataType::viewModel, name}};
  }

  void pushStringExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceString(m_handle, name, value, m_requestIdx);
    m_expectedData[name] = {
        .metaData = {DataType::string, name},
        .stringValue = value};
  }

  void pushEnumExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    ++m_requestIdx;
    queue->setViewModelInstanceEnum(m_handle, name, value, m_requestIdx);
    m_expectedData[name] = {
        .metaData = {DataType::enumType, name},
        .stringValue = value};
  }

  void pushExpectation(
      CommandQueue* queue,
      std::string name,
      RenderImageHandle value)
  {
    queue->setViewModelInstanceImage(m_handle, "Test Image", value);
    // no value for image subscriptions
    m_expectedData[name] = {.metaData = {DataType::assetImage, name}};
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, float value)
  {
    queue->setViewModelInstanceNumber(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, ColorInt value)
  {
    queue->setViewModelInstanceColor(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(CommandQueue* queue, std::string name, bool value)
  {
    queue->setViewModelInstanceBool(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(
      CommandQueue* queue,
      std::string name,
      RenderImageHandle value)
  {
    queue->setViewModelInstanceImage(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadExpectation(
      CommandQueue* queue,
      std::string name,
      ViewModelInstanceHandle value)
  {
    queue->setViewModelInstanceNestedViewModel(
        m_handle,
        name,
        value,
        m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadStringExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    queue->setViewModelInstanceString(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadEnumExpectation(
      CommandQueue* queue,
      std::string name,
      std::string value)
  {
    queue->setViewModelInstanceEnum(m_handle, name, value, m_requestIdx);
    ++m_expectedErrors;
  }

  void pushBadTriggerExpectation(CommandQueue* queue, std::string name)
  {
    queue->fireViewModelTrigger(m_handle, name);
    ++m_expectedErrors;
  }

  // One data and id per callback.
  std::unordered_map<std::string, CommandQueue::ViewModelInstanceData>
      m_expectedData;
  // All of the handles should be the same.
  ViewModelInstanceHandle m_handle;
  bool n_wasDeleted = false;

  uint64_t m_requestIdx = 1;
  int m_receivedCallbacks = 0;

  size_t m_expectedErrors = 0;
  size_t m_receivedErrors = 0;
};

TEST_CASE("CommandServer::getHandleForInstance", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelInstanceHandle viewModel = commandQueue
                                          ->instantiateDefaultViewModelInstance(
                                              fileHandle,
                                              "Test All");

  commandQueue->runOnce([viewModelHandle = viewModel](CommandServer* server) {
    auto viewModel = server->getViewModelInstance(viewModelHandle);
    CHECK(server->getHandleForInstance(viewModel) == viewModelHandle);
  });

  wait_for_server(commandQueue.get());

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("Set Artboard Size / Reset Artboard Size", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);

  commandQueue->setArtboardSize(artboardHandle, 1000, 1000);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->width() == 1000.f);
        CHECK(artboard->height() == 1000.f);
      });

  // We should be deviding the width and height by scale since `align`
  // multplies by scale.
  commandQueue->setArtboardSize(artboardHandle, 1000, 1000, 2);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->width() == 500.f);
        CHECK(artboard->height() == 500.f);
      });

  commandQueue->resetArtboardSize(artboardHandle);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->width() == artboard->originalWidth());
        CHECK(artboard->height() == artboard->originalHeight());
      });

  wait_for_server(commandQueue.get());

  commandQueue->disconnect();
  serverThread.join();
}

class TestArtboardVolumeListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onArtboardVolumeReceived(
      const ArtboardHandle handle,
      uint64_t requestId,
      float volume) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_receivedVolume = volume;
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  ArtboardHandle m_handle;
  float m_receivedVolume = -1.0f;
  bool m_hasCallback = false;
};

TEST_CASE("Set Artboard Volume / Get Artboard Volume", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);

  commandQueue->setArtboardVolume(artboardHandle, 0.5f);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->volume() == 0.5f);
      });

  commandQueue->setArtboardVolume(artboardHandle, 0.0f);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->volume() == 0.0f);
      });

  // Test getter via listener
  TestArtboardVolumeListener volumeListener;

  auto listenerArtboard = commandQueue->instantiateDefaultArtboard(
      fileHandle,
      &volumeListener);
  volumeListener.m_handle = listenerArtboard;
  volumeListener.m_requestId = 0x50;

  commandQueue->setArtboardVolume(listenerArtboard, 0.75f);
  commandQueue->requestArtboardVolume(listenerArtboard, 0x50);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(volumeListener.m_hasCallback);
  CHECK(volumeListener.m_receivedVolume == 0.75f);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("Set Artboard Display Scale", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->displayScale() == 0.0f);
      });

  commandQueue->setArtboardDisplayScale(artboardHandle, 2.0f);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->displayScale() == 2.0f);
      });

  commandQueue->setArtboardDisplayScale(artboardHandle, 3.0f);

  commandQueue->runOnce(
      [artboardHandle = artboardHandle](CommandServer* server) {
        auto artboard = server->getArtboardInstance(artboardHandle);
        CHECK(artboard->displayScale() == 3.0f);
      });

  wait_for_server(commandQueue.get());

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("View Model Property Subscriptions", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  // The subscriptions happens once at the end of processCommands, so it's not
  // order dependent, that makes it more difficult to test. To get around
  // this, we just make the server on the same thread. Different tests will be
  // used for testing async.
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelPropertySubscriptionListener tester;

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);

  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Nested/Nested Number",
      DataType::number);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Bool",
      DataType::boolean);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Num",
      DataType::number);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Color",
      DataType::color);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Enum",
      DataType::enumType);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test String",
      DataType::string);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Trigger",
      DataType::trigger);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test List",
      DataType::list);
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Image",
      DataType::assetImage);

  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Bad property",
      DataType::assetImage);
  ++tester.m_expectedErrors;

  // bad type
  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Image",
      DataType::integer);
  ++tester.m_expectedErrors;

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.size() == 9);
  });

  auto blankHandle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Nested VM");
  auto alternateHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Nested VM",
      "Alternate Nested");

  tester.pushExpectation(commandQueue.get(), "Test Bool", true);
  tester.pushExpectation(commandQueue.get(), "Test Num", 10.0f);
  tester.pushExpectation(
      commandQueue.get(),
      "Test Nested/Nested Number",
      10.0f);
  tester.pushExpectation(commandQueue.get(), "Test Nested", blankHandle);
  tester.pushExpectation(
      commandQueue.get(),
      "Test Nested/Nested Number",
      10.0f);

  tester.pushExpectation(
      commandQueue.get(),
      "Test Color",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushEnumExpectation(commandQueue.get(), "Test Enum", "Value 2");
  tester.pushStringExpectation(
      commandQueue.get(),
      "Test String",
      "Some String");

  tester.pushTriggerExpectation(commandQueue.get(), "Test Trigger");

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));
  tester.pushExpectation(commandQueue.get(), "Test Image", imageHandle);

  for (int i = 0; i < 10; ++i)
  {
    tester.pushExpectation(
        commandQueue.get(),
        "Test Bool",
        static_cast<bool>(i % 2));
    tester.pushExpectation(
        commandQueue.get(),
        "Test Num",
        static_cast<float>(i));
    tester.pushExpectation(
        commandQueue.get(),
        "Test Nested",
        i % 2 ? blankHandle : alternateHandle);
    tester.pushExpectation(
        commandQueue.get(),
        "Test Color",
        rive::colorARGB(i, i, i, i));
    tester.pushEnumExpectation(
        commandQueue.get(),
        "Test Enum",
        i % 2 ? "Value 2" : "Value 1");
    tester.pushStringExpectation(
        commandQueue.get(),
        "Test String",
        std::to_string(i));
  }

  // Bad values

  auto badImageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024 * 1024, {}));

  tester.pushBadExpectation(commandQueue.get(), "Test Image", badImageHandle);

  commandQueue->deleteViewModelInstance(blankHandle);
  commandQueue->deleteViewModelInstance(alternateHandle);

  // Good property path bad value
  tester.pushBadEnumExpectation(commandQueue.get(), "Test Enum", "Blah");
  tester.pushBadExpectation(commandQueue.get(), "Test Nested", blankHandle);

  // Bad everything
  tester.pushBadExpectation(commandQueue.get(), "Blah", true);
  tester.pushBadExpectation(commandQueue.get(), "Blah", 10.0f);
  tester.pushBadExpectation(commandQueue.get(), "Blah", alternateHandle);
  tester.pushBadExpectation(
      commandQueue.get(),
      "Blah",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushBadEnumExpectation(commandQueue.get(), "Blah", "Value 2");
  tester.pushBadStringExpectation(commandQueue.get(), "Blah", "Some String");

  tester.pushBadTriggerExpectation(commandQueue.get(), "Blah");

  // Bad handle for trigger test.
  commandQueue->fireViewModelTrigger(0, "Blah");

  server.processCommands();
  commandQueue->processMessages();

  // Once the handle is delted subscriptions will stop, so we do this after
  // processMessages.
  commandQueue->deleteViewModelInstance(tester.m_handle);

  // Call sets on deleted handle
  tester.pushBadExpectation(commandQueue.get(), "Test Bool", true);
  tester.pushBadExpectation(commandQueue.get(), "Test Num", 10.0f);
  tester.pushBadExpectation(
      commandQueue.get(),
      "Test Color",
      rive::colorARGB(255, 255, 0, 0));
  tester.pushBadEnumExpectation(commandQueue.get(), "Test Enum", "Value 2");
  tester.pushBadStringExpectation(
      commandQueue.get(),
      "Test String",
      "Some String");
  server.processCommands();
  commandQueue->processMessages();

  // We should have received the deleted event.
  CHECK(tester.n_wasDeleted);
  // We should have received the same number of callbacks as entries in the
  // map.
  CHECK(tester.m_receivedCallbacks == tester.m_expectedData.size());

  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Nested/Nested Number",
      DataType::number);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Bool",
      DataType::boolean);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Num",
      DataType::number);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Color",
      DataType::color);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Enum",
      DataType::enumType);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test String",
      DataType::string);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Trigger",
      DataType::trigger);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test List",
      DataType::list);
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Image",
      DataType::assetImage);
  // Unsub something that doesn't exist.
  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Blah",
      DataType::boolean);
  // Note we don't increment tester.m_expectedErrors because unsubing
  // something invalid is ok to do, we just ignore it.

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.empty());
  });

  server.processCommands();
  commandQueue->processMessages();

  CHECK(tester.m_receivedErrors == tester.m_expectedErrors);

  commandQueue->disconnect();
}

class ViewModelBlobPropertyListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    ++m_receivedErrors;
  }

  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == m_handle);
    CHECK(data.metaData.type == DataType::assetBlob);
    CHECK(data.metaData.name == "xml");
    ++m_receivedCallbacks;
  }

  ViewModelInstanceHandle m_handle;
  size_t m_expectedErrors = 0;
  size_t m_receivedErrors = 0;
  int m_receivedCallbacks = 0;
};

TEST_CASE("View Model Blob Property Set", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_blob_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelBlobPropertyListener tester;

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);

  // Blobs don't have a "get" equivalent so we test them with a run once
  // directly.
  std::vector<uint8_t> blobData = {0xA, 0xB, 0xC};
  auto blobHandle = commandQueue->decodeBlob(blobData);
  commandQueue->setViewModelInstanceBlob(tester.m_handle, "xml", blobHandle);

  commandQueue->runOnce(
      [blobHandle, blobData, handle = tester.m_handle](CommandServer* server) {
        auto blob = server->getBlob(blobHandle);
        CHECK(blob != nullptr);
        auto viewModel = server->getViewModelInstance(handle);
        CHECK(viewModel != nullptr);
        auto blobProperty = viewModel->propertyBlob("xml");
        CHECK(blobProperty != nullptr);
        CHECK(blobProperty->testing_value() == blob);
        CHECK(blob->bytes().size() == blobData.size());
      });

  // A deleted (unknown) blob handle should report an error and leave the
  // property untouched.
  auto deletedBlobHandle = commandQueue->decodeBlob(blobData);
  commandQueue->deleteBlob(deletedBlobHandle);
  commandQueue->setViewModelInstanceBlob(
      tester.m_handle,
      "xml",
      deletedBlobHandle);
  ++tester.m_expectedErrors;

  commandQueue->runOnce(
      [blobHandle, handle = tester.m_handle](CommandServer* server) {
        auto blob = server->getBlob(blobHandle);
        CHECK(blob != nullptr);
        auto viewModel = server->getViewModelInstance(handle);
        CHECK(viewModel != nullptr);
        auto blobProperty = viewModel->propertyBlob("xml");
        CHECK(blobProperty != nullptr);
        CHECK(blobProperty->testing_value() == blob);
      });

  // Bad property path.
  commandQueue->setViewModelInstanceBlob(tester.m_handle, "Blah", blobHandle);
  ++tester.m_expectedErrors;

  // Setting a null blob handle should clear the property.
  commandQueue->setViewModelInstanceBlob(
      tester.m_handle,
      "xml",
      RIVE_NULL_HANDLE);

  commandQueue->runOnce([handle = tester.m_handle](CommandServer* server) {
    auto viewModel = server->getViewModelInstance(handle);
    CHECK(viewModel != nullptr);
    auto blobProperty = viewModel->propertyBlob("xml");
    CHECK(blobProperty != nullptr);
    CHECK(blobProperty->testing_value() == nullptr);
  });

  // Setting on a deleted view model instance should report an error.
  commandQueue->deleteViewModelInstance(tester.m_handle);
  commandQueue->setViewModelInstanceBlob(tester.m_handle, "xml", blobHandle);
  ++tester.m_expectedErrors;

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(tester.m_expectedErrors == tester.m_receivedErrors);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("View Model Blob Property Subscription", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  // Same-thread server so the subscription pass at the end of
  // processCommands is deterministic.
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_blob_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelBlobPropertyListener tester;

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);

  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "xml",
      DataType::assetBlob);

  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Bad property",
      DataType::assetBlob);
  ++tester.m_expectedErrors;

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.size() == 1);
  });

  auto blobHandle = commandQueue->decodeBlob(std::vector<uint8_t>{1, 2, 3});
  commandQueue->setViewModelInstanceBlob(tester.m_handle, "xml", blobHandle);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(tester.m_receivedCallbacks == 1);

  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "xml",
      DataType::assetBlob);

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.empty());
  });

  server.processCommands();
  commandQueue->processMessages();

  CHECK(tester.m_expectedErrors == tester.m_receivedErrors);

  commandQueue->disconnect();
}

class AsyncSubListener : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == m_handle);
    CHECK(!m_hasCallback);
    m_hasCallback = true;
    // we are just expecting the one sub so the value should be correct
    CHECK(data.numberValue == 10);
  }

  ViewModelInstanceHandle m_handle;
  bool m_hasCallback = false;
};

// The above tests are to check that all subscription types work and that values
// come through correctly This is just checking to make sure subscriptions work
// while the server is in a seperate thread but we don't care about the exact
// callback happening since that is tested above

TEST_CASE("View Model Property Async Subscriptions", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  AsyncSubListener tester;

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);

  commandQueue->subscribeToViewModelProperty(
      tester.m_handle,
      "Test Num",
      DataType::number);

  commandQueue->setViewModelInstanceNumber(tester.m_handle, "Test Num", 10);

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.size() == 1);
  });

  commandQueue->testing_commandLoopBreak();

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(tester.m_hasCallback);

  commandQueue->unsubscribeToViewModelProperty(
      tester.m_handle,
      "Test Num",
      DataType::number);

  commandQueue->runOnce([](CommandServer* server) {
    auto subs = server->testing_getSubscriptions();
    CHECK(subs.empty());
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "Child listener destruction preserves parent subscriptions",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  auto nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  REQUIRE(stream.is_open());
  auto file = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ViewModelPropertySubscriptionListener parent;
  parent.m_handle = commandQueue->instantiateBlankViewModelInstance(
      file,
      "Test All",
      &parent);
  commandQueue->subscribeToViewModelProperty(
      parent.m_handle,
      "Test Num",
      DataType::number);
  parent.pushExpectation(commandQueue.get(), "Test Num", 10.0f);
  server.processCommands();
  commandQueue->processMessages();
  REQUIRE(parent.m_receivedCallbacks == 1);
  CHECK(parent.m_receivedErrors == 0);

  {
    ViewModelPropertySubscriptionListener child;
    ViewModelInstanceHandle childHandle = RIVE_NULL_HANDLE;

    SECTION("Nested property child")
    {
      childHandle = commandQueue->referenceNestedViewModelInstance(
          parent.m_handle,
          "Test Nested",
          &child);
    }

    SECTION("List element child")
    {
      auto nested = commandQueue->referenceNestedViewModelInstance(
          parent.m_handle,
          "Test Nested");
      commandQueue->insertViewModelInstanceListViewModel(
          parent.m_handle,
          "Test List",
          nested,
          0);
      childHandle = commandQueue->referenceListViewModelInstance(
          parent.m_handle,
          "Test List",
          0,
          &child);
    }

    child.m_handle = childHandle;
    server.processCommands();
    commandQueue->processMessages();
    REQUIRE(server.getViewModelInstance(childHandle) != nullptr);
    CHECK(child.m_receivedErrors == 0);

    parent.pushExpectation(commandQueue.get(), "Test Num", 20.0f);
    server.processCommands();
    commandQueue->processMessages();
    REQUIRE(parent.m_receivedCallbacks == 2);
  }

  parent.pushExpectation(commandQueue.get(), "Test Num", 30.0f);
  server.processCommands();
  commandQueue->processMessages();
  CHECK(parent.m_receivedCallbacks == 3);
  CHECK(parent.m_receivedErrors == 0);

  commandQueue->disconnect();
}

class ListViewModelPropertyListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  ListViewModelPropertyListener(rcp<CommandQueue> queue)
      : m_queue(std::move(queue))
  {}

  virtual void onViewModelListSizeReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string path,
      size_t size) override
  {
    CHECK(handle == m_handle);
    CHECK(path == m_path);
    CHECK(size == m_expectedSize);
    CHECK(requestId == m_requestIdx);
    m_receivedSize = true;
  }

  virtual void onViewModelDeleted(
      const ViewModelInstanceHandle handle,
      uint64_t requestId) override
  {
    CHECK(handle == m_handle);
    CHECK(!n_wasDeleted);
    n_wasDeleted = true;
  }

  void pushRequestExpectation(std::string path, size_t expectedSize)
  {
    m_path = path;
    m_expectedSize = expectedSize;
    ++m_requestIdx;
    m_receivedSize = false;
    m_queue->requestViewModelInstanceListSize(m_handle, m_path, m_requestIdx);

    wait_for_server(m_queue.get());
    m_queue->processMessages();
    CHECK(m_receivedSize);
  }

  void pushExpectation(
      std::string name,
      ViewModelInstanceHandle expectedValueAtIndex1,
      ViewModelInstanceHandle expectedValueAtIndex2,
      int index,
      int index2)
  {
    m_queue->swapViewModelInstanceListValues(m_handle, name, index, index2);
    m_queue->runOnce([handle = m_handle,
                      name,
                      expectedValueAtIndex1,
                      expectedValueAtIndex2,
                      index,
                      index2](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto value1Instance = server->getViewModelInstance(expectedValueAtIndex1);
      CHECK(value1Instance != nullptr);
      auto value2Instance = server->getViewModelInstance(expectedValueAtIndex2);
      CHECK(value2Instance != nullptr);
      auto property = instance->propertyList(name);
      CHECK(property != nullptr);
      CHECK(property->instanceAt(index).get() == value1Instance);
      CHECK(property->instanceAt(index2).get() == value2Instance);
    });
  }

  void pushExpectation(
      std::string name,
      ViewModelInstanceHandle value,
      int index)
  {
    m_queue->insertViewModelInstanceListViewModel(m_handle, name, value, index);
    m_queue->runOnce(
        [handle = m_handle, name, value, index](CommandServer* server) {
          auto instance = server->getViewModelInstance(handle);
          CHECK(instance != nullptr);
          auto property = instance->propertyList(name);
          CHECK(property != nullptr);
          auto valueModel = server->getViewModelInstance(value);
          CHECK(property->instanceAt(index).get() == valueModel);
        });
  }

  void pushExpectation(std::string name, ViewModelInstanceHandle value)
  {
    m_queue->appendViewModelInstanceListViewModel(m_handle, name, value);
    m_queue->runOnce([handle = m_handle, name, value](CommandServer* server) {
      auto instance = server->getViewModelInstance(handle);
      CHECK(instance != nullptr);
      auto property = instance->propertyList(name);
      CHECK(property != nullptr);
      auto valueModel = server->getViewModelInstance(value);
      CHECK(
          property->instanceAt(static_cast<int>(property->size()) - 1).get() ==
          valueModel);
    });
  }

  void pushBadExpectation(
      std::string name,
      ViewModelInstanceHandle value,
      int index)
  {
    m_queue->insertViewModelInstanceListViewModel(m_handle, name, value, index);
  }

  void pushBadExpectation(std::string name, ViewModelInstanceHandle value)
  {
    m_queue->appendViewModelInstanceListViewModel(m_handle, name, value);
  }

  void pushBadExpectation(std::string name, int index, int index2)
  {
    m_queue->swapViewModelInstanceListValues(m_handle, name, index, index2);
  }

  void pushBadRequestExpectation(std::string name)
  {
    m_receivedSize = false;
    m_queue->requestViewModelInstanceListSize(m_handle, name);

    wait_for_server(m_queue.get());
    m_queue->processMessages();
    CHECK(!m_receivedSize);
  }

  rcp<CommandQueue> m_queue;
  ViewModelInstanceHandle m_handle;
  bool n_wasDeleted = false;
  // size callback test values

  std::string m_path;
  size_t m_expectedSize;
  uint64_t m_requestIdx = 1;
  bool m_receivedSize = false;
};

TEST_CASE("List View Model Property Set/Get", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ListViewModelPropertyListener tester(commandQueue);
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  tester.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &tester);
  auto blankHandle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Nested VM");
  auto alternateHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Nested VM",
      "Alternate Nested");
  tester.pushExpectation("Test List", blankHandle);
  tester.pushExpectation("Test List", alternateHandle);
  tester.pushExpectation("Test List", alternateHandle, blankHandle, 2, 3);
  tester.pushRequestExpectation("Test List", 4);
  tester.pushExpectation("Test List", blankHandle, 0);
  tester.pushExpectation("Test List", alternateHandle, 0);
  tester.pushExpectation("Test List", blankHandle, alternateHandle, 0, 1);
  tester.pushRequestExpectation("Test List", 6);

  auto badBlankHandle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "blah");
  auto badAlternateHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Nested VM",
      "blah");
  tester.pushBadExpectation("Test List", badBlankHandle);
  tester.pushBadExpectation("Test List", badAlternateHandle);
  tester.pushBadExpectation("Test List", badBlankHandle, 0);
  tester.pushBadExpectation("Test List", badAlternateHandle, 0);

  tester.pushBadExpectation("blah", blankHandle);
  tester.pushBadExpectation("blah", alternateHandle);
  tester.pushBadExpectation("blah", blankHandle, 0);
  tester.pushBadExpectation("blah", alternateHandle, 0);

  tester.pushBadExpectation("Test List", 10, 1);
  tester.pushBadExpectation("Test List", 0, 10);
  tester.pushBadExpectation("Blah", 0, 1);
  tester.pushBadExpectation("Blah", 10, 1);
  tester.pushBadExpectation("Blah", 0, 10);

  tester.pushRequestExpectation("Test List", 6);

  tester.pushBadRequestExpectation("Blah");

  commandQueue->disconnect();
  serverThread.join();
}

class TestFileErrorListener : public CommandQueue::FileListener
{
public:
  virtual void onFileError(
      const FileHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    ++m_receivedErrors;
  }

  FileHandle m_handle;
  size_t m_receivedErrors = 0;
};

TEST_CASE("file Error Messages", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestFileErrorListener fileListener;

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  fileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  commandQueue->instantiateArtboardNamed(fileListener.m_handle, "Blah");
  commandQueue->instantiateViewModelInstanceNamed(
      fileListener.m_handle,
      "Test All",
      "blah");
  commandQueue->instantiateViewModelInstanceNamed(
      fileListener.m_handle,
      "blah",
      "blah");
  commandQueue->instantiateViewModelInstanceNamed(
      fileListener.m_handle,
      nullptr,
      "blah");

  commandQueue->instantiateDefaultViewModelInstance(
      fileListener.m_handle,
      "Blah");
  commandQueue->instantiateDefaultViewModelInstance(
      fileListener.m_handle,
      nullptr);

  commandQueue->instantiateBlankViewModelInstance(
      fileListener.m_handle,
      "Blah");
  commandQueue->instantiateBlankViewModelInstance(
      fileListener.m_handle,
      nullptr);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(fileListener.m_receivedErrors == 8);

  TestFileErrorListener badFileListener;
  badFileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0),
      &badFileListener);

  commandQueue->instantiateDefaultArtboard(badFileListener.m_handle);
  commandQueue->instantiateDefaultViewModelInstance(
      badFileListener.m_handle,
      nullptr);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();
  CHECK(badFileListener.m_receivedErrors == 3);

  // Artboard with no view model should produce errors for all
  // artboard-based VMI instantiation commands.
  TestFileErrorListener noVMListener;
  std::ifstream noVMStream("assets/entry.riv", std::ios::binary);
  noVMListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(noVMStream), {}),
      &noVMListener);

  auto noVMArtboard = commandQueue->instantiateDefaultArtboard(
      noVMListener.m_handle);

  commandQueue->instantiateBlankViewModelInstance(
      noVMListener.m_handle,
      noVMArtboard);
  commandQueue->instantiateDefaultViewModelInstance(
      noVMListener.m_handle,
      noVMArtboard);
  commandQueue->instantiateViewModelInstanceNamed(
      noVMListener.m_handle,
      noVMArtboard,
      "Nonexistent");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();
  CHECK(noVMListener.m_receivedErrors == 3);

  commandQueue->disconnect();
  serverThread.join();
}

class TestFileListener : public CommandQueue::FileListener
{
public:
  virtual void onArtboardsListed(
      const FileHandle handle,
      uint64_t requestId,
      std::vector<std::string> artboardNames) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    CHECK(artboardNames.size() == m_artboardNames.size());
    for (auto i = 0; i < artboardNames.size(); ++i)
    {
      CHECK(artboardNames[i] == m_artboardNames[i]);
    }

    m_hasCallback = true;
  }

  uint64_t m_requestId;
  FileHandle m_handle;
  std::vector<std::string> m_artboardNames;
  bool m_hasCallback = false;
};

TEST_CASE("listArtboard", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestFileListener fileListener;

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  fileListener.m_artboardNames = {"New Artboard", "New Artboard"};
  fileListener.m_handle = goodFile;

  fileListener.m_requestId = 0x40;
  commandQueue->requestArtboardNames(goodFile, fileListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);

  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));
  fileListener.m_handle = goodFile;
  fileListener.m_hasCallback = false;

  commandQueue->requestArtboardNames(badFile);

  wait_for_server(commandQueue.get());

  CHECK(!fileListener.m_hasCallback);

  commandQueue->processMessages();

  commandQueue->disconnect();
  serverThread.join();
}

class TestFileEnumListener : public CommandQueue::FileListener
{
public:
  virtual void onViewModelEnumsListed(
      const FileHandle handle,
      uint64_t requestId,
      std::vector<ViewModelEnum> enums)
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    CHECK(enums.size() == m_enums.size());
    for (auto i = 0; i < enums.size(); ++i)
    {
      CHECK(enums[i].name == m_enums[i].name);
      for (auto k = 0; k < enums[i].enumerants.size(); ++k)
      {
        CHECK(enums[i].enumerants[k] == m_enums[i].enumerants[k]);
      }
    }

    m_hasCallback = true;
  }

  uint64_t m_requestId;
  FileHandle m_handle;
  std::array<ViewModelEnum, 1> m_enums = {
      ViewModelEnum{"Test Enum Values", {"Value 1", "Value 2"}}};
  bool m_hasCallback = false;
};

TEST_CASE("listEnums", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestFileEnumListener fileListener;

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  fileListener.m_handle = goodFile;

  fileListener.m_requestId = 0x40;
  commandQueue->requestViewModelEnums(goodFile, fileListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);

  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));
  fileListener.m_handle = goodFile;
  fileListener.m_hasCallback = false;

  commandQueue->requestViewModelEnums(badFile);

  wait_for_server(commandQueue.get());

  CHECK(!fileListener.m_hasCallback);

  commandQueue->processMessages();

  commandQueue->disconnect();
  serverThread.join();
}

class TestViewModelInstanceViewModelNameListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceViewModelNameReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string viewModelName) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    CHECK(viewModelName == m_expectedViewModelName);
    m_hasCallback = true;
  }

  virtual void onViewModelInstanceNameReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string instanceName) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    CHECK(instanceName == m_expectedInstanceName);
    m_hasInstanceNameCallback = true;
  }

  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    if (requestId == m_instanceNameErrorRequestId)
    {
      m_hasInstanceNameError = true;
    }
    ++m_receivedErrors;
  }

  uint64_t m_requestId = 0;
  ViewModelInstanceHandle m_handle;
  std::string m_expectedViewModelName;
  std::string m_expectedInstanceName;
  bool m_hasCallback = false;
  bool m_hasInstanceNameCallback = false;
  uint64_t m_instanceNameErrorRequestId = 0;
  bool m_hasInstanceNameError = false;
  int m_receivedErrors = 0;
};

TEST_CASE(
    "requestViewModelInstanceViewModelName and "
    "requestViewModelInstanceName",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestViewModelInstanceViewModelNameListener vmListener;

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);

  ViewModelInstanceHandle vmHandle = commandQueue
                                         ->instantiateDefaultViewModelInstance(
                                             fileHandle,
                                             artboardHandle,
                                             &vmListener);

  vmListener.m_handle = vmHandle;
  vmListener.m_expectedViewModelName = "Test All";
  vmListener.m_expectedInstanceName = "Test Default";
  vmListener.m_requestId = 0x50;

  commandQueue->requestViewModelInstanceViewModelName(
      vmHandle,
      vmListener.m_requestId);
  commandQueue->requestViewModelInstanceName(vmHandle, vmListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(vmListener.m_hasCallback);
  CHECK(vmListener.m_hasInstanceNameCallback);

  // A handle that resolves to a null instance on the server (invalid view
  // model name) should not trigger the success callback but should produce
  // an error on its listener.
  TestViewModelInstanceViewModelNameListener badListener;
  ViewModelInstanceHandle badHandle = commandQueue
                                          ->instantiateViewModelInstanceNamed(
                                              fileHandle,
                                              "Blah",
                                              "Blah",
                                              &badListener);
  badListener.m_handle = badHandle;
  badListener.m_instanceNameErrorRequestId = 0x52;

  commandQueue->requestViewModelInstanceViewModelName(badHandle, 0x51);
  commandQueue->requestViewModelInstanceName(
      badHandle,
      badListener.m_instanceNameErrorRequestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(!badListener.m_hasCallback);
  CHECK(!badListener.m_hasInstanceNameCallback);
  CHECK(badListener.m_hasInstanceNameError);
  CHECK(badListener.m_receivedErrors >= 1);

  commandQueue->disconnect();
  serverThread.join();
}

class TestRenderImageErrorListener : public CommandQueue::RenderImageListener
{
public:
  virtual void onRenderImageError(
      const RenderImageHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    CHECK(!m_hasCallback);
    m_hasCallback = true;
  }

  RenderImageHandle m_handle;
  bool m_hasCallback = false;
};

class TestAudioSourceErrorListener : public CommandQueue::AudioSourceListener
{
public:
  virtual void onAudioSourceError(
      const AudioSourceHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    CHECK(!m_hasCallback);
    m_hasCallback = true;
  }

  AudioSourceHandle m_handle;
  bool m_hasCallback = false;
};

class TestFontErrorListener : public CommandQueue::FontListener
{
public:
  virtual void onFontError(
      const FontHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    CHECK(!m_hasCallback);
    m_hasCallback = true;
  }

  FontHandle m_handle;
  bool m_hasCallback = false;
};

TEST_CASE("render image / audio source / font error", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestRenderImageErrorListener imageListener;
  TestAudioSourceErrorListener audioListener;
  TestFontErrorListener fontListener;

  imageListener.m_handle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024, 0),
      &imageListener);
  audioListener.m_handle = commandQueue->decodeAudio(
      std::vector<uint8_t>(1024, 0),
      &audioListener);
  fontListener.m_handle = commandQueue->decodeFont(
      std::vector<uint8_t>(1024, 0),
      &fontListener);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(imageListener.m_hasCallback);
  CHECK(audioListener.m_hasCallback);
  CHECK(fontListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class TestStateMachineErrorListener : public CommandQueue::StateMachineListener
{
public:
  struct ReceivedViewModelInstance
  {
    ViewModelInstanceHandle handle;
    uint64_t requestId;
  };

  virtual void onStateMachineError(
      const StateMachineHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    m_errorRequestIds.push_back(requestId);
    ++m_receivedErrors;
  }

  virtual void onViewModelInstanceReceived(
      const StateMachineHandle stateMachineHandle,
      uint64_t requestId,
      ViewModelInstanceHandle viewModelInstanceHandle) override
  {
    CHECK(stateMachineHandle == m_handle);
    m_receivedViewModelInstances.push_back(
        {viewModelInstanceHandle, requestId});
  }

  StateMachineHandle m_handle;
  size_t m_receivedErrors = 0;
  std::vector<uint64_t> m_errorRequestIds;
  std::vector<ReceivedViewModelInstance> m_receivedViewModelInstances;
};

TEST_CASE("state machine error", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestStateMachineErrorListener listener;

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);

  listener.m_handle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &listener);
  commandQueue->bindViewModelInstance(listener.m_handle, nullptr);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(listener.m_receivedErrors == 1);

  TestStateMachineErrorListener badListener;
  badListener.m_handle = commandQueue->instantiateDefaultStateMachine(
      nullptr,
      &badListener);

  commandQueue->advanceStateMachine(badListener.m_handle, 0);
  commandQueue->pointerDown(badListener.m_handle, {});
  commandQueue->pointerExit(badListener.m_handle, {});
  commandQueue->pointerUp(badListener.m_handle, {});
  commandQueue->pointerMove(badListener.m_handle, {});

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(badListener.m_receivedErrors == 5);

  commandQueue->disconnect();
  serverThread.join();
}

class TestArtboardErrorListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onArtboardError(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(error.size());
    m_requestIDs.push_back(requestId);
    ++m_receivedErrors;
  }

  size_t m_receivedErrors = 0;
  ArtboardHandle m_handle;
  std::vector<uint64_t> m_requestIDs;
};

TEST_CASE("artboard errors", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  TestArtboardErrorListener artboardListener;

  artboardListener.m_handle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "New Artboard",
      &artboardListener);

  commandQueue->instantiateStateMachineNamed(artboardListener.m_handle, "Blah");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(artboardListener.m_receivedErrors == 1);

  TestArtboardErrorListener badArtboardListener;
  badArtboardListener.m_handle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Blah",
      &badArtboardListener);

  commandQueue->requestStateMachineNames(badArtboardListener.m_handle);
  commandQueue->instantiateDefaultStateMachine(badArtboardListener.m_handle);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(badArtboardListener.m_receivedErrors == 2);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "Set Artboard Volume / Get Artboard Volume errors on invalid handles",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestArtboardErrorListener errorListener;
  auto invalidHandle = reinterpret_cast<rive::ArtboardHandle>(0xFF);
  errorListener.m_handle = invalidHandle;
  commandQueue->setGlobalArtboardListener(&errorListener);

  commandQueue->setArtboardVolume(invalidHandle, 0.5f, 0x51);
  commandQueue->requestArtboardVolume(invalidHandle, 0x52);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(errorListener.m_receivedErrors == 2);
  CHECK(errorListener.m_requestIDs[0] == 0x51);
  CHECK(errorListener.m_requestIDs[1] == 0x52);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "Set Artboard Display Scale errors on an invalid handle",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestArtboardErrorListener errorListener;
  auto invalidHandle = reinterpret_cast<rive::ArtboardHandle>(0xFF);
  errorListener.m_handle = invalidHandle;
  commandQueue->setGlobalArtboardListener(&errorListener);

  commandQueue->setArtboardDisplayScale(invalidHandle, 2.0f, 0x53);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(errorListener.m_receivedErrors == 1);
  CHECK(errorListener.m_requestIDs[0] == 0x53);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "Set Artboard Size / Reset Artboard Size errors on invalid handles",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestArtboardErrorListener errorListener;
  auto invalidHandle = reinterpret_cast<rive::ArtboardHandle>(0xFF);
  errorListener.m_handle = invalidHandle;
  commandQueue->setGlobalArtboardListener(&errorListener);

  commandQueue->setArtboardSize(invalidHandle, 10, 10, 1, 0x51);
  commandQueue->resetArtboardSize(invalidHandle, 0x52);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(errorListener.m_receivedErrors == 2);
  CHECK(errorListener.m_requestIDs[0] == 0x51);
  CHECK(errorListener.m_requestIDs[1] == 0x52);

  commandQueue->disconnect();
  serverThread.join();
}

class TestArtboardListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onStateMachinesListed(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::vector<std::string> stateMachineNames) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    CHECK(stateMachineNames.size() == m_stateMachineNames.size());
    for (auto i = 0; i < stateMachineNames.size(); ++i)
    {
      CHECK(stateMachineNames[i] == m_stateMachineNames[i]);
    }

    m_hasCallback = true;
  }

  uint64_t m_requestId;
  ArtboardHandle m_handle;
  std::vector<std::string> m_stateMachineNames;
  bool m_hasCallback = false;
};

TEST_CASE("listStateMachine", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  TestArtboardListener artboardListener;

  auto artboardHandle = commandQueue->instantiateArtboardNamed(
      goodFile,
      "New Artboard",
      &artboardListener);
  artboardListener.m_stateMachineNames = {"State Machine 1"};
  artboardListener.m_handle = artboardHandle;

  artboardListener.m_requestId = 0x40;
  commandQueue->requestStateMachineNames(
      artboardHandle,
      artboardListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(artboardListener.m_hasCallback);

  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));

  auto badArtbaord = commandQueue->instantiateDefaultArtboard(badFile);

  artboardListener.m_handle = badArtbaord;
  artboardListener.m_hasCallback = false;

  artboardListener.m_requestId = 0x40;
  commandQueue->requestStateMachineNames(
      badArtbaord,
      artboardListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(!artboardListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class TestArtboardSizeListener : public CommandQueue::ArtboardListener
{
public:
  void onArtboardSizeReceived(
      const ArtboardHandle handle,
      uint64_t requestId,
      float width,
      float height) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_requestId);
    m_width = width;
    m_height = height;
    m_hasCallback = true;
  }

  void onArtboardError(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(!error.empty());
    m_hasError = true;
  }

  uint64_t m_requestId = 0;
  ArtboardHandle m_handle = RIVE_NULL_HANDLE;
  float m_width = 0;
  float m_height = 0;
  bool m_hasCallback = false;
  bool m_hasError = false;
};

TEST_CASE("requestArtboardSize", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  TestArtboardSizeListener listener;
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle,
      &listener);
  listener.m_handle = artboardHandle;

  SECTION("returns default artboard size")
  {
    listener.m_requestId = 0x50;
    commandQueue->requestArtboardSize(artboardHandle, listener.m_requestId);

    float expectedWidth = 0;
    float expectedHeight = 0;
    commandQueue->runOnce([artboardHandle, &expectedWidth, &expectedHeight](
                              CommandServer* server) {
      auto artboard = server->getArtboardInstance(artboardHandle);
      expectedWidth = artboard->originalWidth();
      expectedHeight = artboard->originalHeight();
    });

    wait_for_server(commandQueue.get());
    commandQueue->processMessages();

    CHECK(listener.m_hasCallback);
    CHECK(listener.m_width == expectedWidth);
    CHECK(listener.m_height == expectedHeight);
  }

  SECTION("returns size after setArtboardSize")
  {
    commandQueue->setArtboardSize(artboardHandle, 1000, 500);

    listener.m_requestId = 0x51;
    commandQueue->requestArtboardSize(artboardHandle, listener.m_requestId);

    wait_for_server(commandQueue.get());
    commandQueue->processMessages();

    CHECK(listener.m_hasCallback);
    CHECK(listener.m_width == 1000.f);
    CHECK(listener.m_height == 500.f);
  }

  SECTION("reports error for invalid handle")
  {
    rive::ArtboardHandle invalidHandle = reinterpret_cast<rive::ArtboardHandle>(
        0xFF);

    TestArtboardSizeListener globalListener;
    globalListener.m_handle = invalidHandle;
    globalListener.m_requestId = 0x52;
    commandQueue->setGlobalArtboardListener(&globalListener);

    commandQueue->requestArtboardSize(
        invalidHandle,
        globalListener.m_requestId);

    wait_for_server(commandQueue.get());
    commandQueue->processMessages();

    CHECK(!globalListener.m_hasCallback);
    CHECK(globalListener.m_hasError);

    commandQueue->setGlobalArtboardListener(nullptr);
  }

  commandQueue->disconnect();
  serverThread.join();
}

class TestArtboardDefaultViewModelListener
    : public CommandQueue::ArtboardListener
{
public:
  virtual void onArtboardError(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(m_hasErrorCallback == false);
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_error = std::move(error);
    m_hasErrorCallback = true;
  }

  virtual void onDefaultViewModelInfoReceived(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::optional<CommandQueue::DefaultViewModelInfo> info) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);

    m_info = std::move(info);
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  ArtboardHandle m_handle;
  std::optional<CommandQueue::DefaultViewModelInfo> m_info;
  std::string m_error;
  bool m_hasCallback = false;
  bool m_hasErrorCallback = false;
};

TEST_CASE("requestDefaultViewModel", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  TestArtboardDefaultViewModelListener artboardListener;

  auto artboardHandle = commandQueue->instantiateArtboardNamed(
      goodFile,
      "Test Artboard",
      &artboardListener);
  artboardListener.m_handle = artboardHandle;

  artboardListener.m_requestId = 0x40;
  commandQueue->requestDefaultViewModelInfo(
      artboardHandle,
      goodFile,
      artboardListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(artboardListener.m_hasCallback);
  CHECK(!artboardListener.m_hasErrorCallback);
  REQUIRE(artboardListener.m_info.has_value());
  CHECK(artboardListener.m_info->viewModelName == "Test All");
  CHECK(artboardListener.m_info->instanceName == "Test Default");

  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));

  auto badArtbaord = commandQueue->instantiateDefaultArtboard(badFile);

  artboardListener.m_hasCallback = false;

  commandQueue->requestDefaultViewModelInfo(
      badArtbaord,
      goodFile,
      artboardListener.m_requestId);
  commandQueue->requestDefaultViewModelInfo(
      artboardHandle,
      badFile,
      artboardListener.m_requestId);
  commandQueue->requestDefaultViewModelInfo(
      badArtbaord,
      badFile,
      artboardListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(!artboardListener.m_hasCallback);
  CHECK(artboardListener.m_hasErrorCallback);

  std::ifstream tstream("assets/entry.riv", std::ios::binary);
  FileHandle noViewModelFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(tstream), {}));

  TestArtboardDefaultViewModelListener noViewModelListener;
  noViewModelListener.m_handle = commandQueue->instantiateDefaultArtboard(
      noViewModelFile,
      &noViewModelListener);
  noViewModelListener.m_requestId = 0x41;

  TestArtboardDefaultViewModelListener globalListener;
  globalListener.m_handle = noViewModelListener.m_handle;
  globalListener.m_requestId = noViewModelListener.m_requestId;
  commandQueue->setGlobalArtboardListener(&globalListener);

  commandQueue->requestDefaultViewModelInfo(
      noViewModelListener.m_handle,
      noViewModelFile,
      noViewModelListener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(noViewModelListener.m_hasCallback);
  CHECK(!noViewModelListener.m_hasErrorCallback);
  CHECK(!noViewModelListener.m_info.has_value());
  CHECK(globalListener.m_hasCallback);
  CHECK(!globalListener.m_hasErrorCallback);
  CHECK(!globalListener.m_info.has_value());

  commandQueue->setGlobalArtboardListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "requestDefaultViewModel reports a view model missing from the file",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle file = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  TestArtboardDefaultViewModelListener listener;
  listener.m_handle = commandQueue->instantiateArtboardNamed(
      file,
      "Test Artboard",
      &listener);
  listener.m_requestId = 0x42;

  // Point the artboard at a view model the file doesn't have.
  commandQueue->runOnce([handle = listener.m_handle](CommandServer* server) {
    server->getArtboardInstance(handle)->viewModelId(999);
  });
  commandQueue->requestDefaultViewModelInfo(
      listener.m_handle,
      file,
      listener.m_requestId);

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CHECK(listener.m_hasErrorCallback);
  CHECK(
      listener.m_error ==
      "Could not find default view model for artboard when getting default "
      "view model info");
  CHECK(!listener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class TestStateMachineListener : public CommandQueue::StateMachineListener
{
public:
  virtual void onStateMachineDeleted(
      const StateMachineHandle handle,
      uint64_t requestId)
  {
    CHECK(m_handle == handle);
  }

  virtual void onStateMachineSettled(
      const StateMachineHandle handle,
      uint64_t requestId)
  {
    CHECK(m_handle == handle);
    CHECK(m_requestId == requestId);
    m_hasCallbck = true;
  }

  StateMachineHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_requestId = 0;
  bool m_hasCallbck = false;
};

TEST_CASE("bindViewModelInstance", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto viewModelHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "Test All",
      "Test Alternate");

  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboard);

  commandQueue->bindViewModelInstance(stateMachineHandle, viewModelHandle);

  commandQueue->runOnce(
      [stateMachineHandle, viewModelHandle](CommandServer* server) {
        auto stateMachine = server->getStateMachineInstance(stateMachineHandle);
        CHECK(stateMachine != nullptr);
        auto viewModel = server->getViewModelInstance(viewModelHandle);
        CHECK(viewModel != nullptr);

        CHECK(
            stateMachine->artboard()->dataContext()->mainViewModelInstance() ==
            viewModel->instance());
      });

  auto badInstanceHandle = commandQueue->instantiateViewModelInstanceNamed(
      fileHandle,
      "blah",
      "Test Alternate");

  auto badStateMachineHandle = commandQueue->instantiateStateMachineNamed(
      artboard,
      "blah");

  // every combo of good / bad handles

  commandQueue->bindViewModelInstance(stateMachineHandle, badInstanceHandle);
  commandQueue->bindViewModelInstance(badStateMachineHandle, viewModelHandle);
  commandQueue->bindViewModelInstance(badStateMachineHandle, badInstanceHandle);

  server.processCommands();
  commandQueue->processMessages();

  commandQueue->disconnect();
}

TEST_CASE("advanceStateMachine", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/settler.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(goodFile);

  TestStateMachineListener stateMachineListener;
  stateMachineListener.m_handle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &stateMachineListener);

  commandQueue->advanceStateMachine(stateMachineListener.m_handle, 10);
  commandQueue->advanceStateMachine(
      stateMachineListener.m_handle,
      10.0,
      stateMachineListener.m_requestId);
  // the last advance is what actually settles the statemachine, so we store
  // that id.

  stateMachineListener.m_requestId = 0x50;
  commandQueue->advanceStateMachine(
      stateMachineListener.m_handle,
      10.0,
      stateMachineListener.m_requestId);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_hasCallbck);

  TestStateMachineListener badStateMachineListener;

  badStateMachineListener.m_handle = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "blah blah",
      &badStateMachineListener);
  badStateMachineListener.m_requestId = 0x51;
  commandQueue->advanceStateMachine(
      badStateMachineListener.m_handle,
      10,
      badStateMachineListener.m_requestId);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(!badStateMachineListener.m_hasCallbck);
}

class DeleteFileListener : public CommandQueue::FileListener
{
public:
  virtual void onFileDeleted(const FileHandle handle, uint64_t requestId)
      override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  FileHandle m_handle;
  bool m_hasCallback = false;
};

class DeleteArtboardListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onArtboardDeleted(
      const ArtboardHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  ArtboardHandle m_handle;
  bool m_hasCallback = false;
};

class DeleteStateMachineListener : public CommandQueue::StateMachineListener
{
public:
  virtual void onStateMachineDeleted(
      const StateMachineHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  StateMachineHandle m_handle;
  bool m_hasCallback = false;
};

class DeleteRenderImageListener : public CommandQueue::RenderImageListener
{
public:
  virtual void onRenderImageDeleted(
      const RenderImageHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId;
  RenderImageHandle m_handle;
  bool m_hasCallback = false;
};

TEST_CASE("listenerDeleteCallbacks", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  DeleteFileListener fileListener;
  DeleteArtboardListener artboardListener;
  DeleteStateMachineListener stateMachineListener;
  DeleteRenderImageListener renderImageListener;

  std::ifstream stream("assets/entry.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  auto artboardHandle = commandQueue->instantiateArtboardNamed(
      goodFile,
      "New Artboard",
      &artboardListener);

  auto stateMachineHandle = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "",
      &stateMachineListener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto renderImage = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &renderImageListener);

  fileListener.m_handle = goodFile;
  artboardListener.m_handle = artboardHandle;
  stateMachineListener.m_handle = stateMachineHandle;
  renderImageListener.m_handle = renderImage;

  CHECK(!fileListener.m_hasCallback);
  CHECK(!artboardListener.m_hasCallback);
  CHECK(!stateMachineListener.m_hasCallback);
  CHECK(!renderImageListener.m_hasCallback);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!fileListener.m_hasCallback);
  CHECK(!artboardListener.m_hasCallback);
  CHECK(!stateMachineListener.m_hasCallback);
  CHECK(!renderImageListener.m_hasCallback);

  stateMachineListener.m_requestId = 0x50;
  commandQueue->deleteStateMachine(
      stateMachineHandle,
      stateMachineListener.m_requestId);
  artboardListener.m_requestId = 0x51,
  commandQueue->deleteArtboard(artboardHandle, artboardListener.m_requestId);
  fileListener.m_requestId = 0x52;
  commandQueue->deleteFile(goodFile, fileListener.m_requestId);
  renderImageListener.m_requestId = 0x53;
  commandQueue->deleteImage(renderImage, renderImageListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);
  CHECK(artboardListener.m_hasCallback);
  CHECK(stateMachineListener.m_hasCallback);
  CHECK(renderImageListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class LoadedFileListener : public CommandQueue::FileListener
{
public:
  virtual void onFileLoaded(const FileHandle handle, uint64_t requestId)
      override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0x10;
  FileHandle m_handle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

TEST_CASE("fileLoadedCallback", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/entry.riv", std::ios::binary);

  LoadedFileListener fileListener;

  fileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener,
      fileListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);

  LoadedFileListener badFileListener;
  badFileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(1024, {}),
      &badFileListener,
      badFileListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!badFileListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class ArtboardInstantiatedListener : public CommandQueue::FileListener
{
public:
  virtual void onArtboardInstantiated(
      const FileHandle fileHandle,
      uint64_t requestId,
      ArtboardHandle artboardHandle) override
  {
    CHECK(fileHandle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(artboardHandle == m_artboardHandle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0;
  FileHandle m_handle = RIVE_NULL_HANDLE;
  ArtboardHandle m_artboardHandle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

TEST_CASE("artboardInstantiatedCallback", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/two_artboards.riv", std::ios::binary);

  ArtboardInstantiatedListener fileListener;

  fileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  fileListener.m_artboardHandle = commandQueue->instantiateArtboardNamed(
      fileListener.m_handle,
      "One");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);

  // Bad artboard name should not trigger the callback.
  ArtboardInstantiatedListener badListener;

  std::ifstream stream2("assets/two_artboards.riv", std::ios::binary);
  badListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &badListener);

  commandQueue->instantiateArtboardNamed(badListener.m_handle, "Blah");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!badListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class StateMachineInstantiatedListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onStateMachineInstantiated(
      const ArtboardHandle artboardHandle,
      uint64_t requestId,
      StateMachineHandle stateMachineHandle) override
  {
    CHECK(artboardHandle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(stateMachineHandle == m_stateMachineHandle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0;
  ArtboardHandle m_handle = RIVE_NULL_HANDLE;
  StateMachineHandle m_stateMachineHandle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

TEST_CASE("stateMachineInstantiatedCallback", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/multiple_state_machines.riv", std::ios::binary);

  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  StateMachineInstantiatedListener artboardListener;

  artboardListener.m_handle = commandQueue->instantiateDefaultArtboard(
      fileHandle,
      &artboardListener);

  artboardListener.m_stateMachineHandle = commandQueue
                                              ->instantiateStateMachineNamed(
                                                  artboardListener.m_handle,
                                                  "one");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(artboardListener.m_hasCallback);

  // Bad state machine name should not trigger the callback.
  StateMachineInstantiatedListener badListener;

  badListener.m_handle = commandQueue->instantiateDefaultArtboard(
      fileHandle,
      &badListener);

  commandQueue->instantiateStateMachineNamed(
      badListener.m_handle,
      "blahblahblah");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!badListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class ViewModelInstanceInstantiatedListener : public CommandQueue::FileListener
{
public:
  virtual void onViewModelInstanceInstantiated(
      const FileHandle fileHandle,
      uint64_t requestId,
      ViewModelInstanceHandle viewModelInstanceHandle) override
  {
    CHECK(fileHandle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(viewModelInstanceHandle == m_viewModelInstanceHandle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0;
  FileHandle m_handle = RIVE_NULL_HANDLE;
  ViewModelInstanceHandle m_viewModelInstanceHandle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

TEST_CASE("viewModelInstanceInstantiatedCallback", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);

  ViewModelInstanceInstantiatedListener fileListener;

  fileListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  fileListener
      .m_viewModelInstanceHandle = commandQueue
                                       ->instantiateViewModelInstanceNamed(
                                           fileListener.m_handle,
                                           "Test All",
                                           "Test Alternate");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(fileListener.m_hasCallback);

  // Bad view model instance name should not trigger the callback.
  ViewModelInstanceInstantiatedListener badListener;

  std::ifstream stream2("assets/data_bind_test_cmdq.riv", std::ios::binary);
  badListener.m_handle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &badListener);

  commandQueue->instantiateViewModelInstanceNamed(
      badListener.m_handle,
      "Test All",
      "Blah");

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!badListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

class ReferencedViewModelInstanceInstantiatedListener
    : public CommandQueue::FileListener
{
public:
  void onViewModelInstanceInstantiated(
      const FileHandle fileHandle,
      uint64_t requestId,
      ViewModelInstanceHandle viewModelInstanceHandle) override
  {
    CHECK(fileHandle == RIVE_NULL_HANDLE);
    m_handles[requestId] = viewModelInstanceHandle;
  }

  std::unordered_map<uint64_t, ViewModelInstanceHandle> m_handles;
};

TEST_CASE("referencedViewModelInstanceInstantiatedCallback", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);

  auto fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto parent = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Test All");
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  ReferencedViewModelInstanceInstantiatedListener listener;
  commandQueue->setGlobalFileListener(&listener);

  auto nested = commandQueue->referenceNestedViewModelInstance(
      parent,
      "Test Nested",
      nullptr,
      31);
  commandQueue
      ->insertViewModelInstanceListViewModel(parent, "Test List", nested, 0);
  auto listItem = commandQueue->referenceListViewModelInstance(
      parent,
      "Test List",
      0,
      nullptr,
      32);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  REQUIRE(listener.m_handles.size() == 2);
  CHECK(listener.m_handles.at(31) == nested);
  CHECK(listener.m_handles.at(32) == listItem);

  commandQueue->setGlobalFileListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}

class DecodedImageListener : public CommandQueue::RenderImageListener
{
public:
  virtual void onRenderImageDecoded(
      const RenderImageHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0x10;
  RenderImageHandle m_handle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

class DecodedAudioListener : public CommandQueue::AudioSourceListener
{
public:
  virtual void onAudioSourceDecoded(
      const AudioSourceHandle handle,
      uint64_t requestId) override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0x10;
  AudioSourceHandle m_handle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

class DecodedFontListener : public CommandQueue::FontListener
{
public:
  virtual void onFontDecoded(const FontHandle handle, uint64_t requestId)
      override
  {
    CHECK(requestId == m_requestId);
    CHECK(handle == m_handle);
    m_hasCallback = true;
  }

  uint64_t m_requestId = 0x10;
  FontHandle m_handle = RIVE_NULL_HANDLE;
  bool m_hasCallback = false;
};

TEST_CASE("decodedCallbacks", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/entry.riv", std::ios::binary);

  DecodedImageListener imageListener;
  DecodedAudioListener audioListener;
  DecodedFontListener fontListener;

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  imageListener.m_handle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}),
      &imageListener,
      imageListener.m_requestId);

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  audioListener.m_handle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}),
      &audioListener,
      audioListener.m_requestId);

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  fontListener.m_handle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}),
      &fontListener,
      fontListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(imageListener.m_hasCallback);
  CHECK(audioListener.m_hasCallback);
  CHECK(fontListener.m_hasCallback);

  DecodedImageListener badimageListener;
  DecodedAudioListener badaudioListener;
  DecodedFontListener badfontListener;

  badimageListener.m_handle = commandQueue->decodeImage(
      std::vector<uint8_t>(1024, {}),
      &badimageListener,
      badimageListener.m_requestId);

  badaudioListener.m_handle = commandQueue->decodeAudio(
      std::vector<uint8_t>(1024, {}),
      &badaudioListener,
      badaudioListener.m_requestId);

  badfontListener.m_handle = commandQueue->decodeFont(
      std::vector<uint8_t>(1024, {}),
      &badfontListener,
      badfontListener.m_requestId);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!badimageListener.m_hasCallback);
  CHECK(!badaudioListener.m_hasCallback);
  CHECK(!badfontListener.m_hasCallback);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("listenerLifeTimes", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/entry.riv", std::ios::binary);

  CommandQueue::FileListener fileListener;
  CommandQueue::ArtboardListener artboardListener;
  CommandQueue::StateMachineListener stateMachineListener;

  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  auto artboardHandle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "New Artboard",
      &artboardListener);

  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &stateMachineListener);

  commandQueue->requestArtboardNames(fileHandle);
  commandQueue->requestStateMachineNames(artboardHandle);

  CHECK(commandQueue->testing_getFileListener(fileHandle));
  CHECK(commandQueue->testing_getArtboardListener(artboardHandle));
  CHECK(commandQueue->testing_getStateMachineListener(stateMachineHandle));

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();

  CommandQueue::FileListener deleteFileListener;
  CommandQueue::ArtboardListener deleteArtboardListener;
  CommandQueue::StateMachineListener deleteStateMachineListener;

  FileHandle dFileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &deleteFileListener);

  auto dArtboardHandle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "New Artboard",
      &deleteArtboardListener);

  auto dStateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &deleteStateMachineListener);

  CHECK(commandQueue->testing_getFileListener(dFileHandle));
  CHECK(commandQueue->testing_getArtboardListener(dArtboardHandle));
  CHECK(commandQueue->testing_getStateMachineListener(dStateMachineHandle));

  commandQueue->deleteFile(dFileHandle);
  commandQueue->deleteArtboard(dArtboardHandle);
  commandQueue->deleteStateMachine(dStateMachineHandle);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(commandQueue->testing_getFileListener(dFileHandle));
  CHECK(commandQueue->testing_getArtboardListener(dArtboardHandle));
  CHECK(commandQueue->testing_getStateMachineListener(dStateMachineHandle));

  commandQueue->disconnect();
  serverThread.join();

  FileHandle fh;

  {
    CommandQueue::FileListener listener;
    fh = commandQueue->loadFile(std::vector<uint8_t>(100 * 1024, 0), &listener);
    CHECK(commandQueue->testing_getFileListener(fh));
  }

  CHECK(!commandQueue->testing_getFileListener(fh));

  ArtboardHandle ah;
  {
    CommandQueue::ArtboardListener listener;
    ah = commandQueue->instantiateDefaultArtboard(fh, &listener);
    CHECK(commandQueue->testing_getArtboardListener(ah));
  }
  CHECK(!commandQueue->testing_getArtboardListener(ah));

  StateMachineHandle sh;
  {
    CommandQueue::StateMachineListener listener;
    sh = commandQueue->instantiateDefaultStateMachine(ah, &listener);
    CHECK(commandQueue->testing_getStateMachineListener(sh));
  }
  CHECK(!commandQueue->testing_getStateMachineListener(sh));

  CHECK(commandQueue->testing_getFileListener(fileHandle));
  CHECK(commandQueue->testing_getArtboardListener(artboardHandle));
  CHECK(commandQueue->testing_getStateMachineListener(stateMachineHandle));

  // If we move we should now point to the new listener
  CommandQueue::FileListener newFileListener = std::move(fileListener);
  auto listenerPtr = commandQueue->testing_getFileListener(fileHandle);
  CHECK(&newFileListener == listenerPtr);

  CommandQueue::ArtboardListener newArtboardListener = std::move(
      artboardListener);
  auto listenerPtr1 = commandQueue->testing_getArtboardListener(artboardHandle);
  CHECK(&newArtboardListener == listenerPtr1);

  CommandQueue::StateMachineListener newStateMachineListener = std::move(
      stateMachineListener);
  auto listenerPtr2 = commandQueue->testing_getStateMachineListener(
      stateMachineHandle);
  CHECK(&newStateMachineListener == listenerPtr2);

  // force unref the commandQueue to ensure it stays alive for listeners
  commandQueue.reset();

  // after this we are checking the destructors for fileListener,
  // artboardListener and stateMachineListener as they should gracefully
  // remove themselves from the commandQeueue even though the ref here is gone
}

TEST_CASE("empty test for code cove", "[CommandQueue]")
{
  CommandQueue::FileListener fileL;
  CommandQueue::ArtboardListener artboardL;
  CommandQueue::StateMachineListener statemachineL;

  std::vector<std::string> emptyVector;

  fileL.onFileDeleted(0, 0);
  fileL.onArtboardsListed(0, 0, emptyVector);

  artboardL.onArtboardDeleted(0, 0);
  artboardL.onStateMachinesListed(0, 0, emptyVector);

  statemachineL.onStateMachineDeleted(0, 0);
  statemachineL.onStateMachineSettled(0, 0);

  CHECK(true);
}

// Helps with repetition of checks in the following test
void checkStateMachineBool(
    rcp<CommandQueue>& commandQueue,
    StateMachineHandle handle,
    const char* boolName,
    bool expectedValue)
{
  commandQueue->runOnce([handle, boolName, expectedValue](
                            CommandServer* server) {
    rive::StateMachineInstance* sm = server->getStateMachineInstance(handle);
    CHECK(sm->getBool(boolName)->value() == expectedValue);
  });
}

void setStateMachineBool(
    rcp<CommandQueue>& commandQueue,
    StateMachineHandle handle,
    const char* boolName,
    bool value)
{
  commandQueue->runOnce([handle, boolName, value](CommandServer* server) {
    server->getStateMachineInstance(handle)->getBool(boolName)->value(value);
  });
}

TEST_CASE("pointer input", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/pointer_events.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);

  commandQueue->runOnce(
      [fileHandle, artboardHandle, smHandle](CommandServer* server) {
        CHECK(fileHandle != RIVE_NULL_HANDLE);
        CHECK(server->getFile(fileHandle) != nullptr);
        CHECK(artboardHandle != RIVE_NULL_HANDLE);
        CHECK(server->getArtboardInstance(artboardHandle) != nullptr);
        CHECK(smHandle != RIVE_NULL_HANDLE);
        CHECK(server->getStateMachineInstance(smHandle) != nullptr);
      });

  // Prime for events by advancing once
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  // The listener object in the bottom-left corner,
  // which toggles `isDown` when receiving down events.
  Vec2D toggleOnDownCorner(425.0f, 425.0f);
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerUp(smHandle, {.position = toggleOnDownCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  // The listener object in the top-left corner,
  // which toggles `isDown` when receiving down or up events.
  Vec2D toggleOnDownOrUpCorner(75.0f, 75.0f);
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerUp(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  // Cancellation over an Up listener must leave the Down action unchanged.
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownOrUpCorner});
  commandQueue->pointerCancel(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownOrUpCorner});
  commandQueue->pointerUp(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  // The listener object in the top-right corner,
  // which toggles `isDown` when hovered.
  Vec2D toggleOnHoverCorner(425.0f, 75.0f);
  // Center, which has no pointer listener.
  Vec2D center(250.0f, 250.0f);
  commandQueue->pointerMove(smHandle, {.position = center});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);
  commandQueue->pointerMove(smHandle, {.position = toggleOnHoverCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerMove(smHandle, {.position = center});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerMove(smHandle, {.position = toggleOnHoverCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  // A position off of the artboard, which can be used for pointer exits.
  Vec2D offArtboard(-25.0f, -25.0f);
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  // Slide off while "holding down" the pointer.
  commandQueue->pointerExit(smHandle, {.position = offArtboard});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  // Release the pointer while off the artboard - should not toggle
  commandQueue->pointerUp(smHandle, {.position = offArtboard});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  // Reset
  commandQueue->pointerUp(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  // New test, sliding off and back, but this time releasing back on the
  // artboard.
  commandQueue->pointerDown(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerExit(smHandle, {.position = offArtboard});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerMove(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", true);
  commandQueue->pointerUp(smHandle, {.position = toggleOnDownOrUpCorner});
  checkStateMachineBool(commandQueue, smHandle, "isDown", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("pointer buttons", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  // A full-artboard shape with a secondary click listener that sets the
  // "clicked" bool, exported by rive_core's pointer_button_export_test.dart.
  std::ifstream stream("assets/pointer_button_secondary.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  Vec2D center(250.0f, 250.0f);
  checkStateMachineBool(commandQueue, smHandle, "clicked", false);

  // The default button is primary, which this listener ignores.
  commandQueue->pointerDown(smHandle, {.position = center});
  commandQueue->pointerUp(smHandle, {.position = center});
  checkStateMachineBool(commandQueue, smHandle, "clicked", false);

  commandQueue->pointerDown(
      smHandle,
      {.position = center, .button = PointerButton::secondary});
  commandQueue->pointerUp(
      smHandle,
      {.position = center, .button = PointerButton::secondary});
  checkStateMachineBool(commandQueue, smHandle, "clicked", true);

  commandQueue->disconnect();
  serverThread.join();
}

// Built from packages/runtime_wasm/js/test/assets/pointer_buttons/scene.rml.
// "Pad" (x 0..200) has down listeners for every button and up listeners for
// primary and secondary; "Plain" (x 200..300) has only a primary click.
static StateMachineHandle instantiatePointerButtons(
    rcp<CommandQueue>& commandQueue)
{
  std::ifstream stream("assets/pointer_buttons.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);
  return smHandle;
}

static CommandQueue::PointerEvent gatedPointerEvent(
    Vec2D position,
    PointerButton button,
    int pointerId = 0)
{
  return {
      .position = position,
      .pointerId = pointerId,
      .button = button,
      .requireButtonListener = true};
}

TEST_CASE(
    "gated secondary press and release over a secondary listener reach it",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a gated release consumes the record of its press",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);
  setStateMachineBool(commandQueue, smHandle, "secondaryUp", false);
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "an ungated release consumes the record of its press",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  commandQueue->pointerUp(
      smHandle,
      {.position = pad, .button = PointerButton::secondary});
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);
  setStateMachineBool(commandQueue, smHandle, "secondaryUp", false);
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a delivered press keeps its release through an exit",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  commandQueue->pointerExit(smHandle, {.position = pad});
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a pointer cancel drops the release of a delivered press",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  commandQueue->pointerCancel(smHandle, {.position = pad});
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a pointer cancel keeps the delivered presses of other pointers",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  commandQueue->pointerCancel(smHandle, {.position = pad, .pointerId = 1});
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gated secondary press where no listener wants it drops its release",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(plain, PointerButton::secondary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "ungated secondary release reaches an up listener without its press",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      {.position = plain, .button = PointerButton::secondary});
  commandQueue->pointerUp(
      smHandle,
      {.position = pad, .button = PointerButton::secondary});
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a dropped press replaces an earlier delivered press of the same button",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  commandQueue->pointerExit(smHandle, {.position = pad});
  // Plain has no secondary listener, so this press is dropped.
  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(plain, PointerButton::secondary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "an ungated press replaces an earlier delivered press of the same button",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  commandQueue->pointerExit(smHandle, {.position = pad});
  commandQueue->pointerDown(
      smHandle,
      {.position = plain, .button = PointerButton::secondary});
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a dropped press keeps the delivered presses of other pointers",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryDown", true);
  // Plain has no secondary listener, so pointer 1's press is dropped.
  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(plain, PointerButton::secondary, 1));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gated primary input is unchanged",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  Vec2D plain(250.0f, 100.0f);
  Vec2D outside(350.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(plain, PointerButton::primary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(plain, PointerButton::primary));
  checkStateMachineBool(commandQueue, smHandle, "plainClick", true);

  // Primary releases aren't gated even when their press hit nothing.
  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(outside, PointerButton::primary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::primary));
  checkStateMachineBool(commandQueue, smHandle, "primaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gated middle press reaches a middle listener",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::middle));
  checkStateMachineBool(commandQueue, smHandle, "middleDown", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a release keeps the delivered presses of other buttons",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::middle));
  checkStateMachineBool(commandQueue, smHandle, "middleDown", true);
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::middle));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a gated release needs a delivered press of its own button",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);

  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(pad, PointerButton::middle));
  checkStateMachineBool(commandQueue, smHandle, "middleDown", true);
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a press past the last free slot takes the first pointer's slot",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  Vec2D pad(100.0f, 100.0f);
  const int lastPointer = static_cast<int>(
      CommandServer::kMaxDeliveredPressPointers);

  for (int pointerId = 0; pointerId <= lastPointer; ++pointerId)
  {
    commandQueue->pointerDown(
        smHandle,
        gatedPointerEvent(pad, PointerButton::secondary, pointerId));
  }

  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(pad, PointerButton::secondary, 0));
  checkStateMachineBool(commandQueue, smHandle, "secondaryUp", false);

  for (int pointerId = 1; pointerId <= lastPointer; ++pointerId)
  {
    setStateMachineBool(commandQueue, smHandle, "secondaryUp", false);
    commandQueue->pointerUp(
        smHandle,
        gatedPointerEvent(pad, PointerButton::secondary, pointerId));
    checkStateMachineBool(commandQueue, smHandle, "secondaryUp", true);
  }

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "a five finger touch reaches the state machine with the gate on",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  StateMachineHandle smHandle = instantiatePointerButtons(commandQueue);
  constexpr int fingerCount = 5;

  for (int finger = 0; finger < fingerCount; ++finger)
  {
    setStateMachineBool(commandQueue, smHandle, "primaryDown", false);
    commandQueue->pointerDown(
        smHandle,
        gatedPointerEvent(
            Vec2D(20.0f + finger * 40.0f, 100.0f),
            PointerButton::primary,
            finger));
    checkStateMachineBool(commandQueue, smHandle, "primaryDown", true);
  }

  for (int finger = 0; finger < fingerCount; ++finger)
  {
    setStateMachineBool(commandQueue, smHandle, "primaryUp", false);
    commandQueue->pointerUp(
        smHandle,
        gatedPointerEvent(
            Vec2D(20.0f + finger * 40.0f, 100.0f),
            PointerButton::primary,
            finger));
    checkStateMachineBool(commandQueue, smHandle, "primaryUp", true);
  }

  commandQueue->disconnect();
  serverThread.join();
}

#if defined(WITH_RIVE_SCRIPTING_LUAU) && defined(WITH_RIVE_TOOLS)
// nested_script_hit.riv is unsigned, so only tools builds run its script.
// Game's script node counts every press it hears in the view model's "downs".
TEST_CASE(
    "a gated secondary press doesn't reach a script node",
    "[CommandQueue][pointer_button_gate]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/nested_script_hit.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "Game");
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  auto viewModelHandle = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "H");
  commandQueue->bindViewModelInstance(smHandle, viewModelHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  Vec2D inside(150.0f, 150.0f);
  commandQueue->pointerDown(
      smHandle,
      gatedPointerEvent(inside, PointerButton::secondary));
  commandQueue->pointerUp(
      smHandle,
      gatedPointerEvent(inside, PointerButton::secondary));
  commandQueue->runOnce([viewModelHandle](CommandServer* server) {
    CHECK(
        server->getViewModelInstance(viewModelHandle)
            ->propertyNumber("downs")
            ->value() == 0.0f);
  });

  commandQueue->pointerDown(
      smHandle,
      {.position = inside, .button = PointerButton::secondary});
  commandQueue->pointerUp(
      smHandle,
      {.position = inside, .button = PointerButton::secondary});
  commandQueue->runOnce([viewModelHandle](CommandServer* server) {
    CHECK(
        server->getViewModelInstance(viewModelHandle)
            ->propertyNumber("downs")
            ->value() == 1.0f);
  });

  commandQueue->disconnect();
  serverThread.join();
}
#endif

namespace
{
class PointerLockListener : public CommandQueue::StateMachineListener
{
public:
  void onPointerLockWanted(const StateMachineHandle, bool wanted, int pointerId)
      override
  {
    m_wanted.push_back(wanted);
    m_pointerId = pointerId;
  }

  std::vector<bool> m_wanted;
  int m_pointerId = -1;
};
} // namespace

TEST_CASE("a locking drag asks the host for the pointer", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/listener_input_values.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  // The file's one listener hears a press; make it a drag that locks.
  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto listener = const_cast<rive::StateMachineListener*>(
        server->getFile(fileHandle)->artboard()->stateMachine(0)->listener(0));
    auto drag = std::make_unique<ListenerInputTypePointerButton>();
    drag->listenerTypeValue((uint32_t)ListenerType::drag);
    listener->replaceListenerInputTypeForTesting(0, std::move(drag));
    listener->listenerFlags((uint8_t)ListenerFlags::lockPointer);
  });
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  PointerLockListener listener;
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &listener);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  auto startDrag = [&](int pointerId) {
    commandQueue->pointerDown(
        smHandle,
        {.position = Vec2D(100.0f, 100.0f), .pointerId = pointerId});
    commandQueue->pointerMove(
        smHandle,
        {.position = Vec2D(150.0f, 150.0f), .pointerId = pointerId});
    wait_for_server(commandQueue.get());
    commandQueue->processMessages();
  };

  SECTION("a host that never said it can lock hears nothing")
  {
    startDrag(0);
    CHECK(listener.m_wanted.empty());
  }

  SECTION("the ask comes with the drag and ends with its release")
  {
    commandQueue->canLockPointer(smHandle, true);
    startDrag(3);
    CHECK(listener.m_wanted == std::vector<bool>{true});
    CHECK(listener.m_pointerId == 3);

    commandQueue->pointerLockChanged(smHandle, true);
    commandQueue->pointerMoveRelative(
        smHandle,
        {.pointerId = 3, .movement = Vec2D(900.0f, 0.0f)});
    wait_for_server(commandQueue.get());
    commandQueue->processMessages();
    CHECK(listener.m_wanted == std::vector<bool>{true});

    commandQueue->pointerUp(
        smHandle,
        {.position = Vec2D(150.0f, 150.0f), .pointerId = 3});
    wait_for_server(commandQueue.get());
    commandQueue->processMessages();
    CHECK(listener.m_wanted == std::vector<bool>{true, false});
  }

  SECTION("a host that refuses is told the ask is over")
  {
    commandQueue->canLockPointer(smHandle, true);
    startDrag(0);
    commandQueue->pointerLockChanged(smHandle, false);
    wait_for_server(commandQueue.get());
    commandQueue->processMessages();
    CHECK(listener.m_wanted == std::vector<bool>{true, false});
  }

  commandQueue->disconnect();
  serverThread.join();
}

// Captures the view model update emitted by rapid_pointer_events.riv when its
// state machine reaches the down-driven state.
class RapidPointerViewModelListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == m_handle);
    CHECK(data.metaData.name == "hasReached");
    CHECK(data.metaData.type == DataType::boolean);
    m_hasReached = data.boolValue;
    ++m_receivedCallbacks;
  }

  ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
  bool m_hasReached = false;
  int m_receivedCallbacks = 0;
};

TEST_CASE("pointer down advances before rapid pointer up", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/rapid_pointer_events.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);

  RapidPointerViewModelListener listener;
  listener.m_handle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &listener);
  auto viewModelHandle = listener.m_handle;
  commandQueue->bindViewModelInstance(smHandle, viewModelHandle);
  commandQueue->subscribeToViewModelProperty(
      viewModelHandle,
      "hasReached",
      DataType::boolean);
  server.processCommands();
  commandQueue->processMessages();
  CHECK(!listener.m_hasReached);
  CHECK(listener.m_receivedCallbacks == 0);

  commandQueue->advanceStateMachine(smHandle, 0.0f);
  commandQueue->pointerDown(smHandle, {.position = Vec2D(250.0f, 250.0f)});
  server.processCommands();
  commandQueue->processMessages();
  CHECK(listener.m_hasReached);
  CHECK(listener.m_receivedCallbacks == 1);

  commandQueue->pointerUp(smHandle, {.position = Vec2D(250.0f, 250.0f)});
  server.processCommands();
  commandQueue->processMessages();
  CHECK(listener.m_hasReached);
  CHECK(listener.m_receivedCallbacks == 1);

  commandQueue->disconnect();
}

static bool aboutEquals(const Vec2D& l, const Vec2D& r, float theta = 0.0001)
{
  auto b = l - r;
  return abs(b.x) < theta && abs(b.y) < theta;
}

TEST_CASE("pointer input translation", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  // artboard is 500x500 so 50x50 should translate to 250,250

  // expected result
  Vec2D expected(250, 250);
  // Inputs
  Vec2D center(50, 50);
  Vec2D size(100, 100);

  commandQueue->runOnce(
      [expected, center, size, smHandle](CommandServer* server) {
        auto instance = server->getStateMachineInstance(smHandle);
        CHECK(instance != nullptr);
        auto translated = server->testing_cursorPosForPointerEvent(
            instance,
            {.fit = Fit::contain, .screenBounds = size, .position = center});
        CHECK(aboutEquals(translated, expected));
      });

  // expected result
  Vec2D expectedTL(125, 125);
  // Inputs
  Vec2D topLeft(25, 25);

  commandQueue->runOnce(
      [expectedTL, topLeft, size, smHandle](CommandServer* server) {
        auto instance = server->getStateMachineInstance(smHandle);
        CHECK(instance != nullptr);
        auto translated = server->testing_cursorPosForPointerEvent(
            instance,
            {.fit = Fit::contain, .screenBounds = size, .position = topLeft});
        CHECK(aboutEquals(translated, expectedTL));
      });

  // expected result
  Vec2D expectedTR(375, 375);
  // Inputs
  Vec2D topRight(75, 75);

  commandQueue->runOnce(
      [expectedTR, topRight, size, smHandle](CommandServer* server) {
        auto instance = server->getStateMachineInstance(smHandle);
        CHECK(instance != nullptr);
        auto translated = server->testing_cursorPosForPointerEvent(
            instance,
            {.fit = Fit::contain, .screenBounds = size, .position = topRight});
        CHECK(aboutEquals(translated, expectedTR));
      });

  // expected result
  Vec2D expectedBR(375, 125);
  // Inputs
  Vec2D bottomRight(75, 25);

  commandQueue->runOnce([bottomRight, expectedBR, size, smHandle](
                            CommandServer* server) {
    auto instance = server->getStateMachineInstance(smHandle);
    CHECK(instance != nullptr);
    auto translated = server->testing_cursorPosForPointerEvent(
        instance,
        {.fit = Fit::contain, .screenBounds = size, .position = bottomRight});
    CHECK(aboutEquals(translated, expectedBR));
  });

  // expected result
  Vec2D expectedBL(125, 375);
  // Inputs
  Vec2D bottomLeft(25, 75);

  commandQueue->runOnce([bottomLeft, expectedBL, size, smHandle](
                            CommandServer* server) {
    auto instance = server->getStateMachineInstance(smHandle);
    CHECK(instance != nullptr);
    auto translated = server->testing_cursorPosForPointerEvent(
        instance,
        {.fit = Fit::contain, .screenBounds = size, .position = bottomLeft});
    CHECK(aboutEquals(translated, expectedBL));
  });

  server.processCommands();
  commandQueue->processMessages();

  commandQueue->disconnect();
}

// clang format is removing the needed space between the func names and the (
// clang-format off
#define DEFINE_TEST_CALLBACK(fun, handleType, expectedRequestId)               \
    bool m_##fun##WasCalled = false;                                           \
    virtual void fun (const handleType handle, uint64_t requestId) override    \
    {                                                                          \
        CHECK(handle == m_handle);                                            \
        CHECK(requestId == expectedRequestId);                                \
        m_##fun##WasCalled = true;                                             \
    }

#define DEFINE_TEST_CALLBACK_ONE_PARAM(fun,                                    \
                                       handleType,                             \
                                       expectedRequestId,                      \
                                       paramType,                              \
                                       param)                                  \
    bool m_##fun##WasCalled = false;                                           \
    virtual void fun (const handleType handle,                                 \
                     uint64_t requestId,                                       \
                     paramType param) override                                 \
    {                                                                          \
        CHECK(handle == m_handle);                                            \
        CHECK(requestId == expectedRequestId);                                \
        CHECK(param == m_##param);                                            \
        m_##fun##WasCalled = true;                                             \
    }

#define DEFINE_TEST_CALLBACK_TWO_PARAM(fun,                                    \
                                       handleType,                             \
                                       expectedRequestId,                      \
                                       paramType,                              \
                                       param,                                  \
                                       param2Type,                             \
                                       param2)                                 \
    bool m_##fun##WasCalled = false;                                           \
    virtual void fun (const handleType handle,                                 \
                     uint64_t requestId,                                       \
                     paramType param,                                          \
                     param2Type param2) override                               \
    {                                                                          \
        CHECK(handle == m_handle);                                            \
        CHECK(requestId == expectedRequestId);                                \
        CHECK(param == m_##param);                                            \
        CHECK(param2 == m_##param2);                                          \
        m_##fun##WasCalled = true;                                             \
    }
// clang-format on
#define CHECK_CALLBACK(obj, func) CHECK(obj.m_##func##WasCalled)

class GlobalFileListener : public CommandQueue::FileListener
{
public:
  virtual void onFileError(
      const FileHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onFileDeleted, FileHandle, 7);
  DEFINE_TEST_CALLBACK(onFileLoaded, FileHandle, 1);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onArtboardInstantiated,
      FileHandle,
      0,
      ArtboardHandle,
      artboardHandle);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelInstanceInstantiated,
      FileHandle,
      0,
      ViewModelInstanceHandle,
      viewModelInstanceHandle);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onArtboardsListed,
      FileHandle,
      2,
      std::vector<std::string>,
      artboardNames);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelsListed,
      FileHandle,
      3,
      std::vector<std::string>,
      viewModelNames);

  DEFINE_TEST_CALLBACK_TWO_PARAM(
      onViewModelInstanceNamesListed,
      FileHandle,
      4,
      std::string,
      viewModelNameI,
      std::vector<std::string>,
      instanceNames);
  DEFINE_TEST_CALLBACK_TWO_PARAM(
      onViewModelPropertiesListed,
      FileHandle,
      5,
      std::string,
      viewModelNameP,
      std::vector<CommandQueue::FileListener::ViewModelPropertyData>,
      properties);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelEnumsListed,
      FileHandle,
      6,
      std::vector<ViewModelEnum>,
      enums);

  FileHandle m_handle;
  ArtboardHandle m_artboardHandle;
  ViewModelInstanceHandle m_viewModelInstanceHandle;
  std::array<std::string, 4> m_artboardNames =
      {"Test Artboard", "Test Transitions", "Test Observation", "Artboard"};
  std::array<std::string, 6> m_viewModelNames = {
      "ListViewModel",
      "Empty VM",
      "Test All",
      "Nested VM",
      "State Transition",
      "Alternate VM"};
  std::array<std::string, 2> m_instanceNames = {
      "Test Default",
      "Test Alternate"};
  std::array<CommandQueue::FileListener::ViewModelPropertyData, 10>
      m_properties = {
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::artboard,
              "Test Artboard"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::list,
              "Test List"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::assetImage,
              "Test Image"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::number,
              "Test Num"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::string,
              "Test String"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::enumType,
              "Test Enum",
              "Test Enum Values"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::boolean,
              "Test Bool"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::color,
              "Test Color"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::trigger,
              "Test Trigger"},
          CommandQueue::FileListener::ViewModelPropertyData{
              DataType::viewModel,
              "Test Nested",
              "Nested VM"}};
  std::array<ViewModelEnum, 1> m_enums = {
      ViewModelEnum{"Test Enum Values", {"Value 1", "Value 2"}}};
  std::string m_viewModelNameI = "Test All";
  std::string m_viewModelNameP = "Test All";
};

class GlobalRenderImageListener : public CommandQueue::RenderImageListener
{
public:
  virtual void onRenderImageError(
      const RenderImageHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onRenderImageDeleted, RenderImageHandle, 8);

  RenderImageHandle m_handle;
};

class GlobalAudioSourceListener : public CommandQueue::AudioSourceListener
{
public:
  virtual void onAudioSourceError(
      const AudioSourceHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onAudioSourceDeleted, AudioSourceHandle, 9);

  AudioSourceHandle m_handle;
};

class GlobalFontListener : public CommandQueue::FontListener
{
public:
  virtual void onFontError(
      const FontHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onFontDeleted, FontHandle, 10);

  FontHandle m_handle;
};

class GlobalBlobAssetListener : public CommandQueue::BlobAssetListener
{
public:
  virtual void onBlobAssetError(
      const BlobAssetHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onBlobAssetDeleted, BlobAssetHandle, 21);

  BlobAssetHandle m_handle;
};

class GlobalArtboardListener : public CommandQueue::ArtboardListener
{
public:
  virtual void onArtboardError(
      const ArtboardHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onArtboardDeleted, ArtboardHandle, 12);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onStateMachineInstantiated,
      ArtboardHandle,
      0,
      StateMachineHandle,
      stateMachineHandle);
  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onStateMachinesListed,
      ArtboardHandle,
      11,
      std::vector<std::string>,
      stateMachineNames);
  bool m_onDefaultViewModelInfoReceivedWasCalled = false;
  virtual void onDefaultViewModelInfoReceived(
      const ArtboardHandle handle,
      uint64_t requestId,
      std::optional<CommandQueue::DefaultViewModelInfo> info) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == 20);
    CHECK(info.has_value());
    if (info)
    {
      CHECK(info->viewModelName == m_viewModelName);
      CHECK(info->instanceName == m_instanceName);
    }
    m_onDefaultViewModelInfoReceivedWasCalled = true;
  }

  ArtboardHandle m_handle;
  StateMachineHandle m_stateMachineHandle;
  std::array<std::string, 1> m_stateMachineNames = {"SM"};
  std::string m_viewModelName = "Test All";
  std::string m_instanceName = "Test Default";
};

class GlobalViewModelInstanceListener
    : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onViewModelDeleted, ViewModelInstanceHandle, 15);

  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelDataReceived,
      ViewModelInstanceHandle,
      13,
      CommandQueue::ViewModelInstanceData,
      instanceData);

  DEFINE_TEST_CALLBACK_TWO_PARAM(
      onViewModelListSizeReceived,
      ViewModelInstanceHandle,
      14,
      std::string,
      path,
      size_t,
      size);

  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelInstanceViewModelNameReceived,
      ViewModelInstanceHandle,
      18,
      std::string,
      viewModelName);

  DEFINE_TEST_CALLBACK_ONE_PARAM(
      onViewModelInstanceNameReceived,
      ViewModelInstanceHandle,
      19,
      std::string,
      instanceName);

  size_t m_size = 2;
  std::string m_path = "Test List";
  std::string m_viewModelName = "Test All";
  std::string m_instanceName = "Test Default";
  ViewModelInstanceHandle m_handle;
  CommandQueue::ViewModelInstanceData m_instanceData = {
      .metaData = PropertyData{DataType::boolean, "Test Bool"},
      .boolValue = true};
};

class GlobalStateMachineListener : public CommandQueue::StateMachineListener
{
public:
  virtual void onStateMachineError(
      const StateMachineHandle,
      uint64_t requestId,
      std::string error) override
  {}

  DEFINE_TEST_CALLBACK(onStateMachineDeleted, StateMachineHandle, 17);
  DEFINE_TEST_CALLBACK(onStateMachineSettled, StateMachineHandle, 16);

  StateMachineHandle m_handle;
};

TEST_CASE("global Listener", "[CommandQueue]")
{
  GlobalStateMachineListener globalStateMachineListener;
  GlobalViewModelInstanceListener globalViewModelInstanceListener;
  GlobalArtboardListener globalArtboardListener;
  GlobalFontListener globalFontListener;
  GlobalAudioSourceListener globalAudioSourceListener;
  GlobalRenderImageListener globalRenderImageListener;
  GlobalBlobAssetListener globalBlobAssetListener;
  GlobalFileListener globalFileListener;

  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  commandQueue->setGlobalFileListener(&globalFileListener);
  commandQueue->setGlobalArtboardListener(&globalArtboardListener);
  commandQueue->setGlobalStateMachineListener(&globalStateMachineListener);
  commandQueue->setGlobalRenderImageListener(&globalRenderImageListener);
  commandQueue->setGlobalAudioSourceListener(&globalAudioSourceListener);
  commandQueue->setGlobalViewModelInstanceListener(
      &globalViewModelInstanceListener);
  commandQueue->setGlobalFontListener(&globalFontListener);
  commandQueue->setGlobalBlobAssetListener(&globalBlobAssetListener);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      nullptr,
      1);
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  auto viewModel = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto renderImage = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  auto audioSource = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto font = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  auto blobAsset = commandQueue->decodeBlob(std::vector<uint8_t>{1, 2, 3});

  globalFileListener.m_handle = fileHandle;
  globalFileListener.m_artboardHandle = artboardHandle;
  globalFileListener.m_viewModelInstanceHandle = viewModel;
  globalArtboardListener.m_handle = artboardHandle;
  globalArtboardListener.m_stateMachineHandle = stateMachineHandle;
  globalStateMachineListener.m_handle = stateMachineHandle;
  globalViewModelInstanceListener.m_handle = viewModel;
  globalRenderImageListener.m_handle = renderImage;
  globalAudioSourceListener.m_handle = audioSource;
  globalFontListener.m_handle = font;
  globalBlobAssetListener.m_handle = blobAsset;

  // 1 is create file or fileLoaded callback
  commandQueue->requestArtboardNames(fileHandle, 2);
  commandQueue->requestViewModelNames(fileHandle, 3);
  commandQueue->requestViewModelInstanceNames(fileHandle, "Test All", 4);
  commandQueue->requestViewModelPropertyDefinitions(fileHandle, "Test All", 5);
  commandQueue->requestViewModelEnums(fileHandle, 6);
  commandQueue->requestStateMachineNames(artboardHandle, 11);
  commandQueue->requestDefaultViewModelInfo(artboardHandle, fileHandle, 20);
  commandQueue->requestViewModelInstanceBool(viewModel, "Test Bool", 13);
  commandQueue->requestViewModelInstanceListSize(viewModel, "Test List", 14);
  commandQueue->requestViewModelInstanceViewModelName(viewModel, 18);
  commandQueue->requestViewModelInstanceName(viewModel, 19);
  commandQueue->advanceStateMachine(stateMachineHandle, 1, 16);
  commandQueue->advanceStateMachine(stateMachineHandle, 1, 16);
  commandQueue->advanceStateMachine(stateMachineHandle, 1, 16);

  commandQueue->deleteFont(font, 10);
  commandQueue->deleteStateMachine(stateMachineHandle, 17);
  commandQueue->deleteArtboard(artboardHandle, 12);
  commandQueue->deleteViewModelInstance(viewModel, 15);
  commandQueue->deleteImage(renderImage, 8);
  commandQueue->deleteFile(fileHandle, 7);
  commandQueue->deleteAudio(audioSource, 9);
  commandQueue->deleteBlob(blobAsset, 21);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK_CALLBACK(globalStateMachineListener, onStateMachineDeleted);
  CHECK_CALLBACK(globalStateMachineListener, onStateMachineSettled);

  CHECK_CALLBACK(globalViewModelInstanceListener, onViewModelDeleted);
  CHECK_CALLBACK(globalViewModelInstanceListener, onViewModelDataReceived);
  CHECK_CALLBACK(globalViewModelInstanceListener, onViewModelListSizeReceived);
  CHECK_CALLBACK(
      globalViewModelInstanceListener,
      onViewModelInstanceViewModelNameReceived);
  CHECK_CALLBACK(
      globalViewModelInstanceListener,
      onViewModelInstanceNameReceived);

  CHECK_CALLBACK(globalArtboardListener, onArtboardDeleted);
  CHECK_CALLBACK(globalArtboardListener, onStateMachineInstantiated);
  CHECK_CALLBACK(globalArtboardListener, onStateMachinesListed);
  CHECK_CALLBACK(globalArtboardListener, onDefaultViewModelInfoReceived);

  CHECK_CALLBACK(globalFileListener, onFileDeleted);
  CHECK_CALLBACK(globalFileListener, onFileLoaded);
  CHECK_CALLBACK(globalFileListener, onArtboardInstantiated);
  CHECK_CALLBACK(globalFileListener, onViewModelInstanceInstantiated);
  CHECK_CALLBACK(globalFileListener, onArtboardsListed);
  CHECK_CALLBACK(globalFileListener, onViewModelsListed);
  CHECK_CALLBACK(globalFileListener, onViewModelEnumsListed);
  CHECK_CALLBACK(globalFileListener, onViewModelPropertiesListed);
  CHECK_CALLBACK(globalFileListener, onViewModelInstanceNamesListed);

  CHECK_CALLBACK(globalFontListener, onFontDeleted);
  CHECK_CALLBACK(globalAudioSourceListener, onAudioSourceDeleted);
  CHECK_CALLBACK(globalRenderImageListener, onRenderImageDeleted);
  CHECK_CALLBACK(globalBlobAssetListener, onBlobAssetDeleted);

  commandQueue->disconnect();
  serverThread.join();
}

static void local_server_thread(CommandServer* server)
{
#ifndef NDEBUG
  // Only exists to satisfy the server's debug-only thread asserts, and the
  // override itself is compiled out with them.
  server->testing_overrideThreadID(std::this_thread::get_id());
#endif
  server->serveUntilDisconnect();
}

TEST_CASE("sync pointer events", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  std::unique_ptr<CommandServer> server = std::make_unique<CommandServer>(
      commandQueue,
      nullContext.get());
  std::thread serverThread(local_server_thread, server.get());

  std::ifstream stream("assets/pointer_events.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateArtboardNamed(
      fileHandle,
      "art-1");
  auto stateMachineHandle = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "sm-1");

  commandQueue->advanceStateMachine(stateMachineHandle, 0.0f);

  wait_for_server(commandQueue.get());
  // Cause as much contention as you can.
  for (int i = 0; i < 20; ++i)
  {
    Vec2D pos(50.0f + i * 10.0f, 50.0f + i * 10.0f);
    commandQueue->pointerDown(stateMachineHandle, {.position = pos});
    commandQueue->pointerUp(stateMachineHandle, {.position = pos});
    commandQueue->pointerMove(stateMachineHandle, {.position = pos});

    commandQueue->advanceStateMachine(stateMachineHandle, 0.1f);

    server->pointerDownSynchronized(stateMachineHandle, {.position = pos});
    server->pointerUpSynchronized(stateMachineHandle, {.position = pos});
    server->pointerMoveSynchronized(stateMachineHandle, {.position = pos});
  }

  commandQueue->deleteStateMachine(stateMachineHandle);

  server->pointerDownSynchronized(stateMachineHandle, {.position = {}});
  server->pointerUpSynchronized(stateMachineHandle, {.position = {}});
  server->pointerMoveSynchronized(stateMachineHandle, {.position = {}});

  wait_for_server(commandQueue.get());

  // Test bad handles
  server->pointerDownSynchronized(stateMachineHandle, {.position = {}});
  server->pointerUpSynchronized(stateMachineHandle, {.position = {}});
  server->pointerMoveSynchronized(stateMachineHandle, {.position = {}});

  wait_for_server(commandQueue.get());
  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("requestViewModelInstanceListClear", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);

  // Listener to verify onViewModelListCleared is delivered.
  class ListClearListener : public CommandQueue::ViewModelInstanceListener
  {
  public:
    ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
    uint64_t m_requestId = 0;
    std::string m_path;
    bool m_hasCallback = false;

    virtual void onViewModelListCleared(
        const ViewModelInstanceHandle handle,
        uint64_t requestId,
        std::string path) override
    {
      CHECK(handle == m_handle);
      CHECK(requestId == m_requestId);
      CHECK(path == m_path);
      m_hasCallback = true;
    }
  };

  ListClearListener listener;
  listener.m_path = "Test List";
  listener.m_requestId = 0x42;

  // Instantiate the view model and register the listener with it.
  auto vmHandle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &listener);
  listener.m_handle = vmHandle;

  // Create one list item and append it to the "Test List" property.
  auto nested1 = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "ListViewModel");

  commandQueue->appendViewModelInstanceListViewModel(
      vmHandle,
      "Test List",
      nested1);

  // Wait for the server to process the appended item and verify size >= 1.
  wait_for_server(commandQueue.get());
  commandQueue->runOnce([vmHandle](CommandServer* server) {
    auto instance = server->getViewModelInstance(vmHandle);
    CHECK(instance != nullptr);
    auto list = instance->propertyList("Test List");
    CHECK(list != nullptr);
    CHECK(list->size() >= 1);
  });

  // Request the server to clear the list (listener request id = 0x42).
  commandQueue->requestViewModelInstanceListClear(
      vmHandle,
      "Test List",
      listener.m_requestId);

  // Wait for the server to process the clear, process messages and verify the
  // listener was called.
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();
  CHECK(listener.m_hasCallback);

  // Verify the list is empty on the server side.
  commandQueue->runOnce([vmHandle](CommandServer* server) {
    auto instance = server->getViewModelInstance(vmHandle);
    CHECK(instance != nullptr);
    auto list = instance->propertyList("Test List");
    CHECK(list != nullptr);
    CHECK(list->size() == 0);
  });

  wait_for_server(commandQueue.get());

  auto badVM = commandQueue->instantiateBlankViewModelInstance(
      fileHandle,
      "Bad");

  // Request the server to clear a bad view model handle.
  commandQueue->requestViewModelInstanceListClear(badVM, "Test List", 0x42);

  // Request the server to clear a bad property.
  commandQueue->requestViewModelInstanceListClear(vmHandle, "Bad", 0x42);

  wait_for_server(commandQueue.get());
  commandQueue->disconnect();
  serverThread.join();
}

// Deleting an artboard deletes its associated state machines. Artboards retain
// their files independently and survive deletion of the originating file
// handle.

TEST_CASE("dependency lifetime management", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      nullptr,
      1);

  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto artboardHandle2 = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto artboardHandle3 = commandQueue->instantiateDefaultArtboard(fileHandle);

  auto stateMachine = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  auto stateMachine_2 = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);

  auto stateMachine2 = commandQueue->instantiateDefaultStateMachine(
      artboardHandle2);
  auto stateMachine2_2 = commandQueue->instantiateDefaultStateMachine(
      artboardHandle2);

  auto stateMachine3 = commandQueue->instantiateDefaultStateMachine(
      artboardHandle2);
  auto stateMachine3_2 = commandQueue->instantiateDefaultStateMachine(
      artboardHandle2);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->getFile(fileHandle) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle2) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine_2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2_2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3_2) != nullptr);
  });

  commandQueue->deleteArtboard(artboardHandle);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->getFile(fileHandle) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle) == nullptr);
    CHECK(server->getArtboardInstance(artboardHandle2) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine) == nullptr);
    CHECK(server->getStateMachineInstance(stateMachine_2) == nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2_2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3_2) != nullptr);
  });

  commandQueue->deleteStateMachine(stateMachine2);

  commandQueue->runOnce([&](CommandServer* server) {
    CHECK(server->getFile(fileHandle) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle) == nullptr);
    CHECK(server->getArtboardInstance(artboardHandle2) != nullptr);
    CHECK(server->getArtboardInstance(artboardHandle3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine) == nullptr);
    CHECK(server->getStateMachineInstance(stateMachine_2) == nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2) == nullptr);
    CHECK(server->getStateMachineInstance(stateMachine2_2) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3) != nullptr);
    CHECK(server->getStateMachineInstance(stateMachine3_2) != nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

class FileAssetsListenerCallback : public CommandQueue::FileListener
{
public:
  void onFileAssetsListed(
      const FileHandle fileHandle,
      uint64_t requestId,
      std::vector<FileAssetData> assets) override
  {
    CHECK(requestId == m_requestId);
    CHECK(fileHandle == m_fileHandle);
    m_assets = std::move(assets);
    m_hasCallback = true;
  }

  void onFileError(
      const FileHandle fileHandle,
      uint64_t requestId,
      std::string error) override
  {
    CHECK(requestId == m_requestId);
    CHECK(fileHandle == m_fileHandle);
    m_errorMessage = std::move(error);
    m_hasError = true;
  }

  bool m_hasCallback = false;
  bool m_hasError = false;
  FileHandle m_fileHandle = RIVE_NULL_HANDLE;
  uint64_t m_requestId = 0;
  std::vector<FileAssetData> m_assets;
  std::string m_errorMessage;
};

TEST_CASE("file assets listed - image asset", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  listener.m_fileHandle = fileHandle;
  listener.m_requestId = 42;

  commandQueue->requestFileAssets(fileHandle, listener.m_requestId);
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  REQUIRE(listener.m_hasCallback);
  REQUIRE(listener.m_assets.size() == 1);

  auto& asset = listener.m_assets[0];
  CHECK(asset.name == "one.png");
  CHECK(asset.uniqueName == "one-45008");
  CHECK(asset.assetID == 45008);
  CHECK(asset.cdnUUID == "edcb1816-8405-4983-acd2-16db48d85df4");
  CHECK(asset.cdnBaseURL == "https://public.uat.rive.app/cdn/uuid");
  CHECK(asset.fileExtension == "png");
  CHECK(asset.type == 105);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("file assets listed - font asset", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  listener.m_fileHandle = fileHandle;
  listener.m_requestId = 43;

  commandQueue->requestFileAssets(fileHandle, listener.m_requestId);
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  REQUIRE(listener.m_hasCallback);
  REQUIRE(listener.m_assets.size() == 1);

  auto& asset = listener.m_assets[0];
  CHECK(asset.name == "Inter");
  CHECK(asset.uniqueName == "Inter-43276");
  CHECK(asset.assetID == 43276);
  CHECK(asset.cdnBaseURL == "https://public.uat.rive.app/cdn/uuid");
  CHECK(asset.fileExtension == "ttf");
  CHECK(asset.type == 141);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("file assets listed - type IDs match runtime", "[CommandQueue]")
{
  uint16_t imageType = ImageAsset::typeKey;
  uint16_t fontType = FontAsset::typeKey;
  uint16_t audioType = AudioAsset::typeKey;
  CHECK(imageType == 105);
  CHECK(fontType == 141);
  CHECK(audioType == 406);
}

TEST_CASE("file assets listed - empty file", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/two_artboards.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  listener.m_fileHandle = fileHandle;
  listener.m_requestId = 44;

  commandQueue->requestFileAssets(fileHandle, listener.m_requestId);
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  REQUIRE(listener.m_hasCallback);
  CHECK(listener.m_assets.empty());

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("file assets listed - invalid handle", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  FileHandle badHandle = reinterpret_cast<FileHandle>(
      static_cast<uintptr_t>(999));
  listener.m_fileHandle = badHandle;
  listener.m_requestId = 45;

  commandQueue->setGlobalFileListener(&listener);
  commandQueue->requestFileAssets(badHandle, listener.m_requestId);
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(!listener.m_hasCallback);
  CHECK(listener.m_hasError);

  commandQueue->setGlobalFileListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("file assets listed - all assets returned", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  listener.m_fileHandle = fileHandle;
  listener.m_requestId = 46;

  commandQueue->requestFileAssets(fileHandle, listener.m_requestId);
  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  REQUIRE(listener.m_hasCallback);

  // Verify the count matches the total file assets (no filtering)
  commandQueue->runOnce([fileHandle, &listener](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    auto allAssets = file->assets();
    CHECK(listener.m_assets.size() == allAssets.size());
  });

  wait_for_server(commandQueue.get());

  commandQueue->disconnect();
  serverThread.join();
}

// ============================================================
// Focus and keyboard/text input
// ============================================================

namespace
{
struct FocusBoolResult
{
  uint64_t requestId;
  bool value;
};

struct FocusStateResult
{
  uint64_t requestId;
  CommandQueue::FocusState focusState;
};

class KeyboardAcceptingFocusable : public Focusable
{
public:
  bool keyInput(Key, KeyModifiers, bool, bool) override { return false; }
  bool textInput(const std::string&) override { return false; }
  void focused() override {}
  void blurred() override {}
  bool acceptsKeyboardInput() const override { return true; }
};

class FocusCommandListener : public CommandQueue::StateMachineListener
{
public:
  void onStateMachineError(
      const StateMachineHandle handle,
      uint64_t requestId,
      std::string) override
  {
    CHECK(handle == m_handle);
    m_errorRequestIds.push_back(requestId);
  }

  void onHasFocusNodesReceived(
      const StateMachineHandle handle,
      uint64_t requestId,
      bool hasFocusNodes) override
  {
    CHECK(handle == m_handle);
    m_availabilityResults.push_back({requestId, hasFocusNodes});
  }

  void onFocusStateReceived(
      const StateMachineHandle handle,
      uint64_t requestId,
      CommandQueue::FocusState focusState) override
  {
    CHECK(handle == m_handle);
    m_focusStateResults.push_back({requestId, focusState});
  }

  /// Records the key dispatch result and verifies its state machine identity.
  void onKeyInputHandled(
      const StateMachineHandle handle,
      uint64_t requestId,
      bool handled) override
  {
    CHECK(handle == m_handle);
    m_keyResults.push_back({requestId, handled});
  }

  /// Records the text dispatch result and verifies its state machine
  /// identity.
  void onTextInputHandled(
      const StateMachineHandle handle,
      uint64_t requestId,
      bool handled) override
  {
    CHECK(handle == m_handle);
    m_textResults.push_back({requestId, handled});
  }

  StateMachineHandle m_handle = RIVE_NULL_HANDLE;
  std::vector<FocusBoolResult> m_keyResults;
  std::vector<FocusBoolResult> m_textResults;
  std::vector<FocusBoolResult> m_availabilityResults;
  std::vector<FocusStateResult> m_focusStateResults;
  std::vector<uint64_t> m_errorRequestIds;
};

struct FocusCommandFixture
{
  rcp<CommandQueue> commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  std::unique_ptr<CommandServer> server = std::make_unique<CommandServer>(
      commandQueue,
      nullContext.get());
  FileHandle fileHandle = RIVE_NULL_HANDLE;
  ArtboardHandle artboardHandle = RIVE_NULL_HANDLE;
  StateMachineHandle stateMachineHandle = RIVE_NULL_HANDLE;

  explicit FocusCommandFixture(FocusCommandListener* listener = nullptr)
  {
    std::ifstream stream(
        "assets/multiple_state_machines.riv",
        std::ios::binary);
    fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
    artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
    stateMachineHandle = commandQueue->instantiateStateMachineNamed(
        artboardHandle,
        "one",
        listener);
    if (listener != nullptr)
    {
      listener->m_handle = stateMachineHandle;
    }
    pump();
  }

  void pump()
  {
    server->processCommands();
    commandQueue->processMessages();
  }
};

// Runs a real server thread so synchronized queue calls can wait for results.
struct SynchronizedFocusCommandFixture
{
  rcp<CommandQueue> commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread{server_thread, commandQueue};
  StateMachineHandle stateMachineHandle = RIVE_NULL_HANDLE;

  SynchronizedFocusCommandFixture()
  {
    std::ifstream stream(
        "assets/multiple_state_machines.riv",
        std::ios::binary);
    auto file = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
    auto artboard = commandQueue->instantiateDefaultArtboard(file);
    stateMachineHandle = commandQueue->instantiateStateMachineNamed(
        artboard,
        "one");
  }

  ~SynchronizedFocusCommandFixture()
  {
    commandQueue->disconnect();
    serverThread.join();
  }

  // Queue setup before traversal. The container is not itself a focus stop.
  void addScope(EdgeBehavior edge, Focusable* focusable)
  {
    commandQueue->runOnce(
        [handle = stateMachineHandle, edge, focusable](CommandServer* server) {
          auto* instance = server->getStateMachineInstance(handle);
          REQUIRE(instance != nullptr);
          auto* manager = instance->focusManager();
          auto scope = make_rcp<FocusNode>();
          scope->edgeBehavior(edge);
          scope->canFocus(false);
          manager->addChild(nullptr, scope);
          manager->addChild(scope, make_rcp<FocusNode>(focusable));
        });
  }
};

/// Captures dispatched input to verify arguments and consumption results.
class RecordingInputFocusable : public KeyboardAcceptingFocusable
{
public:
  struct KeyEvent
  {
    Key key;
    KeyModifiers modifiers;
    bool isPressed;
    bool isRepeat;
  };

  /// Records all key arguments and returns the configured consumption result.
  bool keyInput(Key key, KeyModifiers modifiers, bool isPressed, bool isRepeat)
      override
  {
    keys.push_back({key, modifiers, isPressed, isRepeat});
    return handled;
  }

  /// Owns a copy of the dispatched text and returns configured consumption.
  bool textInput(const std::string& text) override
  {
    texts.push_back(text);
    return handled;
  }

  bool handled = true;
  std::vector<KeyEvent> keys;
  std::vector<std::string> texts;
};
} // namespace

TEST_CASE("Input commands report invalid and deleted handles", "[CommandQueue]")
{
  FocusCommandFixture fx;
  FocusCommandListener listener;
  const auto handle = GENERATE(false, true)
                          ? fx.stateMachineHandle
                          : reinterpret_cast<StateMachineHandle>(
                                static_cast<uintptr_t>(999999));
  listener.m_handle = handle;
  fx.commandQueue->setGlobalStateMachineListener(&listener);
  fx.commandQueue->deleteStateMachine(fx.stateMachineHandle);
  fx.commandQueue->keyInput(handle, Key::a, KeyModifiers::none, true, false, 1);
  fx.commandQueue->textInput(handle, "discard this payload", 2);
  fx.pump();
  CHECK(listener.m_errorRequestIds == std::vector<uint64_t>{1, 2});
  CHECK(listener.m_keyResults.empty());
  CHECK(listener.m_textResults.empty());
  fx.commandQueue->setGlobalStateMachineListener(nullptr);
}

TEST_CASE(
    "Input commands return false without a focused recipient",
    "[CommandQueue]")
{
  FocusCommandListener listener;
  FocusCommandFixture fx(&listener);
  fx.commandQueue->keyInput(
      fx.stateMachineHandle,
      Key::a,
      KeyModifiers::none,
      true,
      false,
      3);
  fx.commandQueue->textInput(fx.stateMachineHandle, "hello", 4);
  fx.pump();
  REQUIRE(listener.m_keyResults.size() == 1);
  CHECK(listener.m_keyResults[0].requestId == 3);
  CHECK_FALSE(listener.m_keyResults[0].value);
  REQUIRE(listener.m_textResults.size() == 1);
  CHECK(listener.m_textResults[0].requestId == 4);
  CHECK_FALSE(listener.m_textResults[0].value);
}

TEST_CASE(
    "Input commands preserve arguments and deliver both listeners",
    "[CommandQueue]")
{
  RecordingInputFocusable recipient;
  FocusCommandListener listener;
  FocusCommandListener globalListener;
  FocusCommandFixture fx(&listener);
  globalListener.m_handle = fx.stateMachineHandle;
  fx.commandQueue->setGlobalStateMachineListener(&globalListener);
  fx.commandQueue->runOnce([&](CommandServer* server) {
    auto* manager = server->getStateMachineInstance(fx.stateMachineHandle)
                        ->focusManager();
    auto node = make_rcp<FocusNode>(&recipient);
    manager->addChild(nullptr, node);
    manager->setFocus(std::move(node));
  });
  const auto modifiers = KeyModifiers::ctrl | KeyModifiers::shift;
  fx.commandQueue
      ->keyInput(fx.stateMachineHandle, Key::left, modifiers, true, true, 5);
  fx.commandQueue->keyInput(
      fx.stateMachineHandle,
      Key::left,
      KeyModifiers::none,
      false,
      false,
      6);
  std::string text = U8("héllo 日本 😀");
  fx.commandQueue->textInput(fx.stateMachineHandle, text, 7);
  text.assign("caller changed its buffer");
  fx.commandQueue->textInput(fx.stateMachineHandle, "", 8);
  fx.pump();
  REQUIRE(recipient.keys.size() == 2);
  CHECK(recipient.keys[0].key == Key::left);
  CHECK(recipient.keys[0].modifiers == modifiers);
  CHECK(recipient.keys[0].isPressed);
  CHECK(recipient.keys[0].isRepeat);
  CHECK(recipient.keys[1].key == Key::left);
  CHECK(recipient.keys[1].modifiers == KeyModifiers::none);
  CHECK_FALSE(recipient.keys[1].isPressed);
  CHECK_FALSE(recipient.keys[1].isRepeat);
  CHECK(recipient.texts == std::vector<std::string>{U8("héllo 日本 😀"), ""});
  REQUIRE(listener.m_keyResults.size() == 2);
  CHECK(listener.m_keyResults[0].requestId == 5);
  CHECK(listener.m_keyResults[0].value);
  CHECK(listener.m_keyResults[1].requestId == 6);
  CHECK(listener.m_keyResults[1].value);
  REQUIRE(listener.m_textResults.size() == 2);
  CHECK(listener.m_textResults[0].requestId == 7);
  CHECK(listener.m_textResults[0].value);
  CHECK(listener.m_textResults[1].requestId == 8);
  CHECK(listener.m_textResults[1].value);

  REQUIRE(globalListener.m_keyResults.size() == 2);
  CHECK(globalListener.m_keyResults[0].value);
  CHECK(globalListener.m_keyResults[1].value);
  REQUIRE(globalListener.m_textResults.size() == 2);
  CHECK(globalListener.m_textResults[0].value);
  CHECK(globalListener.m_textResults[1].value);

  // Consume an invalid command's string before the next valid text payload.
  fx.commandQueue->setGlobalStateMachineListener(nullptr);
  fx.commandQueue->textInput(RIVE_NULL_HANDLE, "discard", 9);
  fx.pump();
  fx.commandQueue->setGlobalStateMachineListener(&globalListener);
  recipient.handled = false;
  fx.commandQueue->keyInput(
      fx.stateMachineHandle,
      Key::enter,
      KeyModifiers::alt,
      true,
      false,
      10);
  fx.commandQueue->textInput(fx.stateMachineHandle, "after invalid", 11);
  fx.pump();
  REQUIRE(globalListener.m_keyResults.size() == 3);
  CHECK(globalListener.m_keyResults.back().requestId == 10);
  CHECK_FALSE(globalListener.m_keyResults.back().value);
  REQUIRE(globalListener.m_textResults.size() == 3);
  CHECK(globalListener.m_textResults.back().requestId == 11);
  CHECK_FALSE(globalListener.m_textResults.back().value);
  CHECK_FALSE(listener.m_keyResults.back().value);
  CHECK_FALSE(listener.m_textResults.back().value);
  CHECK(recipient.texts.back() == "after invalid");
  fx.commandQueue->setGlobalStateMachineListener(nullptr);
}

#ifdef WITH_RIVE_TEXT
TEST_CASE(
    "Input commands edit a real text field in queue order",
    "[CommandQueue]")
{
  FocusCommandListener listener;
  FocusCommandFixture fx;
  std::ifstream stream("assets/text_input.riv", std::ios::binary);
  auto file = fx.commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto artboard = fx.commandQueue->instantiateArtboardNamed(
      file,
      "Text Input - Multiline");
  auto stateMachine = fx.commandQueue->instantiateDefaultStateMachine(
      artboard,
      &listener);
  listener.m_handle = stateMachine;
  TextInput* input = nullptr;
  fx.commandQueue->runOnce([&](CommandServer* server) {
    auto* instance = server->getStateMachineInstance(stateMachine);
    REQUIRE(instance != nullptr);
    input = server->getArtboardInstance(artboard)->objects<TextInput>().first();
    REQUIRE(input != nullptr);
    input->text("");
    instance->advanceAndApply(0.0f);
    auto* manager = instance->focusManager();
    auto node = make_rcp<FocusNode>(input);
    manager->addChild(nullptr, node);
    manager->setFocus(std::move(node));
  });
  fx.commandQueue->textInput(stateMachine, "hello", 12);
  fx.commandQueue
      ->keyInput(stateMachine, Key::left, KeyModifiers::shift, true, false, 13);
  fx.commandQueue->textInput(stateMachine, "!", 14);
  fx.commandQueue->keyInput(
      stateMachine,
      Key::backspace,
      KeyModifiers::none,
      true,
      false,
      15);
  fx.commandQueue->textInput(stateMachine, U8("é"), 16);
  fx.commandQueue->advanceStateMachine(stateMachine, 0.0f);
  fx.pump();
  REQUIRE(input != nullptr);
  CHECK(input->text() == U8("hellé"));
  CHECK(input->rawTextInput()->text() == U8("hellé"));
  REQUIRE(listener.m_keyResults.size() == 2);
  CHECK(listener.m_keyResults[0].value);
  CHECK(listener.m_keyResults[1].value);
  REQUIRE(listener.m_textResults.size() == 3);
  CHECK(listener.m_textResults[0].value);
  CHECK(listener.m_textResults[1].value);
  CHECK(listener.m_textResults[2].value);
  CHECK(listener.m_errorRequestIds.empty());
}
#endif

TEST_CASE(
    "Focus commands mirror StateMachineInstance traversal and queries",
    "[CommandQueue]")
{
  FocusCommandListener listener;
  FocusCommandFixture fx(&listener);

  fx.commandQueue->requestHasFocusNodes(fx.stateMachineHandle, 0xF1);
  fx.pump();

  REQUIRE(listener.m_availabilityResults.size() == 1);
  CHECK(listener.m_availabilityResults[0].requestId == 0xF1);
  CHECK_FALSE(listener.m_availabilityResults[0].value);

  FocusNode* firstNode = nullptr;
  FocusNode* secondNode = nullptr;
  fx.commandQueue->runOnce([handle = fx.stateMachineHandle,
                            &firstNode,
                            &secondNode](CommandServer* server) {
    auto* instance = server->getStateMachineInstance(handle);
    REQUIRE(instance != nullptr);
    auto first = make_rcp<FocusNode>();
    auto second = make_rcp<FocusNode>();
    firstNode = first.get();
    secondNode = second.get();
    instance->focusManager()->addChild(nullptr, std::move(first));
    instance->focusManager()->addChild(nullptr, std::move(second));
  });
  fx.pump();

  fx.commandQueue->requestHasFocusNodes(fx.stateMachineHandle, 0xF2);
  fx.commandQueue->focusNext(fx.stateMachineHandle, 0xF3);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, firstNode](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocusPtr() == firstNode);
      });
  fx.commandQueue->focusNext(fx.stateMachineHandle, 0xF4);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, secondNode](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocusPtr() == secondNode);
      });
  fx.commandQueue->focusNext(fx.stateMachineHandle, 0xF5);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocusPtr() == nullptr);
      });
  fx.commandQueue->focusPrevious(fx.stateMachineHandle, 0xF6);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, secondNode](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocusPtr() == secondNode);
      });
  fx.pump();

  REQUIRE(listener.m_availabilityResults.size() == 2);
  CHECK(listener.m_availabilityResults[1].requestId == 0xF2);
  CHECK(listener.m_availabilityResults[1].value);

  fx.commandQueue->clearFocus(fx.stateMachineHandle, 0xF7);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocus() == nullptr);
      });
  fx.pump();
  CHECK(listener.m_errorRequestIds.empty());
}

TEST_CASE(
    "Synchronized focus traversal mirrors StateMachineInstance",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  std::ifstream stream("assets/multiple_state_machines.riv", std::ios::binary);
  auto fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto stateMachineHandle = commandQueue->instantiateStateMachineNamed(
      artboardHandle,
      "one");

  commandQueue->runOnce([stateMachineHandle](CommandServer* server) {
    auto* instance = server->getStateMachineInstance(stateMachineHandle);
    REQUIRE(instance != nullptr);
    instance->focusManager()->addChild(nullptr, make_rcp<FocusNode>());
    instance->focusManager()->addChild(nullptr, make_rcp<FocusNode>());
  });

  CHECK(commandQueue->focusNextSynchronized(stateMachineHandle));
  CHECK(commandQueue->focusNextSynchronized(stateMachineHandle));
  CHECK_FALSE(commandQueue->focusNextSynchronized(stateMachineHandle));
  CHECK(commandQueue->focusPreviousSynchronized(stateMachineHandle));

  CHECK_FALSE(commandQueue->focusNextSynchronized(RIVE_NULL_HANDLE));
  CHECK_FALSE(commandQueue->focusPreviousSynchronized(RIVE_NULL_HANDLE));

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "Synchronized focus result: returns traversal and resulting focus state",
    "[CommandQueue]")
{
  KeyboardAcceptingFocusable focusable;
  SynchronizedFocusCommandFixture fx;
  fx.addScope(EdgeBehavior::parentScope, &focusable);
  CommandQueue::FocusTraversalResult entry;
  CommandQueue::FocusTraversalResult result;

  SECTION("Next")
  {
    entry = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
    result = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
  }

  SECTION("Previous")
  {
    entry = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
    result = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
  }

  CHECK(entry.moved);
  CHECK(entry.focusState.hasFocus);
  CHECK(entry.focusState.expectsKeyboardInput);
  CHECK_FALSE(result.moved);
  CHECK_FALSE(result.focusState.hasFocus);
  CHECK_FALSE(result.focusState.expectsKeyboardInput);
}

TEST_CASE(
    "Synchronized focus result: reports retained focus when traversal does not move",
    "[CommandQueue]")
{
  KeyboardAcceptingFocusable focusable;
  SynchronizedFocusCommandFixture fx;
  fx.addScope(EdgeBehavior::stop, &focusable);
  CommandQueue::FocusTraversalResult entry;
  CommandQueue::FocusTraversalResult result;

  SECTION("Next")
  {
    entry = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
    result = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
  }

  SECTION("Previous")
  {
    entry = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
    result = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
  }

  CHECK(entry.moved);
  CHECK(entry.focusState.hasFocus);
  CHECK(entry.focusState.expectsKeyboardInput);
  CHECK_FALSE(result.moved);
  CHECK(result.focusState.hasFocus);
  CHECK(result.focusState.expectsKeyboardInput);
}

TEST_CASE(
    "Synchronized focus result: queued clear precedes traversal",
    "[CommandQueue]")
{
  KeyboardAcceptingFocusable focusable;
  SynchronizedFocusCommandFixture fx;
  fx.addScope(EdgeBehavior::stop, &focusable);
  CommandQueue::FocusTraversalResult entry;
  CommandQueue::FocusTraversalResult result;

  SECTION("Next")
  {
    entry = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
    fx.commandQueue->clearFocus(fx.stateMachineHandle);
    result = fx.commandQueue->focusNextWithResultSynchronized(
        fx.stateMachineHandle);
  }

  SECTION("Previous")
  {
    entry = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
    fx.commandQueue->clearFocus(fx.stateMachineHandle);
    result = fx.commandQueue->focusPreviousWithResultSynchronized(
        fx.stateMachineHandle);
  }

  CHECK(entry.moved);
  CHECK(entry.focusState.hasFocus);
  CHECK(entry.focusState.expectsKeyboardInput);
  // A single-node stop scope cannot move again unless the queued clear
  // was processed before the synchronized traversal.
  CHECK(result.moved);
  CHECK(result.focusState.hasFocus);
  CHECK(result.focusState.expectsKeyboardInput);
}

TEST_CASE(
    "Synchronized focus result: invalid handles return empty results",
    "[CommandQueue]")
{
  SynchronizedFocusCommandFixture fx;
  StateMachineHandle handle = RIVE_NULL_HANDLE;

  SECTION("Null handle") { handle = RIVE_NULL_HANDLE; }

  SECTION("Deleted machine")
  {
    handle = fx.stateMachineHandle;
    fx.commandQueue->deleteStateMachine(handle);
  }

  const auto next = fx.commandQueue->focusNextWithResultSynchronized(handle);
  CHECK_FALSE(next.moved);
  CHECK_FALSE(next.focusState.hasFocus);
  CHECK_FALSE(next.focusState.expectsKeyboardInput);

  const auto previous = fx.commandQueue->focusPreviousWithResultSynchronized(
      handle);
  CHECK_FALSE(previous.moved);
  CHECK_FALSE(previous.focusState.hasFocus);
  CHECK_FALSE(previous.focusState.expectsKeyboardInput);
}

TEST_CASE(
    "Synchronized key input forwards arguments and consumption",
    "[CommandQueue]")
{
  RecordingInputFocusable recipient;
  SynchronizedFocusCommandFixture fx;
  fx.addScope(EdgeBehavior::stop, &recipient);
  REQUIRE(fx.commandQueue->focusNextSynchronized(fx.stateMachineHandle));
  const auto modifiers = KeyModifiers::ctrl | KeyModifiers::shift;

  CHECK(fx.commandQueue->keyInputSynchronized(
      fx.stateMachineHandle,
      Key::left,
      modifiers,
      true,
      true));
  recipient.handled = false;
  CHECK_FALSE(fx.commandQueue->keyInputSynchronized(
      fx.stateMachineHandle,
      Key::left,
      KeyModifiers::none,
      false,
      false));

  REQUIRE(recipient.keys.size() == 2);
  CHECK(recipient.keys[0].key == Key::left);
  CHECK(recipient.keys[0].modifiers == modifiers);
  CHECK(recipient.keys[0].isPressed);
  CHECK(recipient.keys[0].isRepeat);
  CHECK(recipient.keys[1].key == Key::left);
  CHECK(recipient.keys[1].modifiers == KeyModifiers::none);
  CHECK_FALSE(recipient.keys[1].isPressed);
  CHECK_FALSE(recipient.keys[1].isRepeat);

  recipient.handled = true;
  CHECK(fx.commandQueue->keyInputSynchronized(
      fx.stateMachineHandle,
      Key::right,
      KeyModifiers::alt,
      true,
      false));
  REQUIRE(recipient.keys.size() == 3);
  CHECK(recipient.keys[2].key == Key::right);
  CHECK(recipient.keys[2].modifiers == KeyModifiers::alt);
  CHECK(recipient.keys[2].isPressed);
  CHECK_FALSE(recipient.keys[2].isRepeat);
}

TEST_CASE("Synchronized key input observes a queued clear", "[CommandQueue]")
{
  RecordingInputFocusable recipient;
  SynchronizedFocusCommandFixture fx;
  fx.addScope(EdgeBehavior::stop, &recipient);
  REQUIRE(fx.commandQueue->focusNextSynchronized(fx.stateMachineHandle));
  REQUIRE(fx.commandQueue->keyInputSynchronized(
      fx.stateMachineHandle,
      Key::right,
      KeyModifiers::none,
      true,
      false));

  // Without the queued clear, the same recipient would accept this key.
  fx.commandQueue->clearFocus(fx.stateMachineHandle);
  CHECK_FALSE(fx.commandQueue->keyInputSynchronized(
      fx.stateMachineHandle,
      Key::right,
      KeyModifiers::none,
      true,
      false));
  CHECK(recipient.keys.size() == 1);
}

TEST_CASE(
    "Synchronized directional focus forwards direction and movement",
    "[CommandQueue]")
{
  const auto direction = GENERATE(
      Direction::left,
      Direction::right,
      Direction::up,
      Direction::down);
  SynchronizedFocusCommandFixture fx;
  auto origin = make_rcp<FocusNode>();
  auto target = make_rcp<FocusNode>();
  origin->worldBounds(AABB(0, 0, 10, 10));
  switch (direction)
  {
    case Direction::left:
      target->worldBounds(AABB(-20, 0, -10, 10));
      break;
    case Direction::right:
      target->worldBounds(AABB(20, 0, 30, 10));
      break;
    case Direction::up:
      target->worldBounds(AABB(0, -20, 10, -10));
      break;
    case Direction::down:
      target->worldBounds(AABB(0, 20, 10, 30));
      break;
  }
  // This setup is queued, so successful traversal also verifies FIFO
  // ordering.
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, origin, target](CommandServer* server) {
        auto* manager = server->getStateMachineInstance(handle)->focusManager();
        manager->addChild(nullptr, origin);
        manager->addChild(nullptr, target);
        manager->setFocus(origin);
      });

  REQUIRE(fx.commandQueue->focusInDirectionSynchronized(
      fx.stateMachineHandle,
      direction));
  CHECK_FALSE(fx.commandQueue->focusInDirectionSynchronized(
      fx.stateMachineHandle,
      direction));
}

TEST_CASE(
    "Synchronized keyboard and directional input reject missing targets",
    "[CommandQueue]")
{
  SynchronizedFocusCommandFixture fx;
  StateMachineHandle handle = RIVE_NULL_HANDLE;
  SECTION("Null handle") {}
  SECTION("Machine without focus nodes") { handle = fx.stateMachineHandle; }
  CHECK_FALSE(fx.commandQueue->keyInputSynchronized(
      handle,
      Key::right,
      KeyModifiers::none,
      true,
      false));
  CHECK_FALSE(
      fx.commandQueue->focusInDirectionSynchronized(handle, Direction::right));
}

TEST_CASE(
    "Synchronized input observes queued state machine deletion",
    "[CommandQueue]")
{
  RecordingInputFocusable recipient;
  SynchronizedFocusCommandFixture fx;
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, &recipient](CommandServer* server) {
        auto* manager = server->getStateMachineInstance(handle)->focusManager();
        auto left = make_rcp<FocusNode>(&recipient);
        auto right = make_rcp<FocusNode>(&recipient);
        left->worldBounds(AABB(0, 0, 10, 10));
        right->worldBounds(AABB(20, 0, 30, 10));
        manager->addChild(nullptr, left);
        manager->addChild(nullptr, right);
        manager->setFocus(left);
      });

  SECTION("Key input")
  {
    REQUIRE(fx.commandQueue->keyInputSynchronized(
        fx.stateMachineHandle,
        Key::right,
        KeyModifiers::none,
        true,
        false));
    fx.commandQueue->deleteStateMachine(fx.stateMachineHandle);
    CHECK_FALSE(fx.commandQueue->keyInputSynchronized(
        fx.stateMachineHandle,
        Key::right,
        KeyModifiers::none,
        true,
        false));
    CHECK(recipient.keys.size() == 1);
  }

  SECTION("Directional focus")
  {
    REQUIRE(fx.commandQueue->focusInDirectionSynchronized(
        fx.stateMachineHandle,
        Direction::right));
    REQUIRE(fx.commandQueue->focusInDirectionSynchronized(
        fx.stateMachineHandle,
        Direction::left));
    // Right is available again; only deletion should prevent this
    // traversal.
    fx.commandQueue->deleteStateMachine(fx.stateMachineHandle);
    CHECK_FALSE(fx.commandQueue->focusInDirectionSynchronized(
        fx.stateMachineHandle,
        Direction::right));
  }
}

TEST_CASE("Focus state query reports internal focus changes", "[CommandQueue]")
{
  KeyboardAcceptingFocusable focusable;
  FocusCommandListener listener;
  FocusCommandFixture fx(&listener);

  fx.commandQueue->requestFocusState(fx.stateMachineHandle, 0xF8);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, &focusable](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        auto node = make_rcp<FocusNode>(&focusable);
        instance->focusManager()->addChild(nullptr, node);
        instance->focusManager()->setFocus(std::move(node));
      });
  fx.commandQueue->requestFocusState(fx.stateMachineHandle, 0xF9);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        instance->clearFocus();
      });
  fx.commandQueue->requestFocusState(fx.stateMachineHandle, 0xFB);
  fx.pump();

  REQUIRE(listener.m_focusStateResults.size() == 3);
  CHECK(listener.m_focusStateResults[0].requestId == 0xF8);
  CHECK_FALSE(listener.m_focusStateResults[0].focusState.hasFocus);
  CHECK_FALSE(listener.m_focusStateResults[0].focusState.expectsKeyboardInput);
  CHECK(listener.m_focusStateResults[1].requestId == 0xF9);
  CHECK(listener.m_focusStateResults[1].focusState.hasFocus);
  CHECK(listener.m_focusStateResults[1].focusState.expectsKeyboardInput);
  CHECK(listener.m_focusStateResults[2].requestId == 0xFB);
  CHECK_FALSE(listener.m_focusStateResults[2].focusState.hasFocus);
  CHECK_FALSE(listener.m_focusStateResults[2].focusState.expectsKeyboardInput);
  CHECK(listener.m_errorRequestIds.empty());
}

TEST_CASE(
    "Focus command preserves current stop traversal result",
    "[CommandQueue]")
{
  FocusCommandListener listener;
  FocusCommandFixture fx(&listener);

  FocusNode* stoppedNode = nullptr;
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, &stoppedNode](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        auto* manager = instance->focusManager();
        auto scope = make_rcp<FocusNode>();
        auto first = make_rcp<FocusNode>();
        auto second = make_rcp<FocusNode>();
        scope->edgeBehavior(EdgeBehavior::stop);
        stoppedNode = second.get();
        manager->addChild(nullptr, scope);
        manager->addChild(scope, first);
        manager->addChild(scope, second);
        manager->setFocus(second);
      });
  fx.pump();

  fx.commandQueue->focusNext(fx.stateMachineHandle, 0xFA);
  fx.commandQueue->runOnce(
      [handle = fx.stateMachineHandle, stoppedNode](CommandServer* server) {
        auto* instance = server->getStateMachineInstance(handle);
        REQUIRE(instance != nullptr);
        CHECK(instance->focusManager()->primaryFocusPtr() == stoppedNode);
      });
  fx.pump();

  CHECK(listener.m_errorRequestIds.empty());
}

TEST_CASE(
    "Focus commands report invalid state machine handles",
    "[CommandQueue]")
{
  FocusCommandFixture fx;
  FocusCommandListener listener;
  auto invalidHandle = fx.commandQueue->instantiateStateMachineNamed(
      fx.artboardHandle,
      "does not exist",
      &listener);
  listener.m_handle = invalidHandle;

  fx.commandQueue->focusNext(invalidHandle, 0xFB);
  fx.commandQueue->focusPrevious(invalidHandle, 0xFC);
  fx.commandQueue->requestHasFocusNodes(invalidHandle, 0xFD);
  fx.commandQueue->clearFocus(invalidHandle, 0xFE);
  fx.commandQueue->requestFocusState(invalidHandle, 0xFF);
  fx.pump();

  REQUIRE(listener.m_errorRequestIds.size() == 5);
  CHECK(listener.m_errorRequestIds[0] == 0xFB);
  CHECK(listener.m_errorRequestIds[1] == 0xFC);
  CHECK(listener.m_errorRequestIds[2] == 0xFD);
  CHECK(listener.m_errorRequestIds[3] == 0xFE);
  CHECK(listener.m_errorRequestIds[4] == 0xFF);
  CHECK(listener.m_availabilityResults.empty());
  CHECK(listener.m_focusStateResults.empty());
}

// ============================================================
// Semantics
// ============================================================

namespace
{
// Flatten a diff's added+moved+updatedSemantic nodes into a single list,
// useful for locating a specific node by role in test assertions.
struct SemanticTestModel
{
  std::unordered_map<uint32_t, SemanticsDiffNode> nodes;

  void apply(const SemanticsDiff& diff)
  {
    for (auto id : diff.removed)
      nodes.erase(id);
    for (auto& n : diff.added)
      nodes[n.id] = n;
    for (auto& n : diff.moved)
      nodes[n.id] = n;
    for (auto& n : diff.updatedSemantic)
    {
      auto it = nodes.find(n.id);
      if (it != nodes.end())
      {
        // updatedSemantic carries full content, preserve existing
        // geometry if present.
        float minX = it->second.minX, minY = it->second.minY;
        float maxX = it->second.maxX, maxY = it->second.maxY;
        it->second = n;
        it->second.minX = minX;
        it->second.minY = minY;
        it->second.maxX = maxX;
        it->second.maxY = maxY;
      }
      else
      {
        nodes[n.id] = n;
      }
    }
    for (auto& n : diff.updatedGeometry)
    {
      auto it = nodes.find(n.id);
      if (it != nodes.end())
      {
        it->second.minX = n.minX;
        it->second.minY = n.minY;
        it->second.maxX = n.maxX;
        it->second.maxY = n.maxY;
      }
    }
  }
};

class SemanticTestListener : public CommandQueue::StateMachineListener
{
public:
  void onStateMachineSettled(const StateMachineHandle, uint64_t) override
  {
    m_settleCount++;
  }

  void onStateMachineError(
      const StateMachineHandle,
      uint64_t requestId,
      std::string error) override
  {
    m_errorCount++;
    m_lastErrorRequestId = requestId;
    m_lastError = std::move(error);
  }

  void onSemanticsDiffReceived(
      const StateMachineHandle handle,
      uint64_t requestId,
      SemanticsDiff diff) override
  {
    CHECK(handle == m_handle);
    m_diffCount++;
    m_lastDiffRequestId = requestId;
    m_model.apply(diff);
    m_lastDiff = std::move(diff);
  }

  StateMachineHandle m_handle = RIVE_NULL_HANDLE;
  int m_settleCount = 0;
  int m_diffCount = 0;
  int m_errorCount = 0;
  uint64_t m_lastDiffRequestId = 0;
  uint64_t m_lastErrorRequestId = 0;
  std::string m_lastError;
  SemanticsDiff m_lastDiff;
  SemanticTestModel m_model;
};

// Helper that spins up server, loads semantic/simpsons.riv, creates artboard +
// default view model instance + state machine, and returns the handles.
// Caller owns the commandQueue and server lifetime.
struct SemanticFixture
{
  rcp<CommandQueue> commandQueue;
  std::unique_ptr<gpu::RenderContext> nullContext;
  std::unique_ptr<CommandServer> server;
  FileHandle fileHandle = RIVE_NULL_HANDLE;
  ArtboardHandle artboardHandle = RIVE_NULL_HANDLE;
  ViewModelInstanceHandle viewModelHandle = RIVE_NULL_HANDLE;
  StateMachineHandle stateMachineHandle = RIVE_NULL_HANDLE;

  SemanticFixture(
      SemanticTestListener* listener = nullptr,
      const char* rivPath = "assets/semantic/simpsons.riv")
  {
    commandQueue = make_rcp<CommandQueue>();
    nullContext = RenderContextNULL::MakeContext();
    server = std::make_unique<CommandServer>(commandQueue, nullContext.get());

    std::ifstream stream(rivPath, std::ios::binary);
    fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
    artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
    viewModelHandle = commandQueue->instantiateDefaultViewModelInstance(
        fileHandle,
        artboardHandle);
    stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
        artboardHandle,
        listener);
    commandQueue->bindViewModelInstance(stateMachineHandle, viewModelHandle);
    if (listener)
      listener->m_handle = stateMachineHandle;
  }

  // Advance N frames to let the state machine settle into a steady state,
  // mirroring the warmup that semantic_simpsons_test.dart does before
  // reading its initial tree.
  void warmup(int frames = 10, float dt = 0.1f)
  {
    for (int i = 0; i < frames; ++i)
    {
      commandQueue->advanceStateMachine(stateMachineHandle, dt);
    }
  }

  void drain(
      uint64_t requestId = 0,
      Fit fit = Fit::contain,
      Alignment alignment = Alignment::center,
      float scaleFactor = 1.0f,
      Vec2D viewBounds = Vec2D(500.0f, 500.0f))
  {
    commandQueue->drainSemanticsDiff(
        stateMachineHandle,
        fit,
        alignment,
        scaleFactor,
        viewBounds,
        requestId);
  }

  void pump()
  {
    server->processCommands();
    commandQueue->processMessages();
  }
};
} // namespace

TEST_CASE("Semantics advance does not auto-deliver diff", "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.pump();

  CHECK(listener.m_diffCount == 0);
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics enable + initial diff on drainSemanticsDiff",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.drain();
  fx.pump();

  CHECK(listener.m_diffCount >= 1);
  CHECK(listener.m_errorCount == 0);
  CHECK(!listener.m_model.nodes.empty());

  // The fixture should include a tabList (simpsons.riv layout).
  bool foundTabList = false;
  for (auto& kv : listener.m_model.nodes)
  {
    if (kv.second.role == static_cast<uint32_t>(SemanticRole::tabList))
    {
      foundTabList = true;
      break;
    }
  }
  CHECK(foundTabList);
}

TEST_CASE("Semantics no diff when not enabled", "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.warmup();
  fx.pump();

  CHECK(listener.m_diffCount == 0);
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics drainSemanticsDiff errors when not enabled",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  const uint64_t reqId = 0x1234;
  fx.drain(reqId);
  fx.pump();

  CHECK(listener.m_diffCount == 0);
  CHECK(listener.m_errorCount == 1);
  CHECK(listener.m_lastErrorRequestId == reqId);
}

TEST_CASE(
    "Semantics drainSemanticsDiff only emits for non-empty diff",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  const uint64_t reqId = 0xABCD;
  fx.drain(reqId);
  fx.pump();

  CHECK(listener.m_diffCount == 1);
  CHECK(listener.m_lastDiffRequestId == reqId);
  CHECK(listener.m_errorCount == 0);

  // No changes since the previous drain: no callback expected.
  fx.drain(0xBCDE);
  fx.pump();

  CHECK(listener.m_diffCount == 1);
  CHECK(listener.m_lastDiffRequestId == reqId);
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics fireSemanticAction tap changes selected tab",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.drain();
  fx.pump();

  // Find tabs and the one that's currently selected.
  uint32_t selectedTabId = 0;
  uint32_t otherTabId = 0;
  for (auto& kv : listener.m_model.nodes)
  {
    const auto& node = kv.second;
    if (node.role != static_cast<uint32_t>(SemanticRole::tab))
      continue;
    if (hasSemanticState(node.stateFlags, SemanticState::Selected))
      selectedTabId = node.id;
    else if (otherTabId == 0)
      otherTabId = node.id;
  }
  REQUIRE(selectedTabId != 0);
  REQUIRE(otherTabId != 0);

  // Fire tap on the other tab, then advance to let the state machine
  // process the deferred action and update the data-bound selection.
  fx.commandQueue->fireSemanticAction(
      fx.stateMachineHandle,
      otherTabId,
      SemanticActionType::tap);
  fx.warmup();
  fx.drain();
  fx.pump();

  auto itOther = listener.m_model.nodes.find(otherTabId);
  auto itInitial = listener.m_model.nodes.find(selectedTabId);
  REQUIRE(itOther != listener.m_model.nodes.end());
  REQUIRE(itInitial != listener.m_model.nodes.end());
  CHECK(hasSemanticState(itOther->second.stateFlags, SemanticState::Selected));
  CHECK(
      !hasSemanticState(itInitial->second.stateFlags, SemanticState::Selected));
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics commands on invalid state machine handle",
    "[CommandQueue]")
{
  SemanticTestListener bogusListener;
  SemanticFixture fx; // no main listener — we only watch the bogus one.

  // A state machine handle whose instantiation fails (name not found). The
  // listener is bound to the handle, so per-handle state-machine errors route
  // to it; the instantiation failure goes to the artboard channel instead.
  auto bogusHandle = fx.commandQueue->instantiateStateMachineNamed(
      fx.artboardHandle,
      "this state machine does not exist",
      &bogusListener);
  bogusListener.m_handle = bogusHandle;

  fx.commandQueue->enableSemantics(bogusHandle, 0xE1);
  fx.commandQueue->drainSemanticsDiff(
      bogusHandle,
      Fit::contain,
      Alignment::center,
      1.0f,
      Vec2D(500.0f, 500.0f),
      0xE2);
  fx.commandQueue
      ->fireSemanticAction(bogusHandle, 42, SemanticActionType::tap, 0xE3);
  fx.commandQueue->requestSemanticFocus(bogusHandle, 42, 0xE4);
  fx.commandQueue->clearSemanticFocus(bogusHandle, 0xE5);

  fx.pump();

  // One stateMachineError per semantic command; the instantiation failure is
  // an artboardError, so it does not reach this listener.
  CHECK(bogusListener.m_errorCount == 5);
  CHECK(bogusListener.m_diffCount == 0);
}

TEST_CASE(
    "Semantics drainSemanticsDiff maps bounds into view space",
    "[CommandQueue]")
{
  // This validates the view-space mapping math by running the same .riv
  // through drainSemanticsDiff twice (small and large views), then comparing
  // width/height ratios for the same semantic node id.
  auto captureTabsById =
      [](Vec2D viewBounds) -> std::unordered_map<uint32_t, SemanticsDiffNode> {
    SemanticTestListener listener;
    SemanticFixture fx(&listener);
    fx.commandQueue->enableSemantics(fx.stateMachineHandle);
    fx.warmup();
    fx.drain(0, Fit::contain, Alignment::center, 1.0f, viewBounds);
    fx.pump();

    REQUIRE(listener.m_diffCount >= 1);

    std::unordered_map<uint32_t, SemanticsDiffNode> tabsById;
    for (auto& kv : listener.m_model.nodes)
    {
      const auto& node = kv.second;
      if (node.role != static_cast<uint32_t>(SemanticRole::tab))
      {
        continue;
      }
      AABB nodeBounds = node.bounds();
      if (nodeBounds.width() > 0.0f && nodeBounds.height() > 0.0f)
      {
        tabsById[node.id] = node;
      }
    }
    return tabsById;
  };

  Vec2D smallViewBounds(200.0f, 200.0f);
  Vec2D largeViewBounds(800.0f, 800.0f);

  auto smallTabs = captureTabsById(smallViewBounds);
  auto largeTabs = captureTabsById(largeViewBounds);

  REQUIRE(!smallTabs.empty());
  REQUIRE(!largeTabs.empty());

  bool foundSharedTabId = false;
  uint32_t sharedTabId = 0;
  for (const auto& kv : smallTabs)
  {
    if (largeTabs.find(kv.first) != largeTabs.end())
    {
      foundSharedTabId = true;
      sharedTabId = kv.first;
      break;
    }
  }
  REQUIRE(foundSharedTabId);

  const auto& smallTab = smallTabs.at(sharedTabId);
  const auto& largeTab = largeTabs.at(sharedTabId);

  float smallWidth = smallTab.bounds().width();
  float smallHeight = smallTab.bounds().height();
  float largeWidth = largeTab.bounds().width();
  float largeHeight = largeTab.bounds().height();

  float expectedScale = largeViewBounds.x / smallViewBounds.x;

  CHECK(largeWidth > smallWidth);
  CHECK(largeHeight > smallHeight);
  CHECK(largeWidth / smallWidth == Approx(expectedScale).epsilon(0.01));
  CHECK(largeHeight / smallHeight == Approx(expectedScale).epsilon(0.01));
}

TEST_CASE(
    "Semantics drainSemanticsDiff republishes bounds when the viewport "
    "changes",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener, "assets/semantic/tabtest.riv");
  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.drain(0, Fit::contain, Alignment::center, 1.0f, Vec2D(200.0f, 200.0f));
  fx.pump();

  REQUIRE(listener.m_diffCount == 1);
  const uint32_t expectedRootId = listener.m_lastDiff.rootId;
  REQUIRE(expectedRootId != 0);
  auto initialNode = std::find_if(
      listener.m_model.nodes.begin(),
      listener.m_model.nodes.end(),
      [](const auto& entry) {
        return entry.second.role == static_cast<uint32_t>(SemanticRole::tab) &&
               entry.second.bounds().width() > 0.0f;
      });
  REQUIRE(initialNode != listener.m_model.nodes.end());
  const uint32_t nodeId = initialNode->first;
  const AABB initialBounds = initialNode->second.bounds();

  // No state-machine advance occurs between drains. The changed viewport
  // alone must republish every current node's mapped geometry. Advance the
  // test frame id so the expected metadata is distinguishable from a
  // default-initialized diff.
  Artboard::incFrameId();
  const uint64_t expectedFrameNumber = Artboard::frameId();
  fx.drain(0, Fit::contain, Alignment::center, 1.0f, Vec2D(800.0f, 800.0f));
  fx.pump();

  REQUIRE(listener.m_diffCount == 2);
  CHECK(listener.m_lastDiff.frameNumber == expectedFrameNumber);
  CHECK(listener.m_lastDiff.rootId == expectedRootId);
  CHECK_FALSE(listener.m_lastDiff.updatedGeometry.empty());
  const AABB resizedBounds = listener.m_model.nodes.at(nodeId).bounds();
  CHECK(
      resizedBounds.width() / initialBounds.width() ==
      Approx(4.0f).epsilon(0.01));
  CHECK(
      resizedBounds.height() / initialBounds.height() ==
      Approx(4.0f).epsilon(0.01));
}

TEST_CASE(
    "Semantics requestSemanticFocus errors when not enabled",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  // No enableSemantics: the command must surface a stateMachineError rather
  // than silently no-op (consistent with drainSemanticsDiff).
  const uint64_t reqId = 0x5151;
  fx.commandQueue->requestSemanticFocus(fx.stateMachineHandle, 1, reqId);
  fx.pump();

  CHECK(listener.m_errorCount == 1);
  CHECK(listener.m_lastErrorRequestId == reqId);
  CHECK(listener.m_diffCount == 0);
}

TEST_CASE(
    "Semantics fireSemanticAction errors when not enabled",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  // No enableSemantics: the command must surface a stateMachineError rather
  // than silently no-op (consistent with drainSemanticsDiff).
  const uint64_t reqId = 0x5252;
  fx.commandQueue->fireSemanticAction(
      fx.stateMachineHandle,
      1,
      SemanticActionType::tap,
      reqId);
  fx.pump();

  CHECK(listener.m_errorCount == 1);
  CHECK(listener.m_lastErrorRequestId == reqId);
  CHECK(listener.m_diffCount == 0);
}

TEST_CASE(
    "Semantics requestSemanticFocus on a valid node routes without error",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(&listener);

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.drain();
  fx.pump();

  REQUIRE(!listener.m_model.nodes.empty());

  // Route a focus request for a real node to an enabled state machine.
  // (FocusNode-level focus behavior is covered by focus_test.cpp.)
  const uint32_t targetId = listener.m_model.nodes.begin()->first;
  fx.commandQueue->requestSemanticFocus(fx.stateMachineHandle, targetId);
  fx.warmup();
  fx.drain();
  fx.pump();

  // Routing to an enabled state machine must never surface an error,
  // regardless of whether the node ultimately accepts focus.
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics clearSemanticFocus removes Focused bit from focused node",
    "[CommandQueue]")
{
  SemanticTestListener listener;
  SemanticFixture fx(
      &listener,
      "assets/semantic/semantic_list_scroll_focus_fixed.riv");

  fx.commandQueue->enableSemantics(fx.stateMachineHandle);
  fx.warmup();
  fx.drain();
  fx.pump();

  // Find a node with the Focusable trait.
  uint32_t focusableId = 0;
  for (auto& kv : listener.m_model.nodes)
  {
    if (hasSemanticTrait(kv.second.traitFlags, SemanticTrait::Focusable))
    {
      focusableId = kv.second.id;
      break;
    }
  }
  REQUIRE(focusableId != 0);

  // Focus it through the command queue.
  fx.commandQueue->requestSemanticFocus(fx.stateMachineHandle, focusableId);
  fx.warmup();
  fx.drain();
  fx.pump();

  auto it = listener.m_model.nodes.find(focusableId);
  REQUIRE(it != listener.m_model.nodes.end());
  CHECK(hasSemanticState(it->second.stateFlags, SemanticState::Focused));

  // Clear focus through the command queue.
  fx.commandQueue->clearSemanticFocus(fx.stateMachineHandle);
  fx.warmup();
  fx.drain();
  fx.pump();

  it = listener.m_model.nodes.find(focusableId);
  REQUIRE(it != listener.m_model.nodes.end());
  CHECK_FALSE(hasSemanticState(it->second.stateFlags, SemanticState::Focused));
  CHECK(listener.m_errorCount == 0);
}

TEST_CASE(
    "Semantics drainSemanticsDiff honors scaleFactor when the view "
    "matches the artboard",
    "[CommandQueue]")
{
  // Fit::layout scales by scaleFactor, so bounds must be mapped into view
  // space even when the view matches the artboard.

  // Discover the artboard bounds so the view can be set equal to them.
  AABB artboardBounds(0.0f, 0.0f, 0.0f, 0.0f);
  {
    SemanticFixture probe;
    probe.commandQueue->runOnce([&](CommandServer* server) {
      auto* ab = server->getArtboardInstance(probe.artboardHandle);
      REQUIRE(ab != nullptr);
      artboardBounds = ab->bounds();
    });
    probe.pump();
  }
  // surfaceBounds is AABB(origin, viewBounds), so view == artboard needs an
  // origin-based artboard.
  REQUIRE(artboardBounds.left() == Approx(0.0f));
  REQUIRE(artboardBounds.top() == Approx(0.0f));
  REQUIRE(artboardBounds.width() > 0.0f);
  REQUIRE(artboardBounds.height() > 0.0f);

  const Vec2D viewBounds(artboardBounds.width(), artboardBounds.height());

  auto boundsByIdAtScale =
      [&](float scaleFactor) -> std::unordered_map<uint32_t, AABB> {
    SemanticTestListener listener;
    SemanticFixture fx(&listener);
    fx.commandQueue->enableSemantics(fx.stateMachineHandle);
    fx.warmup();
    fx.drain(0, Fit::layout, Alignment::center, scaleFactor, viewBounds);
    fx.pump();
    std::unordered_map<uint32_t, AABB> out;
    for (auto& kv : listener.m_model.nodes)
    {
      AABB b = kv.second.bounds();
      if (b.width() > 0.0f && b.height() > 0.0f)
      {
        out[kv.first] = b;
      }
    }
    return out;
  };

  auto atScale1 = boundsByIdAtScale(1.0f);
  auto atScale2 = boundsByIdAtScale(2.0f);
  REQUIRE(!atScale1.empty());

  // Doubling scaleFactor must double the mapped node sizes.
  bool comparedAny = false;
  for (const auto& kv : atScale1)
  {
    auto it = atScale2.find(kv.first);
    if (it == atScale2.end())
    {
      continue;
    }
    CHECK(it->second.width() / kv.second.width() == Approx(2.0f).epsilon(0.02));
    CHECK(
        it->second.height() / kv.second.height() == Approx(2.0f).epsilon(0.02));
    comparedAny = true;
  }
  REQUIRE(comparedAny);
}

class GlobalNamesListener : public CommandQueue::FileListener
{
public:
  virtual void onGlobalViewModelNamesListed(
      const FileHandle handle,
      uint64_t requestId,
      std::vector<std::string> names) override
  {
    m_handle = handle;
    m_requestId = requestId;
    m_names = std::move(names);
    m_hasCallback = true;
  }

  virtual void onViewModelPropertiesListed(
      const FileHandle handle,
      uint64_t requestId,
      std::string viewModelName,
      std::vector<CommandQueue::FileListener::ViewModelPropertyData> properties)
      override
  {
    m_handle = handle;
    m_requestId = requestId;
    m_propertyViewModelName = std::move(viewModelName);
    m_properties = std::move(properties);
    m_hasPropertiesCallback = true;
  }

  bool m_hasCallback = false;
  bool m_hasPropertiesCallback = false;
  FileHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_requestId = 0;
  std::vector<std::string> m_names;
  std::string m_propertyViewModelName;
  std::vector<CommandQueue::FileListener::ViewModelPropertyData> m_properties;
};

TEST_CASE("Global View Model Names Listed", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);
  {
    GlobalNamesListener listener;
    std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
    FileHandle fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
        &listener);

    commandQueue->requestGlobalViewModelNames(fileHandle, 7);

    wait_for_server(commandQueue.get());
    commandQueue->processMessages();

    CHECK(listener.m_hasCallback);
    CHECK(listener.m_handle == fileHandle);
    CHECK(listener.m_requestId == 7);
    CHECK_FALSE(listener.m_names.empty());
    for (auto& name : listener.m_names)
    {
      CHECK_FALSE(name.empty());
    }
  }

  // An invalid file yields no callback (file error instead).
  {
    GlobalNamesListener listener;
    FileHandle fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(1024 * 1024, {}),
        &listener);

    commandQueue->requestGlobalViewModelNames(fileHandle, 8);

    wait_for_server(commandQueue.get());
    commandQueue->processMessages();

    CHECK(!listener.m_hasCallback);
  }

  commandQueue->disconnect();
  serverThread.join();
}

class BoundInstanceListener : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelInstanceViewModelNameReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      std::string viewModelName) override
  {
    m_handle = handle;
    m_viewModelName = viewModelName;
    m_hasNameCallback = true;
  }

  virtual void onViewModelInstanceError(
      const ViewModelInstanceHandle,
      uint64_t,
      std::string) override
  {
    m_hasErrorCallback = true;
  }

  bool m_hasNameCallback = false;
  bool m_hasErrorCallback = false;
  ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
  std::string m_viewModelName;
};

class GlobalValueListener : public CommandQueue::ViewModelInstanceListener
{
public:
  virtual void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    CHECK(handle == m_handle);
    CHECK(requestId == m_requestId);
    CHECK(data == m_expectedData);
    m_hasCallback = true;
  }

  ViewModelInstanceHandle m_handle = RIVE_NULL_HANDLE;
  uint64_t m_requestId = 0;
  CommandQueue::ViewModelInstanceData m_expectedData;
  bool m_hasCallback = false;
};

TEST_CASE("Clear Main View Model Instance", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  GlobalNamesListener fileListener;
  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);
  commandQueue->requestGlobalViewModelNames(fileHandle, 1);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(fileListener.m_hasCallback);
  REQUIRE_FALSE(fileListener.m_names.empty());
  // Keep one global as a control: clearing main must not clear the rest of
  // the shared data context.
  const std::string globalName = fileListener.m_names[0];

  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboard);

  rcp<ViewModelInstance> originalMain;
  rcp<ViewModelInstance> originalGlobal;

  // Capture both native identities after bind() for the isolation checks
  // below.
  commandQueue->bind(stateMachineHandle);
  commandQueue->runOnce(
      [stateMachineHandle, globalName, &originalMain, &originalGlobal](
          CommandServer* server) {
        auto stateMachine = server->getStateMachineInstance(stateMachineHandle);
        REQUIRE(stateMachine != nullptr);
        REQUIRE(stateMachine->dataContext() != nullptr);

        originalMain = stateMachine->dataContext()->mainViewModelInstance();
        originalGlobal = stateMachine->globalViewModelInstance(globalName);
        REQUIRE(originalMain != nullptr);
        REQUIRE(originalGlobal != nullptr);
      });

  // Clear leaves main empty until the next bind, without disturbing globals.
  commandQueue->clearViewModelInstance(stateMachineHandle, 2);
  commandQueue->runOnce([stateMachineHandle, globalName, &originalGlobal](
                            CommandServer* server) {
    auto stateMachine = server->getStateMachineInstance(stateMachineHandle);
    REQUIRE(stateMachine != nullptr);
    REQUIRE(stateMachine->dataContext() != nullptr);

    CHECK(stateMachine->dataContext()->mainViewModelInstance() == nullptr);
    CHECK(stateMachine->globalViewModelInstance(globalName) == originalGlobal);
  });

  // Bind creates a new default main but preserves the existing global.
  commandQueue->bind(stateMachineHandle);
  commandQueue->runOnce([stateMachineHandle,
                         globalName,
                         &originalMain,
                         &originalGlobal](CommandServer* server) {
    auto stateMachine = server->getStateMachineInstance(stateMachineHandle);
    REQUIRE(stateMachine != nullptr);
    REQUIRE(stateMachine->dataContext() != nullptr);

    CHECK(stateMachine->dataContext()->mainViewModelInstance() != originalMain);
    CHECK(stateMachine->globalViewModelInstance(globalName) == originalGlobal);
  });

  server.processCommands();
  commandQueue->disconnect();
}

TEST_CASE("Clear Global View Model Instance", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  GlobalNamesListener fileListener;
  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);
  commandQueue->requestGlobalViewModelNames(fileHandle, 1);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(fileListener.m_hasCallback);
  REQUIRE(fileListener.m_names.size() >= 2);
  const std::string clearedGlobalName = fileListener.m_names[0];
  const std::string untouchedGlobalName = fileListener.m_names[1];

  // Find a mutable primitive on the untouched global so the preservation
  // check does not depend on a particular property in the test asset.
  commandQueue->requestViewModelPropertyDefinitions(
      fileHandle,
      untouchedGlobalName,
      2);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(fileListener.m_hasPropertiesCallback);
  REQUIRE(fileListener.m_propertyViewModelName == untouchedGlobalName);
  auto property = std::find_if(
      fileListener.m_properties.begin(),
      fileListener.m_properties.end(),
      [](const auto& candidate) {
        return candidate.type == DataType::number ||
               candidate.type == DataType::string ||
               candidate.type == DataType::color;
      });
  REQUIRE(property != fileListener.m_properties.end());

  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  TestStateMachineErrorListener stateMachineListener;
  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboard,
      &stateMachineListener);
  stateMachineListener.m_handle = stateMachineHandle;

  // Bind all defaults, then mutate a global that will not be cleared. Its
  // value lets us detect an accidental clear-all/default recreation.
  commandQueue->bind(stateMachineHandle);
  auto originalUntouchedHandle = commandQueue->globalViewModelInstance(
      stateMachineHandle,
      untouchedGlobalName);
  GlobalValueListener valueListener;
  valueListener.m_expectedData.metaData = {property->type, property->name};
  switch (property->type)
  {
    case DataType::number:
      valueListener.m_expectedData.numberValue = 12345.5f;
      commandQueue->setViewModelInstanceNumber(
          originalUntouchedHandle,
          property->name,
          valueListener.m_expectedData.numberValue);
      break;
    case DataType::string:
      valueListener.m_expectedData.stringValue = "preserved mutation";
      commandQueue->setViewModelInstanceString(
          originalUntouchedHandle,
          property->name,
          valueListener.m_expectedData.stringValue);
      break;
    case DataType::color:
      valueListener.m_expectedData.colorValue = 0xFF123456;
      commandQueue->setViewModelInstanceColor(
          originalUntouchedHandle,
          property->name,
          valueListener.m_expectedData.colorValue);
      break;
    default:
      FAIL("Unsupported property type selected for mutation");
  }

  // Clear only the target slot and query it before bind() to prove that the
  // clear itself leaves the slot empty rather than eagerly making a default.
  commandQueue->clearGlobalViewModelInstance(
      stateMachineHandle,
      clearedGlobalName,
      3);
  BoundInstanceListener clearedListener;
  commandQueue->globalViewModelInstance(
      stateMachineHandle,
      clearedGlobalName,
      &clearedListener,
      4);

  // Rebinding must restore the cleared slot's default while retaining the
  // existing instance (and therefore the mutation) in every untouched slot.
  commandQueue->bind(stateMachineHandle);
  BoundInstanceListener reboundListener;
  auto reboundHandle = commandQueue->globalViewModelInstance(
      stateMachineHandle,
      clearedGlobalName,
      &reboundListener);
  commandQueue->requestViewModelInstanceViewModelName(reboundHandle, 5);

  valueListener.m_handle = commandQueue->globalViewModelInstance(
      stateMachineHandle,
      untouchedGlobalName,
      &valueListener);
  valueListener.m_requestId = 6;
  switch (property->type)
  {
    case DataType::number:
      commandQueue->requestViewModelInstanceNumber(
          valueListener.m_handle,
          property->name,
          valueListener.m_requestId);
      break;
    case DataType::string:
      commandQueue->requestViewModelInstanceString(
          valueListener.m_handle,
          property->name,
          valueListener.m_requestId);
      break;
    case DataType::color:
      commandQueue->requestViewModelInstanceColor(
          valueListener.m_handle,
          property->name,
          valueListener.m_requestId);
      break;
    default:
      FAIL("Unsupported property type selected for readback");
  }

  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(stateMachineListener.m_errorRequestIds.size() == 1);
  CHECK(stateMachineListener.m_errorRequestIds[0] == 4);
  CHECK_FALSE(clearedListener.m_hasErrorCallback);
  CHECK(reboundListener.m_hasNameCallback);
  CHECK(reboundListener.m_viewModelName == clearedGlobalName);
  CHECK(valueListener.m_hasCallback);
  commandQueue->disconnect();
}

TEST_CASE(
    "Clear Global View Model Instance Reports Invalid Name",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  TestStateMachineErrorListener stateMachineListener;
  auto stateMachineHandle = commandQueue->instantiateDefaultStateMachine(
      artboard,
      &stateMachineListener);
  stateMachineListener.m_handle = stateMachineHandle;

  commandQueue->clearGlobalViewModelInstance(
      stateMachineHandle,
      "not-a-global",
      1);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_receivedErrors == 1);
  commandQueue->disconnect();
}

TEST_CASE(
    "Clear View Model Instances Report Invalid State Machine",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  TestStateMachineErrorListener stateMachineListener;
  stateMachineListener.m_handle = reinterpret_cast<StateMachineHandle>(0xFF);
  commandQueue->setGlobalStateMachineListener(&stateMachineListener);

  commandQueue->clearViewModelInstance(stateMachineListener.m_handle, 1);
  commandQueue->clearGlobalViewModelInstance(
      stateMachineListener.m_handle,
      "Global",
      2);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_receivedErrors == 2);
  commandQueue->setGlobalStateMachineListener(nullptr);
  commandQueue->disconnect();
}

TEST_CASE("Get Bound View Model Instances", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  GlobalNamesListener fileListener;
  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);

  commandQueue->requestGlobalViewModelNames(fileHandle, 1);
  server.processCommands();
  commandQueue->processMessages();
  REQUIRE(fileListener.m_hasCallback);
  REQUIRE_FALSE(fileListener.m_names.empty());
  const std::string globalName = fileListener.m_names.front();

  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  TestStateMachineErrorListener stateMachineListener;
  auto stateMachine = commandQueue->instantiateDefaultStateMachine(
      artboard,
      &stateMachineListener);
  stateMachineListener.m_handle = stateMachine;
  commandQueue->bind(stateMachine);

  BoundInstanceListener mainListener;
  auto fetchedMain = commandQueue->mainViewModelInstance(
      stateMachine,
      &mainListener,
      2);
  BoundInstanceListener globalListener;
  auto fetchedGlobal = commandQueue->globalViewModelInstance(
      stateMachine,
      globalName,
      &globalListener,
      3);
  commandQueue->requestViewModelInstanceViewModelName(fetchedGlobal, 4);

  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(stateMachineListener.m_receivedViewModelInstances.size() == 2);
  CHECK(
      stateMachineListener.m_receivedViewModelInstances[0].handle ==
      fetchedMain);
  CHECK(stateMachineListener.m_receivedViewModelInstances[0].requestId == 2);
  CHECK(
      stateMachineListener.m_receivedViewModelInstances[1].handle ==
      fetchedGlobal);
  CHECK(stateMachineListener.m_receivedViewModelInstances[1].requestId == 3);
  CHECK(stateMachineListener.m_errorRequestIds.empty());
  CHECK_FALSE(mainListener.m_hasErrorCallback);
  CHECK_FALSE(globalListener.m_hasErrorCallback);
  CHECK(globalListener.m_hasNameCallback);
  CHECK(globalListener.m_viewModelName == globalName);

  commandQueue->disconnect();
}

TEST_CASE("Get Unbound View Model Instances", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  GlobalNamesListener fileListener;
  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &fileListener);
  commandQueue->requestGlobalViewModelNames(fileHandle, 1);
  server.processCommands();
  commandQueue->processMessages();
  REQUIRE(fileListener.m_hasCallback);
  REQUIRE_FALSE(fileListener.m_names.empty());

  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  TestStateMachineErrorListener stateMachineListener;
  auto stateMachine = commandQueue->instantiateDefaultStateMachine(
      artboard,
      &stateMachineListener);
  stateMachineListener.m_handle = stateMachine;

  BoundInstanceListener mainListener;
  commandQueue->mainViewModelInstance(stateMachine, &mainListener, 2);
  BoundInstanceListener globalListener;
  commandQueue->globalViewModelInstance(
      stateMachine,
      fileListener.m_names.front(),
      &globalListener,
      3);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_receivedViewModelInstances.empty());
  REQUIRE(stateMachineListener.m_errorRequestIds.size() == 2);
  CHECK(stateMachineListener.m_errorRequestIds[0] == 2);
  CHECK(stateMachineListener.m_errorRequestIds[1] == 3);
  CHECK_FALSE(mainListener.m_hasErrorCallback);
  CHECK_FALSE(globalListener.m_hasErrorCallback);

  commandQueue->disconnect();
}

TEST_CASE(
    "Get Global View Model Instance Reports Invalid Name",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/global_variables_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  auto artboard = commandQueue->instantiateDefaultArtboard(fileHandle);
  TestStateMachineErrorListener stateMachineListener;
  auto stateMachine = commandQueue->instantiateDefaultStateMachine(
      artboard,
      &stateMachineListener);
  stateMachineListener.m_handle = stateMachine;
  commandQueue->bind(stateMachine);

  BoundInstanceListener listener;
  commandQueue
      ->globalViewModelInstance(stateMachine, "not-a-global", &listener, 1);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_receivedViewModelInstances.empty());
  REQUIRE(stateMachineListener.m_errorRequestIds.size() == 1);
  CHECK(stateMachineListener.m_errorRequestIds[0] == 1);
  CHECK_FALSE(listener.m_hasErrorCallback);

  commandQueue->disconnect();
}

TEST_CASE(
    "Get View Model Instances Report Invalid State Machine",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  auto stateMachine = reinterpret_cast<StateMachineHandle>(123456);
  TestStateMachineErrorListener stateMachineListener;
  stateMachineListener.m_handle = stateMachine;
  commandQueue->setGlobalStateMachineListener(&stateMachineListener);
  BoundInstanceListener mainListener;
  commandQueue->mainViewModelInstance(stateMachine, &mainListener, 1);
  BoundInstanceListener globalListener;
  commandQueue
      ->globalViewModelInstance(stateMachine, "Global", &globalListener, 2);

  server.processCommands();
  commandQueue->processMessages();

  CHECK(stateMachineListener.m_receivedViewModelInstances.empty());
  REQUIRE(stateMachineListener.m_errorRequestIds.size() == 2);
  CHECK(stateMachineListener.m_errorRequestIds[0] == 1);
  CHECK(stateMachineListener.m_errorRequestIds[1] == 2);
  CHECK_FALSE(mainListener.m_hasErrorCallback);
  CHECK_FALSE(globalListener.m_hasErrorCallback);

  commandQueue->setGlobalStateMachineListener(nullptr);
  commandQueue->disconnect();
}

TEST_CASE(
    "registered global image asset applies to files loaded afterward",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));
  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  FileAssetsListenerCallback listener;
  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<ImageAsset>()->renderImage() ==
        server->getImage(imageHandle));
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("addGlobalImageAsset resolves across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, imageHandle](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("addGlobalImageAsset replaces across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream imageStream1("assets/batdude.png", std::ios::binary);
  auto imageHandle1 = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream1), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle1);

  std::ifstream imageStream2("assets/batdude.png", std::ios::binary);
  auto imageHandle2 = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream2), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle2);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, imageHandle2](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle2));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle2));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("removeGlobalImageAsset clears across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);
  commandQueue->removeGlobalImageAsset("one-45008");

  commandQueue->runOnce([fileHandle1, fileHandle2](CommandServer* server) {
    auto file1 = server->getFile(fileHandle1);
    REQUIRE(file1 != nullptr);
    CHECK(file1->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);

    auto file2 = server->getFile(fileHandle2);
    REQUIRE(file2 != nullptr);
    CHECK(file2->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalImageAsset with non-matching name does not resolve on files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("wrong-name", imageHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalImageAsset with invalid handle reports error",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestRenderImageErrorListener errorListener;
  errorListener.m_handle = RIVE_NULL_HANDLE;
  commandQueue->setGlobalRenderImageListener(&errorListener);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  commandQueue->addGlobalImageAsset("one-45008", RIVE_NULL_HANDLE);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();
  CHECK(errorListener.m_hasCallback);

  commandQueue->setGlobalRenderImageListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}

#ifdef WITH_RIVE_TEXT
TEST_CASE("addGlobalFontAsset resolves across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  commandQueue->addGlobalFontAsset("Inter-43276", fontHandle);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, fontHandle](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<FontAsset>()->font().get() ==
            server->getFont(fontHandle));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<FontAsset>()->font().get() ==
            server->getFont(fontHandle));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("addGlobalFontAsset replaces across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream fontStream1(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle1 = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream1), {}));

  commandQueue->addGlobalFontAsset("Inter-43276", fontHandle1);

  std::ifstream fontStream2(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle2 = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream2), {}));

  commandQueue->addGlobalFontAsset("Inter-43276", fontHandle2);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, fontHandle2](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<FontAsset>()->font().get() ==
            server->getFont(fontHandle2));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<FontAsset>()->font().get() ==
            server->getFont(fontHandle2));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("removeGlobalFontAsset clears across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  commandQueue->addGlobalFontAsset("Inter-43276", fontHandle);
  commandQueue->removeGlobalFontAsset("Inter-43276");

  commandQueue->runOnce([fileHandle1, fileHandle2](CommandServer* server) {
    auto file1 = server->getFile(fileHandle1);
    REQUIRE(file1 != nullptr);
    CHECK(file1->assets()[0]->as<FontAsset>()->font() == nullptr);

    auto file2 = server->getFile(fileHandle2);
    REQUIRE(file2 != nullptr);
    CHECK(file2->assets()[0]->as<FontAsset>()->font() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalFontAsset with non-matching name does not resolve on files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  commandQueue->addGlobalFontAsset("wrong-name", fontHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<FontAsset>()->font() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalFontAsset with invalid handle reports error",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestFontErrorListener errorListener;
  errorListener.m_handle = RIVE_NULL_HANDLE;
  commandQueue->setGlobalFontListener(&errorListener);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  commandQueue->addGlobalFontAsset("Inter-43276", RIVE_NULL_HANDLE);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<FontAsset>()->font() == nullptr);
  });

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();
  CHECK(errorListener.m_hasCallback);

  commandQueue->setGlobalFontListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}
#endif

#ifdef WITH_RIVE_AUDIO
TEST_CASE("addGlobalAudioAsset resolves across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  auto audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  commandQueue->addGlobalAudioAsset("sound-55368", audioHandle);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, audioHandle](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<AudioAsset>()->audioSource().get() ==
            server->getAudioSource(audioHandle));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<AudioAsset>()->audioSource().get() ==
            server->getAudioSource(audioHandle));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("addGlobalAudioAsset replaces across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream audioStream1("assets/audio/what.wav", std::ios::binary);
  auto audioHandle1 = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream1), {}));

  commandQueue->addGlobalAudioAsset("sound-55368", audioHandle1);

  std::ifstream audioStream2("assets/audio/what.wav", std::ios::binary);
  auto audioHandle2 = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream2), {}));

  commandQueue->addGlobalAudioAsset("sound-55368", audioHandle2);

  commandQueue->runOnce(
      [fileHandle1, fileHandle2, audioHandle2](CommandServer* server) {
        auto file1 = server->getFile(fileHandle1);
        REQUIRE(file1 != nullptr);
        CHECK(
            file1->assets()[0]->as<AudioAsset>()->audioSource().get() ==
            server->getAudioSource(audioHandle2));

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<AudioAsset>()->audioSource().get() ==
            server->getAudioSource(audioHandle2));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("removeGlobalAudioAsset clears across all files", "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  auto audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  commandQueue->addGlobalAudioAsset("sound-55368", audioHandle);
  commandQueue->removeGlobalAudioAsset("sound-55368");

  commandQueue->runOnce([fileHandle1, fileHandle2](CommandServer* server) {
    auto file1 = server->getFile(fileHandle1);
    REQUIRE(file1 != nullptr);
    CHECK(file1->assets()[0]->as<AudioAsset>()->audioSource() == nullptr);

    auto file2 = server->getFile(fileHandle2);
    REQUIRE(file2 != nullptr);
    CHECK(file2->assets()[0]->as<AudioAsset>()->audioSource() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalAudioAsset with non-matching name does not resolve on files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  auto audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  commandQueue->addGlobalAudioAsset("wrong-name", audioHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<AudioAsset>()->audioSource() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "addGlobalAudioAsset with invalid handle reports error",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestAudioSourceErrorListener errorListener;
  errorListener.m_handle = RIVE_NULL_HANDLE;
  commandQueue->setGlobalAudioSourceListener(&errorListener);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  commandQueue->addGlobalAudioAsset("sound-55368", RIVE_NULL_HANDLE);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<AudioAsset>()->audioSource() == nullptr);
  });

  wait_for_server(commandQueue.get());

  commandQueue->processMessages();
  CHECK(errorListener.m_hasCallback);

  commandQueue->setGlobalAudioSourceListener(nullptr);
  commandQueue->disconnect();
  serverThread.join();
}
#endif

TEST_CASE(
    "deleting a file does not disturb another file's global asset",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener1;
  FileAssetsListenerCallback listener2;

  std::ifstream stream1("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle1 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream1), {}),
      &listener1);

  std::ifstream stream2("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle2 = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream2), {}),
      &listener2);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);
  commandQueue->deleteFile(fileHandle1);

  // The surviving file keeps its resolved asset, and the deleted file is
  // gone.
  commandQueue->runOnce(
      [fileHandle1, fileHandle2, imageHandle](CommandServer* server) {
        CHECK(server->getFile(fileHandle1) == nullptr);

        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle));
      });

  // A subsequent global change for the same name must reach the surviving
  // file and must not touch the deleted file's assets.
  std::ifstream replacementStream("assets/batdude.png", std::ios::binary);
  auto replacementHandle = commandQueue->decodeImage(std::vector<uint8_t>(
      std::istreambuf_iterator<char>(replacementStream),
      {}));

  commandQueue->addGlobalImageAsset("one-45008", replacementHandle);

  commandQueue->runOnce(
      [fileHandle2, replacementHandle](CommandServer* server) {
        auto file2 = server->getFile(fileHandle2);
        REQUIRE(file2 != nullptr);
        CHECK(
            file2->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(replacementHandle));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "global asset changes after deleting its only file are a safe no-op",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);
  commandQueue->deleteFile(fileHandle);

  // With no file referencing the name, applying and clearing it must not
  // dereference the deleted file's assets.
  commandQueue->removeGlobalImageAsset("one-45008");
  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    CHECK(server->getFile(fileHandle) == nullptr);
    CHECK(server->getImage(imageHandle) != nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "failed load does not contaminate a later file's global assets",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  // A file that fails to import must not leave its assets tracked.
  FileHandle badFile = commandQueue->loadFile(
      std::vector<uint8_t>(100 * 1024, 0));

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle goodFile = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  commandQueue->runOnce(
      [badFile, goodFile, imageHandle](CommandServer* server) {
        CHECK(server->getFile(badFile) == nullptr);

        auto file = server->getFile(goodFile);
        REQUIRE(file != nullptr);
        CHECK(
            file->assets()[0]->as<ImageAsset>()->renderImage() ==
            server->getImage(imageHandle));
      });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "global image asset does not override embedded asset",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  // Registered before the file loads: the embedded contents must still win.
  commandQueue->addGlobalImageAsset("1x1-45022", imageHandle);

  std::ifstream stream("assets/in_band_asset.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    auto image = file->assets()[0]->as<ImageAsset>()->renderImage();
    CHECK(image != nullptr);
    CHECK(image != server->getImage(imageHandle));
  });

  // Removing and re-adding the global after load must not clear or replace
  // the embedded contents either.
  commandQueue->removeGlobalImageAsset("1x1-45022");
  commandQueue->addGlobalImageAsset("1x1-45022", imageHandle);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    auto image = file->assets()[0]->as<ImageAsset>()->renderImage();
    CHECK(image != nullptr);
    CHECK(image != server->getImage(imageHandle));
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "deleting an image clears the applied global asset on loaded files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<ImageAsset>()->renderImage() ==
        server->getImage(imageHandle));
  });

  // Deleting the image deletes the global asset backed by it, so the
  // change is applied to loaded files just like a removal.
  commandQueue->deleteImage(imageHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "deleting an image registered under multiple names clears all",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  // The same image backs two global asset names.
  commandQueue->addGlobalImageAsset("one-45008", imageHandle);
  commandQueue->addGlobalImageAsset("two-45009", imageHandle);

  commandQueue->runOnce([fileHandle, imageHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<ImageAsset>()->renderImage() ==
        server->getImage(imageHandle));
  });

  // Deleting the image deletes every global asset it backed, applying the
  // removal to loaded files and leaving no stale registry entries.
  commandQueue->deleteImage(imageHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
    CHECK(!server->testing_globalImageContains("one-45008"));
    CHECK(!server->testing_globalImageContains("two-45009"));
  });

  commandQueue->disconnect();
  serverThread.join();
}

#ifdef WITH_RIVE_TEXT
TEST_CASE(
    "deleting a font clears the applied global asset on loaded files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_font_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream fontStream(
      "assets/fonts/OpenSans-Italic.ttf",
      std::ios::binary);
  auto fontHandle = commandQueue->decodeFont(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(fontStream), {}));

  commandQueue->addGlobalFontAsset("Inter-43276", fontHandle);

  commandQueue->runOnce([fileHandle, fontHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<FontAsset>()->font().get() ==
        server->getFont(fontHandle));
  });

  // Deleting the font deletes the global asset backed by it, so the
  // change is applied to loaded files just like a removal.
  commandQueue->deleteFont(fontHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<FontAsset>()->font() == nullptr);
    CHECK(!server->testing_globalFontContains("Inter-43276"));
  });

  commandQueue->disconnect();
  serverThread.join();
}
#endif

#ifdef WITH_RIVE_AUDIO
TEST_CASE(
    "deleting an audio source clears the applied global asset on loaded files",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_audio_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream audioStream("assets/audio/what.wav", std::ios::binary);
  auto audioHandle = commandQueue->decodeAudio(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(audioStream), {}));

  commandQueue->addGlobalAudioAsset("sound-55368", audioHandle);

  commandQueue->runOnce([fileHandle, audioHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<AudioAsset>()->audioSource().get() ==
        server->getAudioSource(audioHandle));
  });

  // Deleting the audio source deletes the global asset backed by it, so
  // the change is applied to loaded files just like a removal.
  commandQueue->deleteAudio(audioHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<AudioAsset>()->audioSource() == nullptr);
    CHECK(!server->testing_globalAudioContains("sound-55368"));
  });

  commandQueue->disconnect();
  serverThread.join();
}
#endif

TEST_CASE(
    "deleting a replaced image does not clear its former name",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  FileAssetsListenerCallback listener;

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  std::ifstream imageStream1("assets/batdude.png", std::ios::binary);
  auto firstHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream1), {}));

  std::ifstream imageStream2("assets/batdude.png", std::ios::binary);
  auto secondHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream2), {}));

  // The name is re-registered from the first image to the second.
  commandQueue->addGlobalImageAsset("one-45008", firstHandle);
  commandQueue->addGlobalImageAsset("one-45008", secondHandle);

  // Deleting the first image must not clear the name, which now belongs
  // to the second image.
  commandQueue->deleteImage(firstHandle);

  commandQueue->runOnce([fileHandle, secondHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(
        file->assets()[0]->as<ImageAsset>()->renderImage() ==
        server->getImage(secondHandle));
    CHECK(server->testing_globalImageContains("one-45008"));
  });

  commandQueue->disconnect();
  serverThread.join();
}

namespace
{
// Claims image assets without providing contents, standing in for a custom
// loader that owns asset resolution.
class ClaimingImageAssetLoader : public rive::FileAssetLoader
{
public:
  bool loadContents(
      FileAsset& asset,
      Span<const uint8_t> inBandBytes,
      Factory* factory) override
  {
    return asset.is<ImageAsset>();
  }
};
} // namespace

TEST_CASE(
    "internal loader claimed asset is not overridden by global asset",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  auto loader = make_rcp<ClaimingImageAssetLoader>();
  std::thread serverThread(server_thread_file_loader, commandQueue, loader);

  FileAssetsListenerCallback listener;

  std::ifstream imageStream("assets/batdude.png", std::ios::binary);
  auto imageHandle = commandQueue->decodeImage(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(imageStream), {}));

  // Registered before the file loads: the claiming loader still wins.
  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  std::ifstream stream("assets/hosted_image_file.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}),
      &listener);

  // The claiming loader set no contents, and the global asset must not
  // have been applied over its claim at load.
  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  // Re-applying the global after load must not reach the claimed asset
  // either.
  commandQueue->addGlobalImageAsset("one-45008", imageHandle);

  commandQueue->runOnce([fileHandle](CommandServer* server) {
    auto file = server->getFile(fileHandle);
    REQUIRE(file != nullptr);
    CHECK(file->assets()[0]->as<ImageAsset>()->renderImage() == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

// A snapshot of a gamepad with every button and axis at zero. The defaults
// describe a standard gamepad.
static GamepadSnapshot make_gamepad_snapshot(
    int deviceId,
    GamepadMappingKind mapping = GamepadMappingKind::standard,
    size_t buttonCount = 17,
    size_t axisCount = 4)
{
  GamepadSnapshot snapshot;
  snapshot.deviceId = deviceId;
  snapshot.mapping = mapping;
  snapshot.buttonValues.resize(buttonCount, 0.f);
  snapshot.axes.resize(axisCount, 0.f);
  return snapshot;
}

TEST_CASE("gamepad connected via command queue", "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));

  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    auto* snap = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap != nullptr);
    CHECK(snap->deviceId == 1);
    CHECK(snap->mapping == GamepadMappingKind::standard);
    CHECK(snap->buttonValues.size() == 17);
    CHECK(snap->axes.size() == 4);
    CHECK(sm->testing_getGamepadSnapshot(99) == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("gamepad input changed via command queue", "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button, 0, 1.f}});
  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::axis, 2, 0.75f}});

  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    auto* snap = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap != nullptr);
    CHECK(snap->buttonValues[0] == 1.f);
    CHECK(snap->axes[2] == 0.75f);
    // Button mask should reflect the pressed button.
    CHECK((snap->buttonMask & 1) != 0);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE("gamepad disconnected via command queue", "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->gamepadDisconnected(smHandle, /*deviceId=*/1);

  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    CHECK(sm->testing_getGamepadSnapshot(1) == nullptr);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad connected with initial values via command queue",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  // A device that connects with one button held and one trigger pulled.
  GamepadSnapshot snapshot = make_gamepad_snapshot(/*deviceId=*/1);
  snapshot.buttonValues[2] = 1.f;
  snapshot.axes[3] = 0.25f;
  // The state machine derives the mask, so a wrong one is ignored.
  snapshot.buttonMask = 1;
  commandQueue->gamepadConnected(smHandle, std::move(snapshot));

  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    auto* snap = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap != nullptr);
    CHECK(snap->buttonValues[2] == 1.f);
    CHECK(snap->axes[3] == 0.25f);
    CHECK(snap->buttonMask == (uint64_t(1) << 2));
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad changes sent together via command queue",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  TestStateMachineErrorListener listener;
  listener.m_handle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &listener);
  commandQueue->advanceStateMachine(listener.m_handle, 0.0f);

  commandQueue->gamepadConnected(
      listener.m_handle,
      make_gamepad_snapshot(/*deviceId=*/1));
  // Both axes of a stick and a button, from one controller poll.
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::axis, 0, 0.5f},
       {GamepadInputChangeKind::axis, 1, -0.5f},
       {GamepadInputChangeKind::button, 4, 1.f}});
  // One bad index rejects every change sent with it.
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::axis, 2, 1.f},
       {GamepadInputChangeKind::axis, kGamepadBatchMaxAxes, 1.f}},
      /*requestId=*/1);

  commandQueue->runOnce([handle = listener.m_handle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(handle);
    REQUIRE(sm != nullptr);
    auto* snap = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap != nullptr);
    CHECK(snap->axes[0] == 0.5f);
    CHECK(snap->axes[1] == -0.5f);
    CHECK(snap->buttonMask == (uint64_t(1) << 4));
    CHECK(snap->axes[2] == 0.f);
  });

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(listener.m_errorRequestIds == std::vector<uint64_t>{1});

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad multiple devices via command queue",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  StateMachineHandle smHandle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(
          /*deviceId=*/2,
          GamepadMappingKind::unknown,
          /*buttonCount=*/8,
          /*axisCount=*/2));
  // Verify both devices are tracked simultaneously.
  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    auto* snap1 = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap1 != nullptr);
    CHECK(snap1->mapping == GamepadMappingKind::standard);
    CHECK(snap1->buttonValues.size() == 17);
    CHECK(snap1->axes.size() == 4);
    auto* snap2 = sm->testing_getGamepadSnapshot(2);
    REQUIRE(snap2 != nullptr);
    CHECK(snap2->mapping == GamepadMappingKind::unknown);
    CHECK(snap2->buttonValues.size() == 8);
    CHECK(snap2->axes.size() == 2);
  });

  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button, 3, 1.f}});
  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/2,
      {{GamepadInputChangeKind::axis, 0, -0.5f}});
  commandQueue->gamepadDisconnected(smHandle, /*deviceId=*/1);

  commandQueue->runOnce([smHandle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(smHandle);
    REQUIRE(sm != nullptr);
    CHECK(sm->testing_getGamepadSnapshot(1) == nullptr);
    auto* snap2 = sm->testing_getGamepadSnapshot(2);
    REQUIRE(snap2 != nullptr);
    CHECK(snap2->mapping == GamepadMappingKind::unknown);
    CHECK(snap2->buttonValues.size() == 8);
    CHECK(snap2->axes.size() == 2);
    CHECK(snap2->axes[0] == -0.5f);
  });

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad commands with invalid state machine handle report errors",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  TestStateMachineErrorListener badListener;
  badListener.m_handle = commandQueue->instantiateDefaultStateMachine(
      nullptr,
      &badListener);

  commandQueue->gamepadConnected(
      badListener.m_handle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->gamepadInputChanged(
      badListener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button, 0, 1.f}});
  commandQueue->gamepadDisconnected(badListener.m_handle, /*deviceId=*/1);

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(badListener.m_receivedErrors == 3);

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad commands rejected by the state machine report errors",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  std::ifstream stream("assets/gamepad_test.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
      fileHandle);
  TestStateMachineErrorListener listener;
  listener.m_handle = commandQueue->instantiateDefaultStateMachine(
      artboardHandle,
      &listener);
  commandQueue->advanceStateMachine(listener.m_handle, 0.0f);

  // A change for a device that never connected.
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/7,
      {{GamepadInputChangeKind::button, 0, 1.f}},
      /*requestId=*/1);
  // More buttons than a snapshot can hold.
  commandQueue->gamepadConnected(
      listener.m_handle,
      make_gamepad_snapshot(
          /*deviceId=*/2,
          GamepadMappingKind::standard,
          /*buttonCount=*/kGamepadBatchMaxButtons + 1,
          /*axisCount=*/4),
      /*requestId=*/2);
  // More axes than a snapshot can hold.
  commandQueue->gamepadConnected(
      listener.m_handle,
      make_gamepad_snapshot(
          /*deviceId=*/3,
          GamepadMappingKind::standard,
          /*buttonCount=*/17,
          /*axisCount=*/kGamepadBatchMaxAxes + 1),
      /*requestId=*/3);
  // A valid device, then a button and an axis past its connected counts.
  commandQueue->gamepadConnected(
      listener.m_handle,
      make_gamepad_snapshot(/*deviceId=*/1),
      /*requestId=*/4);
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button, /*index=*/17, 1.f}},
      /*requestId=*/5);
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::axis, /*index=*/4, 1.f}},
      /*requestId=*/6);
  // A press and a release of the same button in one call.
  commandQueue->gamepadInputChanged(
      listener.m_handle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button, 0, 1.f},
       {GamepadInputChangeKind::button, 0, 0.f}},
      /*requestId=*/7);
  // A disconnect for a device that never connected.
  commandQueue->gamepadDisconnected(
      listener.m_handle,
      /*deviceId=*/7,
      /*requestId=*/8);

  commandQueue->runOnce([handle = listener.m_handle](CommandServer* server) {
    auto* sm = server->getStateMachineInstance(handle);
    REQUIRE(sm != nullptr);
    // Rejected connections store nothing.
    CHECK(sm->testing_getGamepadSnapshot(2) == nullptr);
    CHECK(sm->testing_getGamepadSnapshot(3) == nullptr);
    CHECK(sm->testing_getGamepadSnapshot(7) == nullptr);
    // Rejected changes leave the connected device untouched.
    auto* snap = sm->testing_getGamepadSnapshot(1);
    REQUIRE(snap != nullptr);
    CHECK(snap->buttonValues.size() == 17);
    CHECK(snap->axes.size() == 4);
    CHECK(snap->buttonMask == 0);
  });

  wait_for_server(commandQueue.get());
  commandQueue->processMessages();

  CHECK(
      listener.m_errorRequestIds == std::vector<uint64_t>{1, 2, 3, 5, 6, 7, 8});

  commandQueue->disconnect();
  serverThread.join();
}

class GamepadLayersFixture : public CommandQueue::ViewModelInstanceListener
{
public:
  explicit GamepadLayersFixture(CommandQueue* commandQueue)
      : m_commandQueue(commandQueue)
  {
    std::ifstream stream(
        "assets/gamepad_button_press_release.riv",
        std::ios::binary);
    FileHandle fileHandle = commandQueue->loadFile(
        std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
    ArtboardHandle artboardHandle = commandQueue->instantiateDefaultArtboard(
        fileHandle);
    m_stateMachine = commandQueue->instantiateDefaultStateMachine(
        artboardHandle);
    m_viewModel = commandQueue->instantiateDefaultViewModelInstance(
        fileHandle,
        artboardHandle,
        this);
    commandQueue->bindViewModelInstance(m_stateMachine, m_viewModel);
    // Enters each layer's first state; Idle focuses the pad the gamepad
    // listeners target.
    commandQueue->advanceStateMachine(m_stateMachine, 0.0f);
  }

  StateMachineHandle stateMachine() const { return m_stateMachine; }

  // Whether the state machine advanced between a press and a release.
  bool sawPress() { return viewModelBool("sawPress"); }

  // Whether the state machine advanced between a connect and a disconnect.
  bool sawConnect() { return viewModelBool("sawConnect"); }

  // Whether the state machine advanced between a disconnect and a connect.
  bool sawDisconnect() { return viewModelBool("sawDisconnect"); }

  void onViewModelDataReceived(
      const ViewModelInstanceHandle,
      uint64_t,
      CommandQueue::ViewModelInstanceData data) override
  {
    m_received = data.boolValue;
  }

private:
  // Reads the boolean at `path` from the bound view model instance.
  bool viewModelBool(const char* path)
  {
    m_received.reset();
    m_commandQueue->requestViewModelInstanceBool(m_viewModel, path);
    wait_for_server(m_commandQueue);
    m_commandQueue->processMessages();
    REQUIRE(m_received.has_value());
    return *m_received;
  }

  CommandQueue* m_commandQueue;
  StateMachineHandle m_stateMachine;
  ViewModelInstanceHandle m_viewModel;
  std::optional<bool> m_received;
};

TEST_CASE(
    "gamepad button press and release drained together reach the state machine",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  // Pressing the south button sets pressed and releasing it clears pressed.
  // sawPress is set only if the machine advances while pressed is true.
  GamepadLayersFixture fixture(commandQueue.get());
  StateMachineHandle smHandle = fixture.stateMachine();

  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  // No advance between the press and the release.
  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button,
        static_cast<uint8_t>(StandardGamepadButton::south),
        1.f}});
  commandQueue->gamepadInputChanged(
      smHandle,
      /*deviceId=*/1,
      {{GamepadInputChangeKind::button,
        static_cast<uint8_t>(StandardGamepadButton::south),
        0.f}});
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  CHECK(fixture.sawPress());

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad connect and disconnect drained together reach the state machine",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  // A connection sets connected and a disconnection clears it. sawConnect is
  // set only if the machine advances while connected is true.
  GamepadLayersFixture fixture(commandQueue.get());
  StateMachineHandle smHandle = fixture.stateMachine();

  // No advance between the connection and the disconnection.
  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->gamepadDisconnected(smHandle, /*deviceId=*/1);
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  CHECK(fixture.sawConnect());

  commandQueue->disconnect();
  serverThread.join();
}

TEST_CASE(
    "gamepad disconnect and reconnect drained together reach the state machine",
    "[CommandQueue][gamepad]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::thread serverThread(server_thread, commandQueue);

  // Once connected has been set, sawDisconnect is set only if the machine
  // advances while connected is false again.
  GamepadLayersFixture fixture(commandQueue.get());
  StateMachineHandle smHandle = fixture.stateMachine();
  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/1));
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  // No advance between the disconnection and the next connection.
  commandQueue->gamepadDisconnected(smHandle, /*deviceId=*/1);
  commandQueue->gamepadConnected(
      smHandle,
      make_gamepad_snapshot(/*deviceId=*/2));
  commandQueue->advanceStateMachine(smHandle, 0.0f);

  CHECK(fixture.sawDisconnect());

  commandQueue->disconnect();
  serverThread.join();
}

// Records every number value delivered to a listener, keyed by handle and
// request id, so a test can tell which subscription produced it.
class SharedPropertyRecorder : public CommandQueue::ViewModelInstanceListener
{
public:
  struct Received
  {
    ViewModelInstanceHandle handle;
    uint64_t requestId;
    std::string name;
    float value;
  };
  std::vector<Received> received;

  void onViewModelInstanceError(
      const ViewModelInstanceHandle,
      uint64_t,
      std::string) override
  {}

  void onViewModelDeleted(const ViewModelInstanceHandle, uint64_t) override {}

  void onViewModelDataReceived(
      const ViewModelInstanceHandle handle,
      uint64_t requestId,
      CommandQueue::ViewModelInstanceData data) override
  {
    if (data.metaData.type == DataType::number)
    {
      received.push_back(
          {handle, requestId, data.metaData.name, data.numberValue});
    }
  }
};

// Two subscriptions to the same property on one handle must both report a
// change. Before the fix the first subscription cleared the shared change flag
// and the second one was silently dropped.
TEST_CASE(
    "Duplicate property subscriptions each receive a change",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  SharedPropertyRecorder recorder;
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto vmHandle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &recorder);

  commandQueue->subscribeToViewModelProperty(
      vmHandle,
      "Test Num",
      DataType::number,
      1);
  commandQueue->subscribeToViewModelProperty(
      vmHandle,
      "Test Num",
      DataType::number,
      2);
  server.processCommands();
  commandQueue->processMessages();
  recorder.received.clear();

  commandQueue->setViewModelInstanceNumber(vmHandle, "Test Num", 7.0f, 3);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(recorder.received.size() == 2);
  CHECK(recorder.received[0].handle == vmHandle);
  CHECK(recorder.received[0].requestId == 1);
  CHECK(recorder.received[0].name == "Test Num");
  CHECK(recorder.received[0].value == 7.0f);
  CHECK(recorder.received[1].handle == vmHandle);
  CHECK(recorder.received[1].requestId == 2);
  CHECK(recorder.received[1].name == "Test Num");
  CHECK(recorder.received[1].value == 7.0f);

  commandQueue->disconnect();
}

// An alias handle to the same nested view model instance, subscribed to the
// same underlying property, must also receive the change.
TEST_CASE(
    "Aliased view model handles each receive a shared property change",
    "[CommandQueue]")
{
  auto commandQueue = make_rcp<CommandQueue>();
  std::unique_ptr<gpu::RenderContext>
      nullContext = RenderContextNULL::MakeContext();
  CommandServer server(commandQueue, nullContext.get());

  std::ifstream stream("assets/data_bind_test_cmdq.riv", std::ios::binary);
  FileHandle fileHandle = commandQueue->loadFile(
      std::vector<uint8_t>(std::istreambuf_iterator<char>(stream), {}));
  SharedPropertyRecorder recorder;
  auto artboardHandle = commandQueue->instantiateDefaultArtboard(fileHandle);
  auto vmHandle = commandQueue->instantiateDefaultViewModelInstance(
      fileHandle,
      artboardHandle,
      &recorder);
  SharedPropertyRecorder aliasRecorder;
  auto aliasHandle = commandQueue->referenceNestedViewModelInstance(
      vmHandle,
      "Test Nested",
      &aliasRecorder,
      0);

  commandQueue->subscribeToViewModelProperty(
      vmHandle,
      "Test Nested/Nested Number",
      DataType::number,
      1);
  commandQueue->subscribeToViewModelProperty(
      aliasHandle,
      "Nested Number",
      DataType::number,
      2);
  server.processCommands();
  commandQueue->processMessages();
  recorder.received.clear();
  aliasRecorder.received.clear();

  commandQueue->setViewModelInstanceNumber(
      vmHandle,
      "Test Nested/Nested Number",
      7.0f,
      3);
  server.processCommands();
  commandQueue->processMessages();

  REQUIRE(recorder.received.size() == 1);
  REQUIRE(aliasRecorder.received.size() == 1);
  CHECK(recorder.received[0].handle == vmHandle);
  CHECK(recorder.received[0].requestId == 1);
  CHECK(recorder.received[0].name == "Test Nested/Nested Number");
  CHECK(recorder.received[0].value == 7.0f);
  CHECK(aliasRecorder.received[0].handle == aliasHandle);
  CHECK(aliasRecorder.received[0].requestId == 2);
  CHECK(aliasRecorder.received[0].name == "Nested Number");
  CHECK(aliasRecorder.received[0].value == 7.0f);

  commandQueue->disconnect();
}
