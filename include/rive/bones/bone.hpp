#ifndef _RIVE_BONE_HPP_
#define _RIVE_BONE_HPP_
#include "rive/generated/bones/bone_base.hpp"
#include <stdio.h>
#include <vector>

namespace rive
{
class Constraint;
class Bone : public BoneBase
{

private:
  std::vector<Bone*> m_ChildBones;
  std::vector<Constraint*> m_PeerConstraints;

public:
  bool validate(CoreContext* context) override;
  StatusCode onAddedClean(CoreContext* context) override;
#ifdef WITH_RIVE_EDITOR
  void editorParentChanged(ContainerComponent* from, ContainerComponent* to)
      override;
#endif
  float x() const override;
  float y() const override;

  inline const std::vector<Bone*> childBones() { return m_ChildBones; }

  void addChildBone(Bone* bone);
  Vec2D tipWorldTranslation() const;
  void addPeerConstraint(Constraint* peer);
#ifdef WITH_RIVE_EDITOR
  void clearPeerConstraintsForEditor() { m_PeerConstraints.clear(); }
#endif
  const std::vector<Constraint*>& peerConstraints() const
  {
    return m_PeerConstraints;
  }

private:
  void lengthChanged() override;
};
} // namespace rive

#endif