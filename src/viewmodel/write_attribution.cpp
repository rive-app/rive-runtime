#include "rive/viewmodel/write_attribution.hpp"

#ifdef WITH_RIVE_TOOLS
namespace rive
{
std::atomic<int> WriteAttribution::s_users{0};
thread_local std::vector<WriteSource> WriteAttribution::s_sources;
std::atomic<uint32_t> WriteAttribution::s_age{0};
thread_local bool WriteAttribution::s_settling = false;

void WriteAttribution::note(WriteCause& cause)
{
  const uint32_t age = s_age.load(std::memory_order_relaxed);
  // The first to move it keeps the cause until it is read or expires.
  if (s_sources.empty() || (cause.age == age && !cause.sources.empty()))
  {
    return;
  }
  cause.sources.clear();
  for (const WriteSource& source : s_sources)
  {
    // A bind can be gone before the cause is read.
    if (source.kind != WriteSource::Kind::dataBind)
    {
      cause.sources.push_back(source);
    }
  }
  cause.age = age;
}
} // namespace rive
#endif
