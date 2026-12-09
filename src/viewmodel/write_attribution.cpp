#include "rive/viewmodel/write_attribution.hpp"

#ifdef WITH_RIVE_TOOLS
namespace rive
{
std::atomic<int> WriteAttribution::s_users{0};
thread_local std::vector<WriteSource> WriteAttribution::s_sources;
} // namespace rive
#endif
