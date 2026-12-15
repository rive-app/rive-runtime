#include "rive/viewmodel/write_attribution.hpp"

#ifdef WITH_RIVE_TOOLS
namespace rive
{
std::atomic<int> WriteAttribution::s_users{0};
thread_local std::vector<WriteSource> WriteAttribution::s_sources;
std::atomic<uint32_t> WriteAttribution::s_age{0};

void WriteAttribution::note(WriteCause& cause)
{
  if (!enabled() || s_sources.empty())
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
  cause.age = s_age.load(std::memory_order_relaxed);
}
} // namespace rive
#endif
