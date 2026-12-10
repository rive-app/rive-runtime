#ifndef _RIVE_PER_DRAWING_PASS_HPP_
#define _RIVE_PER_DRAWING_PASS_HPP_

#include "rive/drawing_pass.hpp"
#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace rive
{
namespace drawing_pass
{
// One T for content drawn whole, every pass in it in order, and one per pass
// for content drawn a pass at a time among the rest of the scene: a raster
// per pass, each composited in its own.
template <typename T> class PerPass
{
public:
  // drawing_pass::none is the content drawn whole.
  T& operator[](int8_t pass)
  {
    if (pass == none)
    {
      return m_whole;
    }
    for (auto& entry : m_passes)
    {
      if (entry.first == pass)
      {
        return *entry.second;
      }
    }
    m_passes.emplace_back(pass, std::make_unique<T>());
    return *m_passes.back().second;
  }

  T& whole() { return m_whole; }
  const T& whole() const { return m_whole; }

  // Frees the entries of passes no longer drawn.
  void keep(uint32_t passes)
  {
    m_passes.erase(
        std::remove_if(
            m_passes.begin(),
            m_passes.end(),
            [passes](const auto& entry) {
              return (passes & bit(entry.first)) == 0;
            }),
        m_passes.end());
  }

  template <typename Callback> void forEach(Callback callback)
  {
    callback(m_whole);
    for (auto& entry : m_passes)
    {
      callback(*entry.second);
    }
  }
  template <typename Callback> void forEach(Callback callback) const
  {
    callback(m_whole);
    for (auto& entry : m_passes)
    {
      callback(static_cast<const T&>(*entry.second));
    }
  }

private:
  T m_whole;
  std::vector<std::pair<int8_t, std::unique_ptr<T>>> m_passes;
};
} // namespace drawing_pass
} // namespace rive

#endif
