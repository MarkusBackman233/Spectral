#include "MeshComponent.h"
#include "VehicleComponent.h"
#include "CompoundBodyComponent.h"
#include "Mesh.h"
#include "iRender.h"
#include "GameObject.h"
#include "Editor.h"
#include "PropertyWindowFactory.h"
#include "DefaultMaterial.h"
#include "ResourceManager.h"
#include "PhysXManager.h"
#ifdef EDITOR
#include <MaterialEditor.h>
#endif // EDITOR
#include <Thumbnail.h>
#include "RenderManager.h"
#include "AnimatorComponent.h"
#include "RagdollComponent.h"
#include "ArmIKComponent.h"
#include "DeviceResources.h"

MeshComponent::MeshComponent(GameObject* owner)
    : Component(owner)
    , m_mesh(nullptr)
{
}

MeshComponent::MeshComponent(GameObject* owner, MeshComponent* meshComponent)
    : Component(owner)
{
	SetMesh(meshComponent->GetMesh());
    m_mass = meshComponent->m_mass;
    m_physicsType = meshComponent->m_physicsType;
    m_collisionShape = meshComponent->m_collisionShape;
    m_kinematic = meshComponent->m_kinematic;
    m_visible = meshComponent->m_visible;
    m_materialOverride = meshComponent->m_materialOverride;
    m_materials = meshComponent->m_materials;
    m_boneOffsets = meshComponent->m_boneOffsets;
}

MeshComponent::MeshComponent(GameObject* owner, std::shared_ptr<Model> mesh)
    : Component(owner)
{
	SetMesh(mesh);
}

MeshComponent::~MeshComponent()
{
    ReleaseActor();
}

void MeshComponent::ReleaseActor()
{
    if (m_interpolated)
    {
        m_interpolated = false;
        if (!PhysXManager::IsShutDown())
        {
            PhysXManager::GetInstance()->UnregisterInterpolatedBody(this);
        }
    }
    if (m_actor && PhysXManager::IsShutDown())
    {
        m_actor = nullptr; // released with the PhysX scene at exit
    }
    if (m_actor)
    {
        PxU32 numShapes = m_actor->getNbShapes();
        std::vector<PxShape*> shapes(numShapes);
        m_actor->getShapes(shapes.data(), numShapes);
        for (PxU32 i = 0; i < numShapes; i++)
        {
            m_actor->detachShape(*shapes[i]);
        }
        m_actor->release();
        m_actor = nullptr;
    }
}

void MeshComponent::Start()
{
    ReleaseActor();
    m_initialMatrix = m_owner->GetWorldMatrix();
    m_lastPosition = m_owner->GetWorldMatrix().GetPosition();
    m_measuredVelocity = Math::Vector3(0.0f, 0.0f, 0.0f);
    m_initialState.Valid = true;
    m_initialState.Kinematic = m_kinematic;
    m_initialState.Visible = m_visible;
    m_initialState.Mass = m_mass;
    m_initialState.MaterialOverride = m_materialOverride;
    m_initialState.Materials = m_materials;
    m_initialState.BoneOffsets = m_boneOffsets;
    m_uniqueMaterials = false;

    if (m_physicsType == PhysXManager::PhysicsType::NoCollision || m_mesh == nullptr)
    {
        return;
    }

    auto physicsType = static_cast<PhysXManager::PhysicsType>(m_physicsType);
    const bool trigger = IsTrigger();
    if (trigger)
    {
        physicsType = PhysXManager::PhysicsType::DynamicActor;
    }
    // Part of a compound body (Compound Body Component on this object or above it): it collects the shape
    m_compoundPart = !trigger && physicsType != PhysXManager::PhysicsType::VehicleActor && CompoundBodyComponent::FindFor(m_owner) != nullptr;
    if (m_compoundPart)
    {
        return;
    }
    if (physicsType == PhysXManager::PhysicsType::VehicleActor)
    {
        // Part of a vehicle's body: the Vehicle component above collects the shape into its own actor
        for (GameObject* parent = m_owner; parent; parent = parent->GetParent())
        {
            if (parent->GetComponentOfType<VehicleComponent>())
            {
                return;
            }
        }
        Logger::Warning("{} has physics type Vehicle but no Vehicle component on it or above it, it doesn't collide", m_owner->GetName());
        return;
    }

    m_actor = PhysXManager::GetInstance()->CreateActor(physicsType, m_owner->GetWorldMatrix());
    m_actor->userData = m_owner;

    // A single convex hull around a whole model filled tunnels, doorways and stairs: static actors use the triangles.
    // PhysX can't simulate a dynamic triangle mesh, so only static and kinematic actors get one
    const bool kinematicActor = physicsType == PhysXManager::PhysicsType::DynamicActor && m_kinematic;
    // PhysX trigger shapes can't be triangle meshes, a trigger is always the convex hull
    m_triangleShape = trigger ? false : m_collisionShape == CollisionShape::TriangleMesh ? (physicsType == PhysXManager::PhysicsType::StaticActor || kinematicActor)
        : m_collisionShape == CollisionShape::Auto && physicsType == PhysXManager::PhysicsType::StaticActor;
    if (m_collisionShape == CollisionShape::TriangleMesh && !m_triangleShape)
    {
        Logger::Warning("{}: a dynamic body that isn't kinematic can't use a triangle mesh, it collides with its convex hull", m_owner->GetName());
    }
    PxTransform pose = PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix());
    PxShape* shape = nullptr;
    if (m_triangleShape)
    {
        Math::Vector3 scale;
        PhysXManager::DecomposeForShape(m_owner->GetWorldMatrix(), pose, scale);
        shape = PhysXManager::GetInstance()->CreateModelTriangleShape(GetMesh(), scale);
    }
    if (!shape)
    {
        m_triangleShape = false;
        shape = PhysXManager::GetInstance()->CreateConvexTriangleShape(GetMesh(), GetOwner()->GetWorldMatrix().GetScale());
    }
    m_actor->setGlobalPose(pose);
    PxFilterData filter;
    filter.word0 = 1;
    shape->setQueryFilterData(filter);
    if (trigger)
    {
        // Simulation off before the trigger flag, PhysX refuses a shape that is both. Not a query shape, so
        // raycasts, overlaps and character controller sweeps go through it
        shape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, false);
        shape->setFlag(PxShapeFlag::eSCENE_QUERY_SHAPE, false);
        shape->setFlag(PxShapeFlag::eTRIGGER_SHAPE, true);
    }

    m_actor->attachShape(*shape);
    shape->release(); // the actor holds the reference now

    if (trigger)
    {
        m_actor->is<PxRigidDynamic>()->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, true);
    }
    else if (auto rigidActor = m_actor->is<PxRigidDynamic>())
    {
        PxRigidBodyExt::setMassAndUpdateInertia(*rigidActor, m_mass);
        rigidActor->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, m_kinematic);
        if (!m_kinematic)
        {
            rigidActor->setRigidBodyFlag(PxRigidBodyFlag::eENABLE_CCD, m_mass < 5.0f);
        }
        // Kinematic ones too: a script can make them simulated later (WriteInterpolatedPose skips kinematic bodies)
        m_hasPreviousPose = false;
        m_wasAwake = true;
        m_interpolated = true;
        PhysXManager::GetInstance()->RegisterInterpolatedBody(this);
    }
}

void MeshComponent::Reset()
{
    // A compound body's part moved with its root, which puts itself back
    if (m_physicsType == PhysXManager::PhysicsType::DynamicActor && !m_compoundPart)
    {
        m_owner->SetWorldMatrix(m_initialMatrix);
    }
    if (m_initialState.Valid)
    {
        m_kinematic = m_initialState.Kinematic;
        m_visible = m_initialState.Visible;
        m_mass = m_initialState.Mass;
        m_materialOverride = m_initialState.MaterialOverride;
        m_materials = m_initialState.Materials;
        m_uniqueMaterials = false;
        m_boneOffsets = m_initialState.BoneOffsets;
        m_poseModel = nullptr;
    }
}

void MeshComponent::OnActiveChanged(bool active)
{
    // Out of the physics scene while inactive and back when enabled again (a group switched off and on by a load
    // zone). The actor is recreated when the simulation starts again anyway
    PhysXManager::SetActorInScene(m_actor, active);
}

void MeshComponent::Render()
{
    if(m_mesh.get() != nullptr && m_visible)
    {
        const SkeletonPose* pose = nullptr;
        if (m_mesh->HasSkeleton())
        {
            if (!IsPoseValid())
            {
                UpdatePose();
            }
            pose = m_isPosed ? &m_pose : nullptr;
        }
        if (pose && m_mesh->IsSkinned())
        {
            LockedContext lockedContext = Render::GetContext();
            m_skinningPalette.Upload(Render::GetDevice(), lockedContext.GetContext(), pose->SkinMatrices);
        }
        if (!pose && m_mesh->HasLods())
        {
            // Generated trees and other models with LODs: the detail level for the camera's distance
            const Math::Matrix& world = GetOwner()->GetWorldMatrix();
            const Math::Vector3 scale = world.GetScale();
            const float largestScale = std::max(scale.x, std::max(scale.y, scale.z));
            const float distance = (world.GetPosition() - Render::GetCameraPosition()).Length();
            // Inside a fade band both LODs draw, their shaders dither them into each other
            for (int lod = 0; lod < m_mesh->GetLodCount(); lod++)
            {
                if (distance >= m_mesh->GetLodDrawStart(lod, largestScale) && distance < m_mesh->GetLodDrawEnd(lod, largestScale))
                {
                    RenderSubMesh(m_mesh->GetLodRoot(lod), nullptr);
                }
            }
        }
        else
        {
            RenderSubMesh(m_mesh->m_root, pose);
        }
        if (m_mesh->m_billboardBuffer)
        {
            RenderManager::GetInstance()->GetInstanceManager()->AddInstance(DrawableInstance{ m_mesh->m_billboardBuffer, m_mesh->GetMaterials().back() }, GetOwner()->GetWorldMatrix());
        }
    }
}

void MeshComponent::RenderSubMesh(const SubMesh& subMesh, const SkeletonPose* pose)
{
    if (subMesh.m_mesh)
    {
        std::shared_ptr<Mesh> mesh = subMesh.m_mesh;
        Math::Matrix matrix = subMesh.m_localMatrix * GetOwner()->GetWorldMatrix();
        if (pose)
        {
            const bool hasNode = subMesh.m_nodeIndex >= 0 && subMesh.m_nodeIndex < static_cast<int32_t>(pose->NodeTransforms.size());
            const Math::Matrix& nodeMatrix = hasNode ? pose->NodeTransforms[subMesh.m_nodeIndex] : subMesh.m_localMatrix;
            if (mesh->IsSkinned())
            {
                mesh = GetSkinnedMesh(subMesh.m_mesh);
                {
                    LockedContext lockedContext = Render::GetContext();
                    GpuSkinning::Skin(Render::GetDevice(), lockedContext.GetContext(), *subMesh.m_mesh, *mesh, m_skinningPalette, nodeMatrix);
                }
                // The skinned vertices are already in model space
                matrix = GetOwner()->GetWorldMatrix();
            }
            else
            {
                // Rigid meshes follow their animated node
                matrix = nodeMatrix * GetOwner()->GetWorldMatrix();
            }
        }

        Render::DrawInstance(mesh, GetMaterial(subMesh.m_materialIndex), matrix);
    }

    for (auto& subMesh : subMesh.m_submeshes)
    {
        RenderSubMesh(subMesh, pose);
    }
}

bool MeshComponent::IsPoseValid() const
{
    return m_mesh && m_poseModel == m_mesh.get() && m_pose.NodeTransforms.size() == m_mesh->m_skeleton.Nodes.size();
}

void MeshComponent::UpdatePose()
{
    if (!m_mesh || !m_mesh->HasSkeleton())
    {
        m_poseModel = nullptr;
        m_isPosed = false;
        return;
    }

    const Skeleton& skeleton = m_mesh->m_skeleton;
    const std::vector<Math::Matrix>* animatedPose = nullptr;
    if (auto animator = m_owner->GetComponentOfType<AnimatorComponent>())
    {
        animatedPose = animator->GetLocalPose(*m_mesh);
    }
    if (animatedPose && animatedPose->size() == skeleton.Nodes.size())
    {
        m_basePose = *animatedPose;
    }
    else
    {
        animatedPose = nullptr;
        m_basePose.resize(skeleton.Nodes.size());
        for (size_t i = 0; i < skeleton.Nodes.size(); i++)
        {
            m_basePose[i] = skeleton.Nodes[i].LocalBind;
        }
    }

    m_localPose = m_basePose;
    for (const auto& [bone, offset] : m_boneOffsets)
    {
        const int32_t node = skeleton.FindNode(bone);
        if (node >= 0)
        {
            m_localPose[node] = offset * m_localPose[node];
        }
    }
    // Hit reactions bend bones on top of the animation
    bool reacting = false;
    if (auto animator = m_owner->GetComponentOfType<AnimatorComponent>(); animator && animator->HasHitReactions())
    {
        animator->ApplyHitReactions(*m_mesh, m_localPose);
        reacting = true;
    }
    // Arm IK moves the hands to their targets, not while a ragdoll moves the body
    auto ragdoll = m_owner->GetComponentOfType<RagdollComponent>();
    const bool ragdollActive = ragdoll && ragdoll->IsActive();
    bool armIK = false;
    if (auto ik = m_owner->GetComponentOfType<ArmIKComponent>(); ik && !ragdollActive)
    {
        ik->ApplyPose(*m_mesh, m_localPose);
        armIK = ik->IsActive();
    }
    // An active ragdoll's bodies replace the animated transforms of their bones
    if (ragdollActive)
    {
        ragdoll->ApplyPose(*m_mesh, m_localPose);
    }
    skeleton.EvaluatePose(m_localPose, m_pose);
    m_poseModel = m_mesh.get();
    m_isPosed = animatedPose != nullptr || !m_boneOffsets.empty() || ragdollActive || reacting || armIK;

    // The pose is valid from here on, attached objects read it back
    for (GameObject* child : m_owner->GetChildren())
    {
        if (!child->GetParentBone().empty())
        {
            child->FollowParent();
        }
    }
}

bool MeshComponent::GetBoneModelMatrix(int32_t node, Math::Matrix& matrix)
{
    if (!m_mesh || node < 0 || node >= static_cast<int32_t>(m_mesh->m_skeleton.Nodes.size()))
    {
        return false;
    }
    if (!IsPoseValid())
    {
        UpdatePose();
    }
    matrix = m_pose.NodeTransforms[node];
    return true;
}

bool MeshComponent::GetBoneModelMatrix(const std::string& bone, Math::Matrix& matrix)
{
    return m_mesh && GetBoneModelMatrix(m_mesh->m_skeleton.FindNode(bone), matrix);
}

void MeshComponent::SetBoneModelMatrix(int32_t node, const Math::Matrix& matrix)
{
    Math::Matrix current;
    if (!GetBoneModelMatrix(node, current))
    {
        return;
    }
    // model = offset * base * parentModel, solved for the offset
    const int32_t parent = m_mesh->m_skeleton.Nodes[node].Parent;
    const Math::Matrix local = parent >= 0 ? matrix * m_pose.NodeTransforms[parent].GetInverse() : matrix;
    SetBoneOffset(m_mesh->m_skeleton.Nodes[node].Name, local * m_basePose[node].GetInverse());
}

void MeshComponent::SetBoneOffset(const std::string& bone, const Math::Matrix& offset)
{
    m_boneOffsets[bone] = offset;
    UpdatePose();
}

void MeshComponent::ResetBoneOffset(const std::string& bone)
{
    m_boneOffsets.erase(bone);
    UpdatePose();
}

void MeshComponent::ResetBoneOffsets()
{
    m_boneOffsets.clear();
    UpdatePose();
}

std::shared_ptr<Mesh> MeshComponent::GetSkinnedMesh(const std::shared_ptr<Mesh>& source)
{
    if (m_skinnedModel != m_mesh.get())
    {
        m_skinnedMeshes.clear();
        m_skinnedModel = m_mesh.get();
    }

    auto& skinnedMesh = m_skinnedMeshes[source];
    if (!skinnedMesh)
    {
        skinnedMesh = GpuSkinning::CreateSkinnedCopy(Render::GetDevice(), *source);
    }
    return skinnedMesh;
}

std::shared_ptr<DefaultMaterial> MeshComponent::GetMaterial(size_t slot)
{
    if (m_materialOverride)
    {
        return m_materialOverride;
    }
    if (HasMaterial(slot))
    {
        return m_materials[slot];
    }

    auto& materials = m_mesh->GetMaterials();
    if (slot >= materials.size())
    {
        materials.resize(slot + 1);
    }
    auto& material = materials[slot];
    if (!material)
    {
        material = ResourceManager::GetInstance()->GetResource<DefaultMaterial>("Default.material");
    }
    return material;
}

std::vector<std::shared_ptr<DefaultMaterial>> MeshComponent::GetDrawnMaterials()
{
    if (m_materialOverride)
    {
        return { m_materialOverride };
    }
    std::vector<std::shared_ptr<DefaultMaterial>> materials;
    if (!m_mesh)
    {
        return materials;
    }
    // Models without material slots are still drawn with one
    const size_t numSlots = std::max<size_t>(m_mesh->GetMaterials().size(), 1);
    for (size_t slot = 0; slot < numSlots; slot++)
    {
        materials.push_back(GetMaterial(slot));
    }
    return materials;
}

void MeshComponent::MakeMaterialsUnique()
{
    if (m_uniqueMaterials || !m_mesh)
    {
        return;
    }
    m_uniqueMaterials = true;
    if (m_materialOverride)
    {
        m_materialOverride = DefaultMaterial::CreateInstance(m_materialOverride);
        return;
    }
    const std::vector<std::shared_ptr<DefaultMaterial>> materials = GetDrawnMaterials();
    for (size_t slot = 0; slot < materials.size(); slot++)
    {
        if (materials[slot])
        {
            SetMaterial(slot, DefaultMaterial::CreateInstance(materials[slot]));
        }
    }
}

void MeshComponent::SetMaterial(size_t slot, std::shared_ptr<DefaultMaterial> material)
{
    if (slot >= m_materials.size())
    {
        if (!material)
        {
            return;
        }
        m_materials.resize(slot + 1);
    }
    m_materials[slot] = material;
    while (!m_materials.empty() && !m_materials.back())
    {
        m_materials.pop_back();
    }
}

#ifdef EDITOR
void MeshComponent::EditMaterials()
{
    // Models without material slots are still drawn with one
    const size_t numSlots = std::max<size_t>(m_mesh->GetMaterials().size(), 1);
    for (size_t slot = 0; slot < numSlots; slot++)
    {
        ImGui::PushID(static_cast<int>(slot));
        auto material = GetMaterial(slot);
        ImGui::Text(HasMaterial(slot) ? "%s" : "%s (model)", material ? material->GetFilename().c_str() : "None");
        if (material)
        {
            ImGui::Image(ThumbnailManager::GetThumbnail(material.get())->GetSRV(), Editor::GetInstance()->GetDefaultTextureSize());
        }
        std::shared_ptr<DefaultMaterial> droppedMaterial;
        if (Editor::GetInstance()->GetDropResource(droppedMaterial))
        {
            SetMaterial(slot, droppedMaterial);
        }
        if (HasMaterial(slot) && ImGui::Button("Use Model Material"))
        {
            SetMaterial(slot, nullptr);
        }
        ImGui::Separator();
        ImGui::PopID();
    }
}
#endif // EDITOR


void MeshComponent::Update(float deltaTime)
{
    // Includes moves made by scripts after this update last frame, so it is one frame behind them at most
    const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
    if (deltaTime > 0.0f)
    {
        m_measuredVelocity = (position - m_lastPosition) / deltaTime;
    }
    m_lastPosition = position;

    auto dynamicActor = GetDynamicActor();
    if (dynamicActor == nullptr)
    {
        return;
    }

    if (m_kinematic || IsTrigger())
    {
        // Kinematic actors follow the game object, e.g. when it is moved by navigation or scripts
        dynamicActor->setKinematicTarget(PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix()));
        return;
    }

    // A simulated body's transform is written after the physics steps (WriteInterpolatedPose): read here, before the
    // frame's steps, it was a frame behind everything written after them, e.g. cargo sank into a moving vehicle's bed
}

void MeshComponent::CapturePreviousPose()
{
    if (PxRigidDynamic* actor = GetDynamicActor())
    {
        const PxTransform pose = actor->getGlobalPose();
        const float values[7] = { pose.q.x, pose.q.y, pose.q.z, pose.q.w, pose.p.x, pose.p.y, pose.p.z };
        std::copy(values, values + 7, m_previousPose);
        m_hasPreviousPose = true;
    }
}

void MeshComponent::WriteInterpolatedPose(float alpha)
{
    PxRigidDynamic* actor = GetDynamicActor();
    if (actor == nullptr || m_kinematic || IsTrigger() || !m_owner->IsActive())
    {
        return;
    }
    // Once more after falling asleep, so the last step's pose is drawn
    const bool awake = !actor->isSleeping();
    if (!awake && !m_wasAwake)
    {
        return;
    }
    m_wasAwake = awake;
    PxTransform pose = actor->getGlobalPose();
    if (m_hasPreviousPose && alpha < 1.0f)
    {
        const PxTransform previous(PxVec3(m_previousPose[4], m_previousPose[5], m_previousPose[6]), PxQuat(m_previousPose[0], m_previousPose[1], m_previousPose[2], m_previousPose[3]));
        pose = PxTransform(previous.p + (pose.p - previous.p) * alpha, PxSlerp(alpha, previous.q, pose.q).getNormalized());
    }
    const Math::Vector3 scale = m_owner->GetWorldMatrix().GetScale();
    PxMat44 pxMatrix(pose);
    m_owner->SetWorldMatrix(Math::Matrix::MakeScale(scale) * *reinterpret_cast<Math::Matrix*>(&pxMatrix));
}

Json::Object MeshComponent::SaveComponent()
{
    Json::Object object;
    if (m_mesh)
    {
        object.emplace("Mesh", GetMesh()->GetFilename());
    }
    else
    {
        object.emplace("Mesh", "NoName");
    }

    object.emplace("Physics Type", m_physicsType);
    object.emplace("Collision Shape", static_cast<int>(m_collisionShape));
    object.emplace("Mass", m_mass);
    object.emplace("Kinematic", m_kinematic);
    object.emplace("Visible", m_visible);
    if (m_materialOverride)
    {
        object.emplace("Material", m_materialOverride->GetFilename());
    }
    if (!m_materials.empty())
    {
        Json::Array materials;
        for (const auto& material : m_materials)
        {
            materials.push_back(material ? material->GetFilename() : std::string());
        }
        object.emplace("Materials", materials);
    }
    if (!m_boneOffsets.empty())
    {
        Json::Array boneOffsets;
        for (const auto& [bone, offset] : m_boneOffsets)
        {
            Json::Array matrix;
            for (size_t i = 0; i < 16; i++)
            {
                matrix.push_back(offset.data[i / 4][i % 4]);
            }
            Json::Object boneOffset;
            boneOffset.emplace("Bone", bone);
            boneOffset.emplace("Matrix", matrix);
            boneOffsets.push_back(boneOffset);
        }
        object.emplace("BoneOffsets", boneOffsets);
    }

    return std::move(object);
}

void MeshComponent::LoadComponent(const rapidjson::Value& object)
{
    std::string meshName = object["Mesh"].GetString();
    if (meshName != "NoName")
    {
        m_mesh = ResourceManager::GetInstance()->GetResource<Model>(meshName);
    }
    if (object.HasMember("Physics Type"))
    {
        SetPhysicsType(object["Physics Type"].GetInt());
    }
    m_collisionShape = CollisionShape::Auto;
    if (object.HasMember("Collision Shape") && object["Collision Shape"].IsInt())
    {
        m_collisionShape = static_cast<CollisionShape>(std::clamp(object["Collision Shape"].GetInt(), 0, 2));
    }
    if (object.HasMember("Mass") && object["Mass"].IsNumber())
    {
        m_mass = object["Mass"].GetFloat();
    }
    if (object.HasMember("Kinematic") && object["Kinematic"].IsBool())
    {
        m_kinematic = object["Kinematic"].GetBool();
    }
    if (object.HasMember("Visible") && object["Visible"].IsBool())
    {
        m_visible = object["Visible"].GetBool();
    }
    if (object.HasMember("Material") && object["Material"].IsString())
    {
        SetMaterialOverride(object["Material"].GetString());
    }
    m_materials.clear();
    if (object.HasMember("Materials") && object["Materials"].IsArray())
    {
        for (const auto& material : object["Materials"].GetArray())
        {
            const std::string materialName = material.IsString() ? material.GetString() : "";
            m_materials.push_back(materialName.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName));
        }
    }
    m_boneOffsets.clear();
    if (object.HasMember("BoneOffsets") && object["BoneOffsets"].IsArray())
    {
        for (const auto& boneOffset : object["BoneOffsets"].GetArray())
        {
            if (!boneOffset.IsObject() || !boneOffset.HasMember("Bone") || !boneOffset["Bone"].IsString() ||
                !boneOffset.HasMember("Matrix") || !boneOffset["Matrix"].IsArray() || boneOffset["Matrix"].Size() != 16)
            {
                continue;
            }
            Math::Matrix offset;
            for (rapidjson::SizeType i = 0; i < 16; i++)
            {
                offset.data[i / 4][i % 4] = boneOffset["Matrix"][i].GetFloat();
            }
            m_boneOffsets[boneOffset["Bone"].GetString()] = offset;
        }
    }
    m_poseModel = nullptr;
}

#ifdef EDITOR
void MeshComponent::ComponentEditor()
{
    std::string meshName = m_mesh ? m_mesh->GetFilename() : "Null";

    ImGui::Text(std::string("Mesh: " + meshName).c_str());

    bool changed = false;

    if (m_mesh)
    {
        ImGui::Text(m_mesh->GetFilename().c_str());
        ImGui::Image(ThumbnailManager::GetThumbnail(m_mesh.get())->GetSRV(), Editor::GetInstance()->GetDefaultTextureSize());
    }
    else
    {
        ImGui::Text("Null Mesh");
    }

    if (Editor::GetInstance()->GetDropResource(m_mesh))
    {
        changed |= true;
    }

    ImGui::Separator();

    if (!m_mesh)
        return;

    ImGui::Checkbox("Visible", &m_visible);
    if (m_materialOverride)
    {
        ImGui::Text(std::string("Material Override: " + m_materialOverride->GetFilename()).c_str());
        if (ImGui::Button("Clear Override"))
        {
            m_materialOverride = nullptr;
        }
    }
    else
    {
        EditMaterials();
    }

    if (changed)
    {
        m_mesh->SetUnsaved();
        ThumbnailManager::RegenerateThumbnail(m_mesh.get());
    }

    if (m_mesh->HasSkeleton())
    {
        EditBones();
    }

    static  std::unordered_map<PhysXManager::PhysicsType, std::string> rigidbodyTypes =
    { {PhysXManager::PhysicsType::StaticActor, "Static"},
     {PhysXManager::PhysicsType::DynamicActor, "Dynamic"},
     {PhysXManager::PhysicsType::VehicleActor, "Vehicle"},
     {PhysXManager::PhysicsType::NoCollision, "No Collision"},
     {PhysXManager::PhysicsType::Trigger, "Trigger"} };

    auto currentType = rigidbodyTypes.find(static_cast<PhysXManager::PhysicsType>(m_physicsType));
    if (ImGui::BeginCombo("Rigidbody Type", currentType != rigidbodyTypes.end() ? currentType->second.c_str() : "Unknown"))
    {
        ImGui::Separator();
        for (const auto& [rigidbodyType, name] : rigidbodyTypes)
        {
            bool isSelected = rigidbodyType == m_physicsType;
            if (ImGui::Selectable(name.c_str(), isSelected))
            {
                SetPhysicsType(rigidbodyType);
            }
        }
        ImGui::EndCombo();
    }
    if (IsTrigger())
    {
        ImGui::TextDisabled("Trigger volume: the model's convex hull");
        ImGui::SetItemTooltip("Scripts on this object and on the objects that enter get OnTriggerEnter(other),\n"
            "OnTriggerStay(other) every frame and OnTriggerLeave(other). Dynamic bodies, kinematic bodies and\n"
            "character controllers are reported, static geometry isn't. Raycasts go through it");
    }
    else if (m_physicsType != PhysXManager::PhysicsType::NoCollision)
    {
        static const char* shapeNames[] = { "Auto", "Convex Hull", "Triangle Mesh" };
        int shape = static_cast<int>(m_collisionShape);
        if (ImGui::Combo("Collision Shape", &shape, shapeNames, IM_ARRAYSIZE(shapeNames)))
        {
            m_collisionShape = static_cast<CollisionShape>(shape);
        }
        ImGui::SetItemTooltip("Auto: the model's triangles when static (walkable tunnels, stairs, doorways), its convex hull when dynamic.\n"
            "Convex Hull: one solid shape around the whole model, cheap.\nTriangle Mesh: the triangles, static or kinematic bodies only.\n"
            "View > Physics Shapes shows them");
    }
    if (m_physicsType == PhysXManager::PhysicsType::DynamicActor)
    {
        ImGui::PushItemWidth(104);
        if (ImGui::DragFloat("Mass", &m_mass, 0.1f, 0.01f, 10000.0f))
        {
            SetMass(m_mass);
        }
        ImGui::PopItemWidth();
        bool isKinematic = m_kinematic;
        if (ImGui::Checkbox("Kinematic", &isKinematic))
        {
            SetKinematic(isKinematic);
        }
    }

}

void MeshComponent::EditBones()
{
    const auto& nodes = m_mesh->m_skeleton.Nodes;
    if (m_selectedBone >= static_cast<int32_t>(nodes.size()))
    {
        m_selectedBone = -1;
    }
    if (!ImGui::TreeNode("Bones"))
    {
        return;
    }

    // Parents are stored before their children, so depths can be filled in one pass
    std::vector<int> depths(nodes.size(), 0);
    for (size_t i = 0; i < nodes.size(); i++)
    {
        depths[i] = nodes[i].Parent >= 0 ? depths[nodes[i].Parent] + 1 : 0;
    }

    if (ImGui::BeginChild("##Bones", ImVec2(0.0f, 200.0f), true))
    {
        for (size_t i = 0; i < nodes.size(); i++)
        {
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + depths[i] * 10.0f);
            const std::string label = HasBoneOffset(nodes[i].Name) ? nodes[i].Name + " *" : nodes[i].Name;
            if (ImGui::Selectable(label.c_str(), m_selectedBone == static_cast<int32_t>(i)))
            {
                // Clicking the selected bone again goes back to moving the object
                m_selectedBone = m_selectedBone == static_cast<int32_t>(i) ? -1 : static_cast<int32_t>(i);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();

    if (m_selectedBone >= 0)
    {
        ImGui::Text("Posing %s with the viewport gizmo", nodes[m_selectedBone].Name.c_str());
        if (ImGui::Button("Reset Bone"))
        {
            ResetBoneOffset(nodes[m_selectedBone].Name);
        }
        ImGui::SameLine();
        if (ImGui::Button("Done"))
        {
            m_selectedBone = -1;
        }
    }
    else
    {
        ImGui::TextDisabled("Select a bone to pose it with the viewport gizmo");
    }
    if (!m_boneOffsets.empty() && ImGui::Button("Reset All Bones"))
    {
        ResetBoneOffsets();
    }
    ImGui::TreePop();
}
#endif

void MeshComponent::SetMesh(std::shared_ptr<Model> mesh)
{
	m_mesh = mesh;
}

void MeshComponent::SetPhysicsType(int physicsType)
{
    m_physicsType = physicsType;
}

void MeshComponent::SyncActorToOwner()
{
    if (m_actor == nullptr)
    {
        return;
    }
    auto pose = PhysXManager::MatrixToPxTransform(m_owner->GetWorldMatrix());
    if (m_triangleShape)
    {
        // Mirrored objects: the pose without the mirror, the shape's scale has it
        Math::Vector3 scale;
        PhysXManager::DecomposeForShape(m_owner->GetWorldMatrix(), pose, scale);
    }
    if (auto dynamicActor = GetDynamicActor(); dynamicActor && (m_kinematic || IsTrigger()))
    {
        dynamicActor->setKinematicTarget(pose);
    }
    else
    {
        m_actor->setGlobalPose(pose);
        // Nothing to blend from across a move made by a script
        m_hasPreviousPose = false;
        m_wasAwake = true;
    }
}

PxRigidDynamic* MeshComponent::GetDynamicActor() const
{
    return m_actor ? m_actor->is<PxRigidDynamic>() : nullptr;
}

bool MeshComponent::IsDynamic() const
{
    return GetDynamicActor() != nullptr;
}

bool MeshComponent::IsTrigger() const
{
    return m_physicsType == PhysXManager::PhysicsType::Trigger;
}

bool MeshComponent::IsKinematic() const
{
    return m_kinematic;
}

void MeshComponent::SetKinematic(bool kinematic)
{
    if (IsTrigger())
    {
        return; // always kinematic
    }
    if (!kinematic && m_triangleShape && GetDynamicActor())
    {
        Logger::Warning("{}: a triangle mesh collision can't be simulated, it stays kinematic (use Collision Shape Convex Hull)", m_owner->GetName());
        return;
    }
    m_kinematic = kinematic;
    if (auto actor = GetDynamicActor())
    {
        actor->setRigidBodyFlag(PxRigidBodyFlag::eKINEMATIC, kinematic);
        if (!kinematic)
        {
            actor->wakeUp();
        }
    }
}

#define REQUIRE_SIMULATED_ACTOR(returnValue) \
    auto actor = GetDynamicActor(); \
    if (actor == nullptr || m_kinematic) return returnValue;

void MeshComponent::AddForce(const Math::Vector3& force)
{
    REQUIRE_SIMULATED_ACTOR();
    actor->addForce(PhysXManager::Vector3ToPxVector3(force));
}

void MeshComponent::AddImpulse(const Math::Vector3& impulse)
{
    REQUIRE_SIMULATED_ACTOR();
    actor->addForce(PhysXManager::Vector3ToPxVector3(impulse), PxForceMode::eIMPULSE);
}

void MeshComponent::AddImpulseAtPosition(const Math::Vector3& impulse, const Math::Vector3& position)
{
    REQUIRE_SIMULATED_ACTOR();
    PxRigidBodyExt::addForceAtPos(*actor, PhysXManager::Vector3ToPxVector3(impulse), PhysXManager::Vector3ToPxVector3(position), PxForceMode::eIMPULSE);
}

void MeshComponent::AddTorqueImpulse(const Math::Vector3& torque)
{
    REQUIRE_SIMULATED_ACTOR();
    actor->addTorque(PhysXManager::Vector3ToPxVector3(torque), PxForceMode::eIMPULSE);
}

void MeshComponent::SetLinearVelocity(const Math::Vector3& velocity)
{
    REQUIRE_SIMULATED_ACTOR();
    actor->setLinearVelocity(PhysXManager::Vector3ToPxVector3(velocity));
}

Math::Vector3 MeshComponent::GetLinearVelocity() const
{
    REQUIRE_SIMULATED_ACTOR(m_measuredVelocity);
    return PhysXManager::PxVector3ToVector3(actor->getLinearVelocity());
}

void MeshComponent::SetAngularVelocity(const Math::Vector3& velocity)
{
    REQUIRE_SIMULATED_ACTOR();
    actor->setAngularVelocity(PhysXManager::Vector3ToPxVector3(velocity));
}

Math::Vector3 MeshComponent::GetAngularVelocity() const
{
    REQUIRE_SIMULATED_ACTOR(Math::Vector3(0.0f, 0.0f, 0.0f));
    return PhysXManager::PxVector3ToVector3(actor->getAngularVelocity());
}

float MeshComponent::GetMass() const
{
    if (auto actor = GetDynamicActor())
    {
        return actor->getMass();
    }
    return m_mass;
}

void MeshComponent::SetMass(float mass)
{
    m_mass = std::max(mass, 0.001f);
    if (auto actor = GetDynamicActor(); actor && !IsTrigger())
    {
        PxRigidBodyExt::setMassAndUpdateInertia(*actor, m_mass);
    }
}

void MeshComponent::SetGravityEnabled(bool enabled)
{
    if (auto actor = GetDynamicActor())
    {
        actor->setActorFlag(PxActorFlag::eDISABLE_GRAVITY, !enabled);
        actor->wakeUp();
    }
}

void MeshComponent::SetLinearDamping(float damping)
{
    if (auto actor = GetDynamicActor())
    {
        actor->setLinearDamping(damping);
    }
}

void MeshComponent::SetAngularDamping(float damping)
{
    if (auto actor = GetDynamicActor())
    {
        actor->setAngularDamping(damping);
    }
}

void MeshComponent::WakeUp()
{
    REQUIRE_SIMULATED_ACTOR();
    actor->wakeUp();
}

#undef REQUIRE_SIMULATED_ACTOR

void MeshComponent::SetMaterialOverride(const std::string& materialName)
{
    if (materialName.empty() || materialName == "None")
    {
        m_materialOverride = nullptr;
        return;
    }
    m_materialOverride = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName);
}
