#include "NavmeshActorComponent.h"
#include "GameObject.h"
#include "Json.h"
#include "NavigationManager.h"
#include "src/IMGUI/imgui.h"
#include "MathFunctions.h"
#include "iRender.h"

NavmeshActorComponent::NavmeshActorComponent(GameObject* owner)
	: Component(owner)
    , m_agentId(-1)
    , m_hasTarget(false)
    , m_agentParams{ 1.0f, 2.0f, 60.0f, 4.0f, 10.0f, 1.0f, 1.0f, DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OBSTACLE_AVOIDANCE | DT_CROWD_SEPARATION ,0 ,0 ,0 }
{

}

NavmeshActorComponent::NavmeshActorComponent(GameObject* owner, NavmeshActorComponent* characterControllerComponent)
	: Component(owner)
    , m_agentId(-1)
    , m_hasTarget(false)
    , m_agentParams(characterControllerComponent->GetAgentParams())
    , m_lookAtWalkDir(characterControllerComponent->m_lookAtWalkDir)
{
}

NavmeshActorComponent::~NavmeshActorComponent()
{
    if (m_agentId != -1)
    {
        NavigationManager::GetInstance()->RemoveAgent(m_agentId);
    }
}

void NavmeshActorComponent::Start()
{
    m_enabled = true;
    m_hasTarget = false;
    m_hasLookTarget = false;
    m_yrot = m_owner->GetWorldMatrix().GetRotationXYZInRads().y;
    m_initialParams = m_agentParams;
    m_initialTurnRate = m_turnRate;
    m_hasInitialState = true;
    if (m_agentId == -1)
    {
        CreateAgent();
    }
}

void NavmeshActorComponent::Reset()
{
    // SetMaxSpeed from a script used to stay in the component after play stopped (and was saved with the scene)
    if (m_hasInitialState)
    {
        m_agentParams = m_initialParams;
        m_turnRate = m_initialTurnRate;
        m_hasInitialState = false;
    }
    m_hasTarget = false;
    m_hasLookTarget = false;
    if (m_agentId != -1)
    {
        NavigationManager::GetInstance()->RemoveAgent(m_agentId);
    }
    m_agentId = -1;
}

void NavmeshActorComponent::Update(float deltaTime)
{
    if (!m_enabled)
    {
        return;
    }
    const dtCrowdAgent* agent = NavigationManager::GetInstance()->GetAgentData(m_agentId);
    if (agent == nullptr)
    {
        return;
    }
    Math::Vector3 velocity(agent->vel[0], agent->vel[1], agent->vel[2]);
    Math::Vector3 position(agent->npos[0], agent->npos[1], agent->npos[2]);
    position.y += m_agentParams.height * 0.5f;

    m_velocity = velocity;

    if (m_hasTarget)
    {
        Math::Vector3 toTarget = m_target - position;
        toTarget.y = 0.0f;
        if (toTarget.LengthSquared() < agent->params.radius * agent->params.radius)
        {
            m_hasTarget = false;
            NavigationManager::GetInstance()->ResetTarget(m_agentId);
        }
    }
    if (m_lookAtWalkDir)
    {
        // Face the look target if there is one, otherwise the movement direction
        Math::Vector3 facing(0.0f, 0.0f, 0.0f);
        // How fast to turn, 1 = full rate
        float turnWeight = 1.0f;
        if (m_hasLookTarget)
        {
            facing = m_lookTarget - position;
        }
        else
        {
            // Slow velocities are mostly crowd noise (arriving, avoidance, separation) and change direction from
            // frame to frame. Turn less the slower the agent is, so stopping doesn't make it twitch
            facing = velocity;
            facing.y = 0.0f;
            const float speed = facing.Length();
            const float slowSpeed = std::max(m_agentParams.maxSpeed * 0.25f, 0.3f);
            turnWeight = std::clamp((speed - 0.1f) / (slowSpeed - 0.1f), 0.0f, 1.0f);
        }
        facing.y = 0.0f;

        if (facing.Length() > 0.01f && turnWeight > 0.0f)
        {
            facing.Normalize();
            // MakeRotationY gives a front of (-sin, 0, cos)
            const float targetYaw = atan2f(-facing.x, facing.z);
            float difference = targetYaw - m_yrot;
            while (difference > Math::PI) difference -= Math::TwoPI;
            while (difference < -Math::PI) difference += Math::TwoPI;
            m_yrot += difference * std::min(deltaTime * m_turnRate * turnWeight, 1.0f);
        }

        auto mat = Math::Matrix::MakeRotationY(m_yrot);
        auto scale = m_owner->GetWorldMatrix().GetScale();

        mat.SetFront(mat.GetFront() * scale.z);
        mat.SetLeft(mat.GetLeft() * -scale.x);
        mat.SetUp(mat.GetUp() * scale.y);
        // Agent position is at the feet, the object pivot is in the middle of the agent
        mat.SetPosition(position);
        m_owner->SetWorldMatrix(mat);
    }
    else
    {
        m_owner->SetPosition(position);
    }


}

Json::Object NavmeshActorComponent::SaveComponent()
{
    Json::Object object;

    object.emplace("LookAtWalkDir", m_lookAtWalkDir);
    object.emplace("Radius", m_agentParams.radius);
    object.emplace("Height", m_agentParams.height);
    object.emplace("MaxAcceleration", m_agentParams.maxAcceleration);
    object.emplace("MaxSpeed", m_agentParams.maxSpeed);
    object.emplace("CollisionQueryRange", m_agentParams.collisionQueryRange);
    object.emplace("PathOptimizationRange", m_agentParams.pathOptimizationRange);
    object.emplace("SeparationWeight", m_agentParams.separationWeight);
    object.emplace("UpdateFlags", static_cast<int>(m_agentParams.updateFlags));
    object.emplace("ObstacleAvoidanceType", static_cast<int>(m_agentParams.obstacleAvoidanceType));
    object.emplace("QueryFilterType", static_cast<int>(m_agentParams.queryFilterType));

    return std::move(object);
}

void NavmeshActorComponent::LoadComponent(const rapidjson::Value& object)
{
    m_agentParams.radius = object["Radius"].GetFloat();
    m_agentParams.height = object["Height"].GetFloat();
    m_agentParams.maxAcceleration = object["MaxAcceleration"].GetFloat();
    m_agentParams.maxSpeed = object["MaxSpeed"].GetFloat();
    m_agentParams.collisionQueryRange = object["CollisionQueryRange"].GetFloat();
    m_agentParams.pathOptimizationRange = object["PathOptimizationRange"].GetFloat();
    m_agentParams.separationWeight = object["SeparationWeight"].GetFloat();
    m_agentParams.updateFlags = static_cast<unsigned char>(object["UpdateFlags"].GetInt());
    m_agentParams.obstacleAvoidanceType = static_cast<unsigned char>(object["ObstacleAvoidanceType"].GetInt());
    m_agentParams.queryFilterType = static_cast<unsigned char>(object["QueryFilterType"].GetInt());

    if (object.HasMember("LookAtWalkDir"))
        m_lookAtWalkDir = object["LookAtWalkDir"].GetBool();
}

#ifdef EDITOR
void NavmeshActorComponent::DrawGizmos(bool selected)
{
	if (!selected)
	{
		return;
	}
	// The owner sits half the agent height above the navmesh
	const Math::Vector4 color(0.35f, 0.8f, 0.65f, 1.0f);
	const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
	Render::DrawWireCylinder(position, m_agentParams.radius, m_agentParams.height, color);
	Render::DrawArrow(position, position + m_owner->GetWorldMatrix().GetFront() * std::max(m_agentParams.radius * 2.0f, 0.5f), color);
}

void NavmeshActorComponent::ComponentEditor()
{
    ImGui::PushItemWidth(100.0f);
    ImGui::Checkbox("Look At Walk Direction", &m_lookAtWalkDir);
    ImGui::InputFloat("Radius", &m_agentParams.radius);
    ImGui::InputFloat("Height", &m_agentParams.height);
    ImGui::InputFloat("Max Acceleration", &m_agentParams.maxAcceleration);
    ImGui::InputFloat("Max Speed", &m_agentParams.maxSpeed);
    ImGui::InputFloat("Collision Query Range", &m_agentParams.collisionQueryRange);
    ImGui::InputFloat("Path Optimization Range", &m_agentParams.pathOptimizationRange);
    ImGui::InputFloat("Separation Weight", &m_agentParams.separationWeight);

    bool anticipateTurns = (m_agentParams.updateFlags & DT_CROWD_ANTICIPATE_TURNS) != 0;
    bool obstacleAvoidance = (m_agentParams.updateFlags & DT_CROWD_OBSTACLE_AVOIDANCE) != 0;
    bool crowdSeparation = (m_agentParams.updateFlags & DT_CROWD_SEPARATION) != 0;


    if (ImGui::Checkbox("Anticipate Turns", &anticipateTurns))
    {
        if (anticipateTurns)
            m_agentParams.updateFlags |= DT_CROWD_ANTICIPATE_TURNS;
        else
            m_agentParams.updateFlags &= ~DT_CROWD_ANTICIPATE_TURNS;
    }

    if (ImGui::Checkbox("Obstacle Avoidance", &obstacleAvoidance))
    {
        if (obstacleAvoidance)
            m_agentParams.updateFlags |= DT_CROWD_OBSTACLE_AVOIDANCE;
        else
            m_agentParams.updateFlags &= ~DT_CROWD_OBSTACLE_AVOIDANCE;
    }

    if (ImGui::Checkbox("Crowd Separation", &crowdSeparation))
    {
        if (crowdSeparation)
            m_agentParams.updateFlags |= DT_CROWD_SEPARATION;
        else
            m_agentParams.updateFlags &= ~DT_CROWD_SEPARATION;
    }
    //ImGui::InputFloat("Obstacle Avoidance Type", m_agentParams.obstacleAvoidanceType);
    //ImGui::InputFloat("Query Filter Type", m_agentParams.queryFilterType);

    ImGui::PopItemWidth();
}
#endif // EDITOR

void NavmeshActorComponent::SetTarget(const Math::Vector3& target)
{
    if (!m_enabled)
    {
        return;
    }
    if (m_agentId == -1)
    {
        CreateAgent();
    }

    // Arrival and GetDistanceToTarget use the point on the navmesh. A target off the mesh (behind a wall, a random
    // point outside the level) used to never count as reached: the agent stood at the snapped point with HasTarget true
    Math::Vector3 snapped = target;
    if (NavigationManager::GetInstance()->RequestTarget(target, m_agentId, &snapped))
    {
        m_hasTarget = true;
        m_target = snapped;
    }
}
bool NavmeshActorComponent::HasTarget() const
{
    return m_hasTarget;
}

void NavmeshActorComponent::Stop()
{
    m_hasTarget = false;
    NavigationManager::GetInstance()->ResetTarget(m_agentId);
}

void NavmeshActorComponent::SetMaxSpeed(float speed)
{
    m_agentParams.maxSpeed = std::max(speed, 0.0f);
    m_agentParams.maxAcceleration = std::max(m_agentParams.maxSpeed * 4.0f, 1.0f);
    NavigationManager::GetInstance()->UpdateAgentParameters(m_agentId, m_agentParams);
}

Math::Vector3 NavmeshActorComponent::GetVelocity() const
{
    return m_velocity;
}

float NavmeshActorComponent::GetDistanceToTarget() const
{
    if (!m_hasTarget)
    {
        return 0.0f;
    }
    Math::Vector3 toTarget = m_target - Math::Vector3(m_owner->GetWorldMatrix().GetPosition());
    toTarget.y = 0.0f;
    return toTarget.Length();
}

void NavmeshActorComponent::SetLookTarget(const Math::Vector3& target)
{
    m_lookTarget = target;
    m_hasLookTarget = true;
}

void NavmeshActorComponent::ClearLookTarget()
{
    m_hasLookTarget = false;
}

void NavmeshActorComponent::SetEnabled(bool enabled)
{
    if (enabled == m_enabled)
    {
        return;
    }
    m_enabled = enabled;
    if (!enabled)
    {
        m_hasTarget = false;
        if (m_agentId != -1)
        {
            NavigationManager::GetInstance()->RemoveAgent(m_agentId);
            m_agentId = -1;
        }
    }
    else if (m_agentId == -1)
    {
        CreateAgent();
    }
}

dtCrowdAgentParams NavmeshActorComponent::GetAgentParams() const
{
    return m_agentParams;
}

void NavmeshActorComponent::CreateAgent()
{
    m_agentId = NavigationManager::GetInstance()->CreateAgent(m_owner, m_agentParams);
}

