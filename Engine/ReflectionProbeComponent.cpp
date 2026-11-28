#include "ReflectionProbeComponent.h"
#include "GameObject.h"
#include "iRender.h"
#include "RenderManager.h"
#include "iPhysics.h"
#include "Logger.h"
#include <algorithm>
#include <array>
#ifdef EDITOR
#include "Editor.h"
#endif

ReflectionProbeComponent::ReflectionProbeComponent(GameObject* owner)
    : Component(owner)
{
    m_probe.Extents = Math::Vector3(4.0f, 2.0f, 4.0f);
}

ReflectionProbeComponent::ReflectionProbeComponent(GameObject* owner, ReflectionProbeComponent* other)
    : Component(owner)
{
    SetProbe(other->m_probe);
}

void ReflectionProbeComponent::SetProbe(const ReflectionProbe& probe)
{
    m_probe.InfluenceShape = probe.InfluenceShape;
    m_probe.Extents = probe.Extents;
    m_probe.BoxOffset = probe.BoxOffset;
    m_probe.Radius = probe.Radius;
    m_probe.BlendDistance = probe.BlendDistance;
    m_probe.Intensity = probe.Intensity;
    m_probe.Parallax = probe.Parallax;
    m_probe.Priority = probe.Priority;
    m_probe.AutoPlaced = probe.AutoPlaced;
}

void ReflectionProbeComponent::Render()
{
    m_probe.Position = m_owner->GetWorldMatrix().GetPosition();
    RenderManager::GetInstance()->GetReflectionProbeManager()->SubmitProbe(&m_probe);
}

void ReflectionProbeComponent::SetSize(const Math::Vector3& size)
{
    m_probe.Extents = Math::Vector3(std::max(size.x, 0.1f), std::max(size.y, 0.1f), std::max(size.z, 0.1f)) * 0.5f;
}

Json::Object ReflectionProbeComponent::SaveComponent()
{
    Json::Object object;
    const Math::Vector3 size = GetSize();
    object.emplace("Size", Json::Array{ size.x, size.y, size.z });
    object.emplace("BoxOffset", Json::Array{ m_probe.BoxOffset.x, m_probe.BoxOffset.y, m_probe.BoxOffset.z });
    object.emplace("BlendDistance", m_probe.BlendDistance);
    object.emplace("Intensity", m_probe.Intensity);
    object.emplace("Shape", std::string(m_probe.InfluenceShape == ReflectionProbe::Shape::Sphere ? "Sphere" : "Box"));
    object.emplace("Radius", m_probe.Radius);
    object.emplace("Parallax", m_probe.Parallax);
    object.emplace("Priority", m_probe.Priority);
    object.emplace("AutoPlaced", m_probe.AutoPlaced);
    return object;
}

void ReflectionProbeComponent::LoadComponent(const rapidjson::Value& object)
{
    if (object.HasMember("Size") && object["Size"].IsArray() && object["Size"].Size() == 3)
    {
        const rapidjson::Value& size = object["Size"];
        SetSize(Math::Vector3(size[0].GetFloat(), size[1].GetFloat(), size[2].GetFloat()));
    }
    if (object.HasMember("BoxOffset") && object["BoxOffset"].IsArray() && object["BoxOffset"].Size() == 3)
    {
        const rapidjson::Value& offset = object["BoxOffset"];
        m_probe.BoxOffset = Math::Vector3(offset[0].GetFloat(), offset[1].GetFloat(), offset[2].GetFloat());
    }
    if (object.HasMember("BlendDistance") && object["BlendDistance"].IsNumber())
    {
        m_probe.BlendDistance = std::max(object["BlendDistance"].GetFloat(), 0.0f);
    }
    if (object.HasMember("Intensity") && object["Intensity"].IsNumber())
    {
        m_probe.Intensity = std::max(object["Intensity"].GetFloat(), 0.0f);
    }
    if (object.HasMember("Shape") && object["Shape"].IsString())
    {
        m_probe.InfluenceShape = std::string(object["Shape"].GetString()) == "Sphere" ? ReflectionProbe::Shape::Sphere : ReflectionProbe::Shape::Box;
    }
    if (object.HasMember("Radius") && object["Radius"].IsNumber())
    {
        m_probe.Radius = std::max(object["Radius"].GetFloat(), 0.1f);
    }
    if (object.HasMember("Parallax") && object["Parallax"].IsBool())
    {
        m_probe.Parallax = object["Parallax"].GetBool();
    }
    if (object.HasMember("Priority") && object["Priority"].IsInt())
    {
        m_probe.Priority = object["Priority"].GetInt();
    }
    if (object.HasMember("AutoPlaced") && object["AutoPlaced"].IsBool())
    {
        m_probe.AutoPlaced = object["AutoPlaced"].GetBool();
    }
}

bool ReflectionProbeComponent::AutoFit()
{
    const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
    const Math::Vector3 axes[3] = { {1, 0, 0}, {0, 1, 0}, {0, 0, 1} };
    constexpr float MaxDistance = 100.0f;
    float distances[3][2] = {};
    bool anyHit = false;
    for (int axis = 0; axis < 3; axis++)
    {
        const Math::Vector3 u = axes[(axis + 1) % 3];
        const Math::Vector3 v = axes[(axis + 2) % 3];
        for (int side = 0; side < 2; side++)
        {
            const Math::Vector3 direction = axes[axis] * (side == 0 ? 1.0f : -1.0f);
            // Several parallel rays, the median ignores a doorway or a prop that one of them happens to hit
            std::array<float, 5> hits;
            const Math::Vector3 offsets[5] = { {0, 0, 0}, u * 0.4f, u * -0.4f, v * 0.4f, v * -0.4f };
            for (int i = 0; i < 5; i++)
            {
                const Physics::RaycastHit hit = Physics::RaycastIgnore(position + offsets[i], direction, MaxDistance, m_owner);
                hits[i] = hit.hasHit ? hit.distance : MaxDistance;
                anyHit |= hit.hasHit;
            }
            std::sort(hits.begin(), hits.end());
            distances[axis][side] = std::min(hits[2], 50.0f);
        }
    }
    if (!anyHit)
    {
        return false;
    }
    m_probe.Extents = Math::Vector3((distances[0][0] + distances[0][1]) * 0.5f, (distances[1][0] + distances[1][1]) * 0.5f, (distances[2][0] + distances[2][1]) * 0.5f);
    m_probe.BoxOffset = Math::Vector3((distances[0][0] - distances[0][1]) * 0.5f, (distances[1][0] - distances[1][1]) * 0.5f, (distances[2][0] - distances[2][1]) * 0.5f);
    return true;
}

#ifdef EDITOR
void ReflectionProbeComponent::ComponentEditor()
{
    if (m_probe.AutoPlaced)
    {
        ImGui::TextDisabled("Placed by Tools > Place Reflection Probes, placing again replaces it");
        if (ImGui::Button("Keep When Placing Again"))
        {
            m_probe.AutoPlaced = false;
        }
    }
    int shape = static_cast<int>(m_probe.InfluenceShape);
    if (ImGui::Combo("Shape", &shape, "Box\0Sphere\0"))
    {
        m_probe.InfluenceShape = static_cast<ReflectionProbe::Shape>(shape);
    }
    ImGui::SetItemTooltip("Box for rooms and corridors (match their walls), sphere for open areas and around objects");
    if (m_probe.InfluenceShape == ReflectionProbe::Shape::Box)
    {
        Math::Vector3 size = GetSize();
        if (ImGui::DragFloat3("Size", &size.x, 0.05f, 0.1f, 1000.0f))
        {
            SetSize(size);
        }
        ImGui::SetItemTooltip("The box this probe reflects, around the capture point. Make it match the inside of the room");
    }
    else
    {
        if (ImGui::DragFloat("Radius", &m_probe.Radius, 0.05f, 0.1f, 1000.0f))
        {
            m_probe.Radius = std::max(m_probe.Radius, 0.1f);
        }
    }
    ImGui::DragFloat3("Offset", &m_probe.BoxOffset.x, 0.05f, -1000.0f, 1000.0f);
    ImGui::SetItemTooltip("Moves the shape away from the capture point, for rooms where the probe isn't in the middle");
    if (m_probe.InfluenceShape == ReflectionProbe::Shape::Box && ImGui::Button("Auto Fit"))
    {
        if (!AutoFit())
        {
            Logger::Warning("Reflection probe auto fit found no walls around {}", m_owner->GetName());
        }
    }
    ImGui::SetItemTooltip("Fits the box to the walls, floor and ceiling around the probe. Put the probe somewhere in the open part of the room first");
    ImGui::Checkbox("Parallax Correction", &m_probe.Parallax);
    ImGui::SetItemTooltip("Reflections are projected onto the shape, so they stay on the walls as the camera moves.\n"
        "Needs a shape that matches the walls. Turn it off for open areas, the capture is then used like a sky");
    ImGui::DragInt("Priority", &m_probe.Priority, 0.1f, -100, 100);
    ImGui::SetItemTooltip("Where probes overlap the higher priority wins, then the smaller probe");
    ImGui::DragFloat("Blend Distance", &m_probe.BlendDistance, 0.01f, 0.0f, 10.0f);
    ImGui::SetItemTooltip("The probe fades out over this distance outside the box, e.g. through a doorway.\nKeep it below the wall thickness, or the outside of the walls is lit like the room");
    ImGui::DragFloat("Intensity", &m_probe.Intensity, 0.01f, 0.0f, 10.0f);

    // Moving a probe rebakes it by itself, lights don't, so changed lighting needs this
    if (ImGui::Button("Bake All Probes"))
    {
        RequestBake();
    }
    ImGui::SetItemTooltip("Captures every probe again. Needed after lights were moved, added or changed");
}

void ReflectionProbeComponent::DrawGizmos(bool selected)
{
    if (!selected)
    {
        return;
    }

    const Math::Vector3 capturePosition = m_owner->GetWorldMatrix().GetPosition();
    const Math::Vector3 position = capturePosition + m_probe.BoxOffset;
    const Math::Vector4 color(0.45f, 0.8f, 1.0f, selected ? 1.0f : 0.35f);
    const Math::Vector3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    if (m_probe.InfluenceShape == ReflectionProbe::Shape::Sphere)
    {
        Render::DrawWireSphere(position, m_probe.Radius, color);
        if (selected)
        {
            Render::DrawWireSphere(capturePosition, 0.25f, color);
            if (m_probe.BlendDistance > 0.0f)
            {
                Render::DrawWireSphere(position, m_probe.Radius + m_probe.BlendDistance, Math::Vector4(color.x, color.y, color.z, 0.3f));
            }
        }
        return;
    }
    // The box usually matches a room, so its edges are inside walls, floors and ceilings. A faint copy drawn on top
    // keeps the border visible through them, the depth tested one stays bright where nothing is in front
    Render::DrawWireBox(position, x, y, z, m_probe.Extents, color);
    Render::DrawWireBox(position, x, y, z, m_probe.Extents, Math::Vector4(color.x, color.y, color.z, color.w * 0.45f), true);
    if (selected)
    {
        Render::DrawWireSphere(capturePosition, 0.25f, color);
        // Where the probe has faded out
        const float blend = m_probe.BlendDistance;
        if (blend > 0.0f)
        {
            Render::DrawWireBox(position, x, y, z, m_probe.Extents + Math::Vector3(blend, blend, blend), Math::Vector4(color.x, color.y, color.z, 0.3f));
            Render::DrawWireBox(position, x, y, z, m_probe.Extents + Math::Vector3(blend, blend, blend), Math::Vector4(color.x, color.y, color.z, 0.15f), true);
        }
    }
}
#endif
