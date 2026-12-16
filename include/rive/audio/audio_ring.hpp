#ifdef WITH_RIVE_AUDIO
#ifndef _RIVE_AUDIO_RING_HPP_
#define _RIVE_AUDIO_RING_HPP_

#include "rive/audio/audio_engine.hpp"
#include <atomic>
#include <memory>

namespace rive
{
/// What an engine with no device renders into, for whoever has one to play:
/// a page for a file in a Worker, an app for one in a sandboxed process.
struct AudioRing
{
  /// A power of two: what the largest block an output takes at once may need
  /// of the engine.
  static constexpr uint32_t kFrames = 16384;

  std::atomic<uint32_t> read{0};
  std::atomic<uint32_t> written{0};
  /// How far past read the engine renders, which its player sets and raises
  /// to what a block takes. 0 with no player.
  std::atomic<uint32_t> ahead{0};
  float samples[kFrames * 2];
};

#ifdef __linux__
/// Mixes into an engine what another process's engine renders into a ring
/// the two share, see AudioEngine::SetOutputRing. Trusts nothing it reads
/// there beyond the samples.
class AudioRingPlayer : public AudioRenderer
{
public:
  /// Null when engine cannot play it. ring outlives the player.
  static std::unique_ptr<AudioRingPlayer> Make(
      AudioRing* ring,
      rcp<AudioEngine> engine);
  ~AudioRingPlayer() override;
  void render(float* out, uint32_t frames, uint64_t startFrame) override;

private:
  AudioRingPlayer(AudioRing* ring, rcp<AudioEngine> engine);
  void lead(uint32_t frames);

  AudioRing* m_ring;
  rcp<AudioEngine> m_engine;
  AudioRendererNode* m_node = nullptr;
  uint32_t m_read;
  uint32_t m_ahead = 0;
  // Whether a block of the ring played yet.
  bool m_played = false;
};
#endif
} // namespace rive

#endif
#endif
