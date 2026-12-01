#include "CharacterControllerComponent.h"
#include "src/IMGUI/imgui.h"
#include "GameObject.h"
#include "iPhysics.h"
#include "iRender.h"
CharacterControllerComponent::CharacterControllerComponent(GameObject* owner)
	: Component(owner)
	, m_controller(nullptr)
    , m_isOnGround(false)
    , m_hitCeiling(false)
    , m_pushStrength(1.0f)
    , m_stepOffset(0.3f)
    , m_slopeLimitDegrees(50.0f)
{

}

CharacterControllerComponent::CharacterControllerComponent(GameObject* owner, CharacterControllerComponent* characterControllerComponent)
	: Component(owner)
	, m_controller(nullptr)
    , m_isOnGround(false)
    , m_hitCeiling(false)
    , m_pushStrength(characterControllerComponent->m_pushStrength)
    , m_stepOffset(characterControllerComponent->m_stepOffset)
    , m_slopeLimitDegrees(characterControllerComponent->m_slopeLimitDegrees)
{
}

CharacterControllerComponent::~CharacterControllerComponent()
{
    ReleaseController();
}

void CharacterControllerComponent::ReleaseController()
{
    if (m_controller)
    {
        m_controller->release();
        m_controller = nullptr;
    }
}

void CharacterControllerComponent::Start()
{
    ReleaseController();
    m_moveDisplacement = Math::Vector3(0.0f, 0.0f, 0.0f);
    m_collisionEnabled = true;

    auto scale = m_owner->GetWorldMatrix().GetScale();

    PxCapsuleControllerDesc desc;
    m_currentHeight = scale.y;
    desc.height = m_currentHeight;
    desc.radius = std::max(scale.x, scale.z);
    desc.position.x = m_owner->GetWorldMatrix().GetPosition().x;
    desc.position.y = m_owner->GetWorldMatrix().GetPosition().y;
    desc.position.z = m_owner->GetWorldMatrix().GetPosition().z;
    desc.material = PhysXManager::GetInstance()->GetDefaultMaterial();
    desc.stepOffset = std::min(m_stepOffset, desc.height * 0.5f);
    desc.contactOffset = 0.08f;
    desc.slopeLimit = cosf(m_slopeLimitDegrees * PxPi / 180.0f);
    desc.reportCallback = this;

    m_controller = PhysXManager::GetInstance()->GetControllerManager()->createController(desc);
    if (m_controller == nullptr)
    {
        Logger::Error("Could not create character controller for {}", m_owner->GetName());
        return;
    }

    auto actor = m_controller->getActor();
    actor->userData = m_owner;

    PxU32 numShapes = actor->getNbShapes();
    std::vector<PxShape*> shapes(numShapes);
    actor->getShapes(shapes.data(), numShapes);
    for (PxU32 i = 0; i < numShapes; i++)
    {
        // Word 2 keeps the character out of the default raycasts (word 1)
        PxFilterData filter;
        filter.word0 = 1;
        shapes[i]->setQueryFilterData(filter);
    }
}

void CharacterControllerComponent::OnActiveChanged(bool active)
{
    ApplyShapeFlags();
}

void CharacterControllerComponent::SetCollisionEnabled(bool enabled)
{
    m_collisionEnabled = enabled;
    ApplyShapeFlags();
}

void CharacterControllerComponent::ApplyShapeFlags()
{
    // A controller's actor can't leave the scene, its shapes stop colliding and being hit instead (a character in a
    // disabled group must not block the player or catch rays)
    if (m_controller == nullptr)
    {
        return;
    }
    const bool collide = m_collisionEnabled && m_owner->IsActive();
    PxRigidDynamic* actor = m_controller->getActor();
    const PxU32 count = actor->getNbShapes();
    std::vector<PxShape*> shapes(count);
    actor->getShapes(shapes.data(), count);
    for (PxShape* shape : shapes)
    {
        shape->setFlag(PxShapeFlag::eSIMULATION_SHAPE, collide);
        shape->setFlag(PxShapeFlag::eSCENE_QUERY_SHAPE, collide);
    }
}

void CharacterControllerComponent::Reset()
{
    ReleaseController();
    m_moveDisplacement = Math::Vector3(0.0f, 0.0f, 0.0f);
    m_velocity = Math::Vector3(0.0f, 0.0f, 0.0f);
}

void CharacterControllerComponent::Update(float deltaTime)
{
    if (m_controller == nullptr)
    {
        return;
    }
    if (!m_collisionEnabled)
    {
        // Moved by Teleport only (riding in a vehicle): a sweep without collision shapes would still slide along walls
        m_moveDisplacement = Math::Vector3(0.0f, 0.0f, 0.0f);
        m_velocity = Math::Vector3(0.0f, 0.0f, 0.0f);
        m_isOnGround = false;
        m_owner->SetPosition(PhysXManager::PxVector3ToVector3(m_controller->getPosition()));
        return;
    }
    PxControllerFilters filters;
    const Math::Vector3 previousPosition = PhysXManager::PxVector3ToVector3(m_controller->getPosition());
    PxControllerCollisionFlags collisionFlags = m_controller->move(PhysXManager::Vector3ToPxVector3(m_moveDisplacement), 0.001f, deltaTime, filters);
    m_isOnGround = collisionFlags & PxControllerCollisionFlag::eCOLLISION_DOWN;
    m_hitCeiling = collisionFlags & PxControllerCollisionFlag::eCOLLISION_UP;
    m_moveDisplacement = Math::Vector3(0.0f, 0.0f, 0.0f);

    const Math::Vector3 position = PhysXManager::PxVector3ToVector3(m_controller->getPosition());
    m_velocity = deltaTime > 0.0f ? (position - previousPosition) / deltaTime : Math::Vector3(0.0f, 0.0f, 0.0f);
    m_owner->SetPosition(position);
}

Json::Object CharacterControllerComponent::SaveComponent()
{
    Json::Object object;
    object.emplace("PushStrength", m_pushStrength);
    object.emplace("StepOffset", m_stepOffset);
    object.emplace("SlopeLimit", m_slopeLimitDegrees);
    return object;
}

void CharacterControllerComponent::LoadComponent(const rapidjson::Value& object)
{
    if (object.HasMember("PushStrength") && object["PushStrength"].IsNumber())
    {
        m_pushStrength = object["PushStrength"].GetFloat();
    }
    if (object.HasMember("StepOffset") && object["StepOffset"].IsNumber())
    {
        m_stepOffset = object["StepOffset"].GetFloat();
    }
    if (object.HasMember("SlopeLimit") && object["SlopeLimit"].IsNumber())
    {
        m_slopeLimitDegrees = object["SlopeLimit"].GetFloat();
    }
}

#ifdef EDITOR
void CharacterControllerComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	// Same capsule size as Start() creates from the owner scale
	const auto& matrix = m_owner->GetWorldMatrix();
	const Math::Vector3 scale = matrix.GetScale();
	Render::DrawWireCapsule(matrix.GetPosition(), std::max(scale.x, scale.z), scale.y, Math::Vector4(0.4f, 0.82f, 0.9f, 1.0f));
}

void CharacterControllerComponent::ComponentEditor()
{
    ImGui::PushItemWidth(100.0f);
    ImGui::DragFloat("Push Strength", &m_pushStrength, 0.05f, 0.0f, 100.0f);
    ImGui::DragFloat("Step Offset", &m_stepOffset, 0.01f, 0.0f, 2.0f);
    ImGui::DragFloat("Slope Limit", &m_slopeLimitDegrees, 0.5f, 0.0f, 89.0f);
    ImGui::PopItemWidth();
}
#endif // EDITOR

bool CharacterControllerComponent::IsOnGround() const
{
    return m_isOnGround;
}

bool CharacterControllerComponent::HitCeiling() const
{
    return m_hitCeiling;
}

void CharacterControllerComponent::Move(const Math::Vector3& displacement)
{
    m_moveDisplacement = displacement;
}

void CharacterControllerComponent::Teleport(const Math::Vector3& position)
{
    if (m_controller)
    {
        m_controller->setPosition(PxExtendedVec3(position.x, position.y, position.z));
        // setPosition only sets the kinematic actor's target: during the next step the capsule swept from where it was
        // to the new place and shoved everything on the way with unlimited force. Getting out of a vehicle (ridden with
        // collision off, the capsule inside the cab) launched the parked vehicle 150 m up. A teleport doesn't travel
        if (PxRigidDynamic* actor = m_controller->getActor(); actor && actor->getScene())
        {
            actor->setGlobalPose(PxTransform(PxVec3(position.x, position.y, position.z), actor->getGlobalPose().q));
        }
    }
    m_owner->SetPosition(position);
}

float CharacterControllerComponent::GetHeight()
{
    if (m_controller == nullptr)
    {
        return 0.0f;
    }
    return m_currentHeight;
}

void CharacterControllerComponent::SetHeight(float height)
{
    m_currentHeight = height;
    m_controller->resize(height);
}

void CharacterControllerComponent::onShapeHit(const PxControllerShapeHit& hit)
{
    if (m_pushStrength <= 0.0f || hit.actor == nullptr)
    {
        return;
    }
    PxRigidDynamic* dynamicActor = hit.actor->is<PxRigidDynamic>();
    if (dynamicActor == nullptr || (dynamicActor->getRigidBodyFlags() & PxRigidBodyFlag::eKINEMATIC))
    {
        return;
    }

    // Don't push objects we are standing on
    if (hit.dir.y < -0.5f)
    {
        return;
    }

    PxVec3 pushDirection(hit.dir.x, 0.0f, hit.dir.z);
    if (pushDirection.magnitudeSquared() < 0.0001f)
    {
        return;
    }
    pushDirection.normalize();

    // hit.length is the distance moved this frame, which keeps the push independent of the frame rate
    const PxVec3 impulse = pushDirection * m_pushStrength * std::min(hit.length, 0.5f) * 8.0f;
    PxRigidBodyExt::addForceAtPos(*dynamicActor, impulse, PxVec3(static_cast<float>(hit.worldPos.x), static_cast<float>(hit.worldPos.y), static_cast<float>(hit.worldPos.z)), PxForceMode::eIMPULSE);
}
