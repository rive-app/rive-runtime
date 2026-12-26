#ifndef _RIVE_LIST_PART_HPP_
#define _RIVE_LIST_PART_HPP_
#include <algorithm>
#include <vector>

namespace rive
{
// The editor lists a part both when it is added and when its parent changes.
template <typename T> void listPart(std::vector<T*>& list, T* part)
{
#ifdef WITH_RIVE_EDITOR
  if (std::find(list.begin(), list.end(), part) != list.end())
  {
    return;
  }
#endif
  list.push_back(part);
}
} // namespace rive

#endif
