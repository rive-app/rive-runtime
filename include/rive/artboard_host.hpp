#ifndef _RIVE_ARTBOARD_HOST_HPP_
#define _RIVE_ARTBOARD_HOST_HPP_
#include "rive/refcnt.hpp"
#include "rive/file.hpp"
#include "rive/data_bind_path_referencer.hpp"
#include "rive/math/mat2d.hpp"
#include <stdio.h>
#ifdef WITH_RIVE_EDITOR
#include <functional>
#endif
namespace rive
{
class Artboard;
class ArtboardInstance;
class DataBind;
class DataContext;
class FocusNode;
class ViewModelInstance;

class ArtboardHost : public DataBindPathReferencer
{
public:
  virtual size_t artboardCount() = 0;
  virtual ArtboardInstance* artboardInstance(int index = 0) = 0;
#ifdef WITH_RIVE_EDITOR
  /// Every artboard the host owns, including any it keeps but doesn't show.
  virtual void forEachHostedArtboard(
      const std::function<void(ArtboardInstance*)>& visit)
  {
    for (size_t i = 0, count = artboardCount(); i < count; i++)
    {
      if (ArtboardInstance* hosted = artboardInstance((int)i))
      {
        visit(hosted);
      }
    }
  }
#endif
  virtual void internalDataContext(rcp<DataContext> dataContext) = 0;
  virtual void bindViewModelInstance(
      rcp<ViewModelInstance> viewModelInstance,
      rcp<DataContext> parent) = 0;
  virtual void clearDataContext() = 0;
  virtual void unbind() = 0;
  virtual void updateDataBinds() = 0;
  // Whether updateDataBinds may have work in the artboards this host shows,
  // or did and left it (a collapsed or paused nested artboard skips it).
  // While it doesn't, the host artboard can skip it (see
  // Artboard::hasBindWorkBelow). Hosts that can't tell say true.
  virtual bool hasBindWork() { return true; }
  virtual void markHostingLayoutDirty(ArtboardInstance* artboardInstance) {}
  // A hosted artboard the host had marked quiet at `row` (see
  // Artboard::quietHostRow) saw something that may change it.
  virtual void hostedRowWoke(Artboard* artboard, uint32_t row) {}
  // The artboard that contains this ArtboardHost
  virtual Artboard* parentArtboard() = 0;
  // What the artboards this host shows were made from, when they are a list's
  // rows: the list's bind source (see ArtboardComponentList::refusesNestedRow).
  virtual const Core* hostedRowsSource() const { return nullptr; }
  virtual bool hitTestHost(
      const Vec2D& position,
      bool skipOnUnclipped,
      ArtboardInstance* artboard) = 0;
  virtual Vec2D hostTransformPoint(const Vec2D&, ArtboardInstance*) = 0;
  /// Returns the transform matrix from nested artboard space to parent
  /// artboard space. Unlike hostTransformPoint, this does NOT include
  /// rootTransform.
  virtual Mat2D worldTransformForArtboard(ArtboardInstance*) = 0;
  virtual void markHostTransformDirty() = 0;
  virtual bool isLayoutProvider() { return false; }
  // Whether the host syncs its layout parent's children itself once the
  // artboards it hosts are in place, so hosting one needn't sync them.
  virtual bool syncsLayoutChildren() { return false; }
  virtual void file(File* value) = 0;
  virtual File* file() const = 0;
  /// The file the hosted artboard was bound in from, when it isn't file().
  virtual const File* foreignFile() const { return nullptr; }

  /// Return this host as a Component, if applicable (e.g., NestedArtboard).
  /// Returns nullptr if the host is not a Component.
  virtual class Component* hostComponent() { return nullptr; }
  /// Where the focus tree of `hosted`, an artboard this host shows, goes
  /// when it is built: `parent` (null for the focus manager's root). False
  /// when this host doesn't say, and the search for it carries on from
  /// hostComponent() (see FocusData::findClosestFocusNode).
  virtual bool hostedFocusParent(const Artboard* hosted, rcp<FocusNode>* parent)
  {
    return false;
  }
  /// Whether all of what this hosts draws in the host's own drawing pass,
  /// and takes pointers there, its passes ordering it only within that slot.
  virtual bool scopesHostedDrawingPasses() { return false; }
  virtual void relinkDataContext(rcp<ViewModelInstance> viewModelInstance) {}
  virtual int type() const = 0;

  /// Where ViewModelInstanceValue's change sequence stood the last time this
  /// host skipped advancing its artboards because it was collapsed or
  /// paused, or 0 if it never did. The state machines inside were inactive
  /// while the changes up to it were made, so those changes aren't pending
  /// for them once they run again (see
  /// StateMachineInstance::viewModelValueChanged).
  uint64_t inactiveChangeSequence() const { return m_inactiveChangeSequence; }

protected:
  uint64_t m_inactiveChangeSequence = 0;
};
} // namespace rive

#endif