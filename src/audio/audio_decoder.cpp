#ifdef WITH_RIVE_AUDIO
#include "rive/audio/audio_decoder.hpp"

#ifdef WITH_RIVE_OPUS
#include "rive_opus_renames.h"
#include "opus.h"
#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

extern "C" void opus_compute_tables(void);

namespace
{
constexpr uint32_t kOpusRate = 48000;
// Frames decoded and dropped ahead of a seek so the decoder settles. The
// 80 ms the format suggests still leaves a tenth of full scale of error.
constexpr int64_t kPreRoll = 11520;
constexpr size_t kPageHeaderSize = 27;
constexpr uint8_t kContinued = 1;
constexpr uint8_t kEndOfStream = 4;

struct OggPage
{
  const uint8_t* lacing;
  const uint8_t* body;
  // Where the page after this one starts.
  size_t next;
  // Frames the stream holds once this page's last whole packet is decoded,
  // negative when no packet ends on it.
  int64_t granule;
  uint32_t serial;
  uint8_t segments;
  uint8_t flags;
};

uint32_t read32(const uint8_t* bytes)
{
  return bytes[0] | bytes[1] << 8 | bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

// One copy: every walk over the file calls it.
RIVE_NEVER_INLINE bool readPage(
    rive::Span<const uint8_t> bytes,
    size_t offset,
    OggPage& page)
{
  if (offset > bytes.size() || bytes.size() - offset < kPageHeaderSize)
  {
    return false;
  }
  const uint8_t* header = bytes.data() + offset;
  // The version, always 0, follows the capture pattern.
  if (memcmp(header, "OggS", 5) != 0)
  {
    return false;
  }
  size_t available = bytes.size() - offset - kPageHeaderSize;
  page.flags = header[5];
  uint64_t high = read32(header + 10);
  page.granule = (int64_t)(high << 32 | read32(header + 6));
  page.serial = read32(header + 14);
  page.segments = header[26];
  page.lacing = header + kPageHeaderSize;
  if (available < page.segments)
  {
    return false;
  }
  available -= page.segments;
  size_t bodySize = 0;
  for (size_t i = 0; i < page.segments; i++)
  {
    bodySize += page.lacing[i];
  }
  if (available < bodySize)
  {
    return false;
  }
  page.body = page.lacing + page.segments;
  page.next = offset + kPageHeaderSize + page.segments + bodySize;
  return true;
}

// Decodes an Ogg Opus file held in memory, a packet at a time.
class OggOpusStream
{
public:
  ~OggOpusStream() { opus_decoder_destroy(m_decoder); }

  bool open(rive::Span<const uint8_t> bytes)
  {
    m_bytes = bytes;
    OggPage page;
    if (!readPage(bytes, 0, page) || page.segments == 0)
    {
      return false;
    }
    const uint8_t* head = page.body;
    if (page.lacing[0] < 19 || memcmp(head, "OpusHead", 8) != 0 ||
        (head[8] & 0xF0) != 0)
    {
      return false;
    }
    m_channels = head[9];
    m_preSkip = head[10] | head[11] << 8;
    int16_t gain = (int16_t)(head[16] | head[17] << 8);
    // Any other mapping family needs the multistream decoder.
    if (head[18] != 0 || m_channels == 0 || m_channels > 2)
    {
      return false;
    }
    m_serial = page.serial;
    // The tags packet can span pages, and audio starts on the page after it.
    do
    {
      if (!readPage(bytes, page.next, page))
      {
        return false;
      }
    } while (page.segments == 0 || page.lacing[page.segments - 1] == 255);
    m_audioStart = page.next;
    // SILK is left out of this build, so only CELT packets decode.
    if (!readPage(bytes, m_audioStart, page) || page.segments == 0 ||
        page.lacing[0] == 0 || !isCelt(page.body[0]))
    {
      return false;
    }
    static std::once_flag tables;
    std::call_once(tables, opus_compute_tables);
    m_decoder = opus_decoder_create(kOpusRate, (int)m_channels, nullptr);
    if (m_decoder == nullptr)
    {
      return false;
    }
    opus_decoder_ctl(m_decoder, OPUS_SET_GAIN(gain));
    return seek(0);
  }

  uint32_t channels() const { return m_channels; }
  uint64_t cursor() const { return m_cursor; }

  uint64_t length()
  {
    if (m_length == kUnknownLength)
    {
      size_t start;
      int64_t startGranule;
      int64_t granule = walk(INT64_MAX, start, startGranule);
      m_length = granule > m_preSkip ? (uint64_t)(granule - m_preSkip) : 0;
    }
    return m_length;
  }

  bool seek(uint64_t frame)
  {
    // The start needs no length, which costs a pass over every page.
    if (frame != 0 && frame > length())
    {
      return false;
    }
    int64_t target = (int64_t)frame + m_preSkip;
    size_t start;
    int64_t startGranule;
    walk(target - kPreRoll, start, startGranule);
    if (!openPage(start))
    {
      return false;
    }
    opus_decoder_ctl(m_decoder, OPUS_RESET_STATE);
    m_packet.clear();
    m_granule = startGranule;
    m_skip = target - startGranule;
    m_pcmFrames = m_pcmOffset = 0;
    m_cursor = frame;
    return true;
  }

  // Frames read, fewer than asked at the end or at a packet that cannot be
  // decoded. A null out skips them.
  uint64_t read(float* out, uint64_t frames)
  {
    uint64_t done = 0;
    while (done < frames)
    {
      if (m_pcmOffset == m_pcmFrames)
      {
        if (!decodePacket())
        {
          break;
        }
        continue;
      }
      size_t count = (size_t)std::min<uint64_t>(
          frames - done,
          m_pcmFrames - m_pcmOffset);
      if (out != nullptr)
      {
        memcpy(
            out + done * m_channels,
            m_pcm.data() + m_pcmOffset * m_channels,
            count * m_channels * sizeof(float));
      }
      m_pcmOffset += count;
      done += count;
    }
    m_cursor += done;
    return done;
  }

private:
  static constexpr uint64_t kUnknownLength = UINT64_MAX;

  // The top bit of a packet's first byte is set for CELT alone.
  static bool isCelt(uint8_t toc) { return (toc & 0x80) != 0; }

  // Walks pages until the stream's position passes limit, and returns it.
  // start is the last page walked that begins on a packet, startGranule the
  // position there.
  int64_t walk(int64_t limit, size_t& start, int64_t& startGranule)
  {
    start = m_audioStart;
    startGranule = 0;
    size_t offset = m_audioStart;
    int64_t granule = 0;
    OggPage page;
    while (granule <= limit && readPage(m_bytes, offset, page) &&
           page.serial == m_serial)
    {
      if ((page.flags & kContinued) == 0)
      {
        start = offset;
        startGranule = granule;
      }
      if (page.granule >= 0)
      {
        granule = page.granule;
      }
      offset = page.next;
    }
    return granule;
  }

  bool openPage(size_t offset)
  {
    OggPage page;
    if (!readPage(m_bytes, offset, page) || page.serial != m_serial)
    {
      return false;
    }
    m_page = page;
    m_segment = 0;
    m_body = page.body;
    return true;
  }

  // The next packet, in place unless it spans pages.
  bool nextPacket(const uint8_t*& data, size_t& size)
  {
    m_packet.clear();
    for (;;)
    {
      if (m_segment == m_page.segments)
      {
        if (!openPage(m_page.next))
        {
          return false;
        }
        continue;
      }
      const uint8_t* start = m_body;
      bool complete = false;
      while (m_segment < m_page.segments && !complete)
      {
        uint8_t lacing = m_page.lacing[m_segment++];
        m_body += lacing;
        complete = lacing < 255;
      }
      if (complete && m_packet.empty())
      {
        data = start;
        size = (size_t)(m_body - start);
        return true;
      }
      m_packet.insert(m_packet.end(), start, m_body);
      if (complete)
      {
        data = m_packet.data();
        size = m_packet.size();
        return true;
      }
    }
  }

  bool decodePacket()
  {
    const uint8_t* data;
    size_t size;
    if (!nextPacket(data, size) || size == 0 || !isCelt(data[0]))
    {
      return false;
    }
    int frames = opus_packet_get_nb_samples(data, (opus_int32)size, kOpusRate);
    if (frames <= 0)
    {
      return false;
    }
    // A packet that ends before the pre roll only moves the position.
    if (m_skip - frames >= kPreRoll)
    {
      m_granule += frames;
      m_skip -= frames;
      return true;
    }
    m_pcm.resize(std::max(m_pcm.size(), (size_t)frames * m_channels));
    frames = opus_decode_float(
        m_decoder,
        data,
        (opus_int32)size,
        m_pcm.data(),
        frames,
        0);
    if (frames < 0)
    {
      return false;
    }
    m_granule += frames;
    // The last page's position trims the padding its final packet carries.
    if ((m_page.flags & kEndOfStream) != 0 && m_segment == m_page.segments &&
        m_page.granule >= 0 && m_granule > m_page.granule)
    {
      frames -= (int)std::min<int64_t>(frames, m_granule - m_page.granule);
    }
    int64_t skipped = std::min<int64_t>(m_skip, frames);
    m_skip -= skipped;
    m_pcmOffset = (size_t)skipped;
    m_pcmFrames = (size_t)frames;
    return true;
  }

  rive::Span<const uint8_t> m_bytes;
  OpusDecoder* m_decoder = nullptr;
  uint32_t m_channels = 0;
  uint32_t m_serial = 0;
  // Frames at the stream's start that are the encoder's delay, not audio.
  int64_t m_preSkip = 0;
  size_t m_audioStart = 0;
  uint64_t m_length = kUnknownLength;
  uint64_t m_cursor = 0;
  OggPage m_page = {};
  size_t m_segment = 0;
  const uint8_t* m_body = nullptr;
  // A packet that spans pages, joined.
  std::vector<uint8_t> m_packet;
  // Frames decoded since the stream's start, pre skip included.
  int64_t m_granule = 0;
  // Frames still to drop before the cursor's frame.
  int64_t m_skip = 0;
  std::vector<float> m_pcm;
  size_t m_pcmFrames = 0;
  size_t m_pcmOffset = 0;
};

struct OpusSource
{
  ma_data_source_base base;
  OggOpusStream stream;
};

OggOpusStream& streamOf(ma_data_source* source)
{
  return static_cast<OpusSource*>(source)->stream;
}

ma_result opusRead(
    ma_data_source* source,
    void* out,
    ma_uint64 frames,
    ma_uint64* framesRead)
{
  *framesRead = streamOf(source).read((float*)out, frames);
  return *framesRead == 0 && frames != 0 ? MA_AT_END : MA_SUCCESS;
}

ma_result opusSeek(ma_data_source* source, ma_uint64 frame)
{
  return streamOf(source).seek(frame) ? MA_SUCCESS : MA_BAD_SEEK;
}

ma_result opusDataFormat(
    ma_data_source* source,
    ma_format* format,
    ma_uint32* channels,
    ma_uint32* sampleRate,
    ma_channel* channelMap,
    size_t channelMapCap)
{
  uint32_t count = streamOf(source).channels();
  if (format != nullptr)
  {
    *format = ma_format_f32;
  }
  if (channels != nullptr)
  {
    *channels = count;
  }
  if (sampleRate != nullptr)
  {
    *sampleRate = kOpusRate;
  }
  if (channelMap != nullptr)
  {
    ma_channel_map_init_standard(
        ma_standard_channel_map_default,
        channelMap,
        channelMapCap,
        count);
  }
  return MA_SUCCESS;
}

ma_result opusCursor(ma_data_source* source, ma_uint64* cursor)
{
  *cursor = streamOf(source).cursor();
  return MA_SUCCESS;
}

ma_result opusLength(ma_data_source* source, ma_uint64* length)
{
  *length = streamOf(source).length();
  return MA_SUCCESS;
}

ma_data_source_vtable g_opusSourceVTable =
    {opusRead, opusSeek, opusDataFormat, opusCursor, opusLength, nullptr, 0};

ma_result opusInitMemory(
    void*,
    const void* data,
    size_t size,
    const ma_decoding_backend_config*,
    const ma_allocation_callbacks*,
    ma_data_source** backend)
{
  auto source = std::make_unique<OpusSource>();
  if (!source->stream.open(
          rive::Span<const uint8_t>((const uint8_t*)data, size)))
  {
    return MA_INVALID_FILE;
  }
  ma_data_source_config config = ma_data_source_config_init();
  config.vtable = &g_opusSourceVTable;
  ma_result result = ma_data_source_init(&config, &source->base);
  if (result != MA_SUCCESS)
  {
    return result;
  }
  *backend = source.release();
  return MA_SUCCESS;
}

void opusUninit(void*, ma_data_source* backend, const ma_allocation_callbacks*)
{
  auto source = static_cast<OpusSource*>(backend);
  ma_data_source_uninit(&source->base);
  delete source;
}

// Our sources are all in memory, so the callback entry points stay empty.
ma_decoding_backend_vtable g_opusBackend =
    {nullptr, nullptr, nullptr, opusInitMemory, opusUninit};
} // namespace
#endif

ma_result rive::audioDecoderInit(
    Span<const uint8_t> bytes,
    ma_decoder_config config,
    ma_decoder* decoder)
{
#ifdef WITH_RIVE_OPUS
  static ma_decoding_backend_vtable* backends[] = {&g_opusBackend};
  config.ppCustomBackendVTables = backends;
  config.customBackendCount = 1;
#endif
  return ma_decoder_init_memory(bytes.data(), bytes.size(), &config, decoder);
}
#endif
