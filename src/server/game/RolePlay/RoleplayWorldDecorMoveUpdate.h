#ifndef RPS_WORLD_DECOR_MOVE_UPDATE_H
#define RPS_WORLD_DECOR_MOVE_UPDATE_H

#include "MeshObject.h"

namespace RpsWorldDecor::Render
{
    // The retail client receives one VALUES block per mesh on a group move.
    // An unchanged follower receives just the HousingDecor presence bits.
    // Never detach it to the room for a frame to invalidate its transform.
    class MoveUpdate final : public BaseEntity
    {
        UF::HousingDecorData _decor;
        UF::UpdateField<UF::MirroredPositionData, int32(WowCS::EntityFragment::FMirroredPositionData_C), 0> _pose;

        bool AddToObjectUpdate() override { return false; }
        void RemoveFromObjectUpdate() override { }
        std::string GetNameForLocaleIdx(LocaleConstant) const override { return {}; }

    public:
        MoveUpdate(MeshObject const& mesh, bool transform, bool reparent, bool resize)
        {
            using Fragment = WowCS::EntityFragment;
            _Create(mesh.GetGUID());
            m_objectTypeId = TYPEID_MESH_OBJECT;
            m_entityFragments.Add(Fragment::CGObject, false, static_cast<Object const*>(&mesh));
            m_entityFragments.Add(Fragment::FMeshObjectData_C, false, WowCS::GetRawFragmentData(mesh.m_meshObjectData));
            // ConfirmMove clears the private mesh's masks after sending.
            // Preserve a pending dye change or reset in this same VALUES block.
            if (mesh.HasHousingDecorData() && mesh.m_housingDecorData->GetChangesMask().IsAnySet())
                m_entityFragments.Add(Fragment::FHousingDecor_C, false, WowCS::GetRawFragmentData(mesh.m_housingDecorData));
            else
            {
                // World editor meshes have persisted data and no pet. Set the
                // enclosing bit, then omit the unchanged optional payload.
                UF::MutableFieldReference<UF::HousingDecorData, false> marker(_decor);
                marker.ModifyValue(&UF::HousingDecorData::PersistedData, 0);
                _decor.ClearChanged(&UF::HousingDecorData::PersistedData);
                m_entityFragments.Add(Fragment::FHousingDecor_C, false, &_decor);
            }
            m_entityFragments.Add(Fragment::FMirroredPositionData_C, false, WowCS::GetRawFragmentData(_pose));
            for (uint8 i = 0; i < m_entityFragments.UpdateableCount; ++i)
            {
                auto fragment = m_entityFragments.Updateable.Ids[i];
                if (fragment == Fragment::FHousingDecor_C || (transform && fragment == Fragment::FMirroredPositionData_C))
                    m_entityFragments.ContentsChangedMask |= m_entityFragments.Updateable.Masks[i];
            }

            if (!transform)
                return;
            auto pose = m_values.ModifyValue(&MoveUpdate::_pose).ModifyValue(&UF::MirroredPositionData::PositionData);
            if (reparent)
                SetUpdateFieldValue(pose.ModifyValue(&UF::MirroredMeshObjectData::AttachParentGUID), mesh.GetAttachParentGUID());
            Position const& local = mesh.GetLocalPosition();
            SetUpdateFieldValue(pose.ModifyValue(&UF::MirroredMeshObjectData::PositionLocalSpace),
                TaggedPosition<Position::XYZ>(local.GetPositionX(), local.GetPositionY(), local.GetPositionZ()));
            SetUpdateFieldValue(pose.ModifyValue(&UF::MirroredMeshObjectData::RotationLocalSpace), mesh.GetLocalRotation());
            if (resize)
                SetUpdateFieldValue(pose.ModifyValue(&UF::MirroredMeshObjectData::ScaleLocalSpace), mesh.GetLocalScale());
        }
    };
}

#endif
