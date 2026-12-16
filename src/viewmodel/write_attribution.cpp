#include "rive/viewmodel/write_attribution.hpp"

#ifdef WITH_RIVE_TOOLS
namespace rive
{
std::atomic<int> WriteAttribution::s_users{0};
thread_local std::vector<WriteSource> WriteAttribution::s_sources;
std::atomic<uint32_t> WriteAttribution::s_age{0};
thread_local bool WriteAttribution::s_settling = false;

static bool same(const WriteSource& a, const WriteSource& b)
{
  return a.kind == b.kind && a.object == b.object && a.machine == b.machine;
}

// Whether inner, its binds aside, starts with all of outer and goes on.
static bool within(
    const std::vector<WriteSource>& inner,
    const std::vector<WriteSource>& outer)
{
  size_t matched = 0;
  for (const WriteSource& source : inner)
  {
    if (source.kind == WriteSource::Kind::dataBind)
    {
      continue;
    }
    if (matched == outer.size())
    {
      return true;
    }
    if (!same(source, outer[matched++]))
    {
      return false;
    }
  }
  return false;
}

bool WriteAttribution::follows(const WriteCause& cause)
{
  return enabled() && cause.age == s_age.load(std::memory_order_relaxed) &&
         within(cause.sources, s_sources);
}

void WriteAttribution::note(WriteCause& cause)
{
  const uint32_t age = s_age.load(std::memory_order_relaxed);
  // The first to move it keeps the cause until it is read or expires, but
  // for one writing from inside it: a layer's reset, then its timeline.
  if (s_sources.empty() || (cause.age == age && !cause.sources.empty() &&
                            !within(s_sources, cause.sources)))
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
