#include "GIVolumeComponent.h"
#include "GameObject.h"
#include "iRender.h"
#include "RenderManager.h"
#include "IOManager.h"
#ifdef EDITOR
#include "Editor.h"
#endif

GIVolumeComponent::GIVolumeComponent(GameObject* owner)
    : Component(owner)
{
    m_volume.Extents = Math::Vector3(10.0f, 4.0f, 10.0f);
}

GIVolumeComponent::GIVolumeComponent(GameObject* owner, GIVolumeComponent* other)
    : Component(owner)
{
    m_volume.Extents = other->m_volume.Extents;
    m_volume.Spacing = other->m_volume.Spacing;
    m_volume.DetailDistance = other->m_volume.DetailDistance;
    m_volume.Intensity = other->m_volume.Intensity;
    m_volume.RaysPerProbe = other->m_volume.RaysPerProbe;
}

void GIVolumeComponent::Render()
{
    m_volume.Position = m_owner->GetWorldMatrix().GetPosition();
    RenderManager::GetInstance()->GetIrradianceVolumeManager()->SubmitVolume(&m_volume);
}

void GIVolumeComponent::SetSize(const Math::Vector3& size)
{
    m_volume.Extents = Math::Vector3(std::max(size.x, 0.5f), std::max(size.y, 0.5f), std::max(size.z, 0.5f)) * 0.5f;
}

void GIVolumeComponent::SetSpacing(float spacing)
{
    m_volume.Spacing = std::clamp(spacing, 0.25f, 20.0f);
}

void GIVolumeComponent::SetDetailDistance(float distance)
{
    m_volume.DetailDistance = std::clamp(distance, 0.0f, 50.0f);
}

void GIVolumeComponent::SetRaysPerProbe(int rays)
{
    m_volume.RaysPerProbe = static_cast<int>(IrradianceVolumeManager::ClampRaysPerProbe(rays));
}

Json::Object GIVolumeComponent::SaveComponent()
{
    Json::Object object;
    const Math::Vector3 size = GetSize();
    object.emplace("Size", Json::Array{ size.x, size.y, size.z });
    object.emplace("Spacing", m_volume.Spacing);
    object.emplace("DetailDistance", m_volume.DetailDistance);
    object.emplace("Intensity", m_volume.Intensity);
    object.emplace("RaysPerProbe", m_volume.RaysPerProbe);
    return object;
}

void GIVolumeComponent::LoadComponent(const rapidjson::Value& object)
{
    if (object.HasMember("Size") && object["Size"].IsArray() && object["Size"].Size() == 3)
    {
        const rapidjson::Value& size = object["Size"];
        SetSize(Math::Vector3(size[0].GetFloat(), size[1].GetFloat(), size[2].GetFloat()));
    }
    if (object.HasMember("Spacing") && object["Spacing"].IsNumber())
    {
        SetSpacing(object["Spacing"].GetFloat());
    }
    if (object.HasMember("DetailDistance") && object["DetailDistance"].IsNumber())
    {
        SetDetailDistance(object["DetailDistance"].GetFloat());
    }
    if (object.HasMember("Intensity") && object["Intensity"].IsNumber())
    {
        m_volume.Intensity = std::max(object["Intensity"].GetFloat(), 0.0f);
    }
    if (object.HasMember("RaysPerProbe") && object["RaysPerProbe"].IsInt())
    {
        SetRaysPerProbe(object["RaysPerProbe"].GetInt());
    }
}

#ifdef EDITOR
void GIVolumeComponent::ComponentEditor()
{
    Math::Vector3 size = GetSize();
    if (ImGui::DragFloat3("Size", &size.x, 0.1f, 0.5f, 2000.0f))
    {
        SetSize(size);
    }
    ImGui::SetItemTooltip("The box that gets bounced light, centered on the object. Cover the playable space, outside it the sky lights the scene");
    float spacing = m_volume.Spacing;
    if (ImGui::DragFloat("Probe Spacing", &spacing, 0.05f, 0.25f, 20.0f, "%.2f m"))
    {
        SetSpacing(spacing);
    }
    ImGui::SetItemTooltip("Distance between probes near geometry. Smaller is more detailed but takes longer to bake. Walls thinner\n"
        "than about an eighth of the spacing can let light through. At most %d probes", IrradianceVolumeManager::MaxProbes);
    float detail = m_volume.DetailDistance;
    if (ImGui::DragFloat("Detail Distance", &detail, 0.05f, 0.0f, 50.0f, "%.2f m"))
    {
        SetDetailDistance(detail);
    }
    ImGui::SetItemTooltip("How far from walls, floors and objects the probes keep the full spacing. Further away (open air, inside\n"
        "solid ground) they are 2, 4, 8 and 16 times further apart, light changes slowly there. Raise it where\n"
        "characters move high above the ground (jumps, flying), lower it to bake large levels faster");
    ImGui::DragFloat("Intensity", &m_volume.Intensity, 0.01f, 0.0f, 10.0f);
    int rays = m_volume.RaysPerProbe;
    if (ImGui::SliderInt("Rays Per Probe", &rays, IrradianceVolumeManager::MinRaysPerProbe, IrradianceVolumeManager::MaxRaysPerProbe))
    {
        SetRaysPerProbe(rays);
    }
    ImGui::SetItemTooltip("Rays traced from every probe, in steps of 256. More gives smoother light and catches small bright\n"
        "spots (a lamp seen through a gap), but the bake takes about that much longer. Changing it bakes again");

    const IrradianceVolumeManager* manager = RenderManager::GetInstance()->GetIrradianceVolumeManager();
    const Math::Vector3 counts(std::ceil(size.x / spacing) + 1.0f, std::ceil(size.y / spacing) + 1.0f, std::ceil(size.z / spacing) + 1.0f);
    if (manager->GetProbeCount() > 0)
    {
        ImGui::TextDisabled("%d probes (a full grid would be %.0f)", manager->GetProbeCount(), counts.x * counts.y * counts.z);
    }
    else
    {
        ImGui::TextDisabled("At most %.0f probes", counts.x * counts.y * counts.z);
    }
    if (manager->GetProbeCount() > 0 && manager->GetInsideCount() > 0)
    {
        ImGui::SameLine();
        ImGui::TextDisabled("(%d in geometry)", manager->GetInsideCount());
    }
    if (manager->IsBaking())
    {
        ImGui::ProgressBar(manager->GetBakeProgress(), ImVec2(-1.0f, 0.0f), "Baking");
    }
    // Moving or resizing the box rebakes by itself, lights don't
    if (ImGui::Button("Bake Lighting"))
    {
        m_volume.BakeRequested = true;
    }
    ImGui::SetItemTooltip("Bakes the volume and then every reflection probe again. Needed after lights or geometry changed.\nThe result is saved to Scenes/%s.gi and loaded with the scene while the box, spacing and rays stay the same", IOManager::CurrentSceneName.c_str());

    ImGui::Checkbox("Show Probes", &m_showProbes);
    ImGui::SetItemTooltip("Every probe near the camera as a star, each arm has the light arriving from that direction.\n"
        "Grey lines show how far a probe was moved away from geometry. Red crosses are probes stuck in\n"
        "geometry, they are not used");
    if (m_showProbes)
    {
        ImGui::Indent();
        ImGui::Checkbox("Show Unused", &m_showUnusedProbes);
        ImGui::DragFloat("Display Distance", &m_probeDisplayDistance, 0.5f, 1.0f, 500.0f, "%.0f m");
        ImGui::Unindent();
    }
}

void GIVolumeComponent::DrawGizmos(bool selected)
{
    if (!selected)
    {
        return;
    }
    const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
    const Math::Vector4 color(1.0f, 0.75f, 0.3f, selected ? 1.0f : 0.35f);
    const Math::Vector3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    Render::DrawWireBox(position, x, y, z, m_volume.Extents, color);
    Render::DrawWireBox(position, x, y, z, m_volume.Extents, Math::Vector4(color.x, color.y, color.z, color.w * 0.45f), true);
    if (m_showProbes)
    {
        DrawProbes();
    }
}

void GIVolumeComponent::DrawProbes()
{
    IrradianceVolumeManager* manager = RenderManager::GetInstance()->GetIrradianceVolumeManager();
    manager->RequestDebugProbes();
    const Math::Vector3 camera = Render::GetCameraPosition();
    const float maxDistanceSquared = m_probeDisplayDistance * m_probeDisplayDistance;
    const float arm = std::min(manager->GetSpacing() * 0.15f, 0.3f);
    const Math::Vector3 axes[6] = { {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1} };
    // What a white surface facing that way would look like, roughly tonemapped
    const auto display = [&](const Math::Vector3& irradiance)
    {
        const Math::Vector3 c = irradiance * m_volume.Intensity;
        return Math::Vector4(std::pow(c.x / (1.0f + c.x), 1.0f / 2.2f), std::pow(c.y / (1.0f + c.y), 1.0f / 2.2f), std::pow(c.z / (1.0f + c.z), 1.0f / 2.2f), 1.0f);
    };
    for (const IrradianceVolumeManager::DebugProbe& probe : manager->GetDebugProbes())
    {
        if ((probe.Position - camera).LengthSquared() > maxDistanceSquared)
        {
            continue;
        }
        switch (probe.State)
        {
        case IrradianceVolumeManager::ProbeState::Used:
        case IrradianceVolumeManager::ProbeState::NotBaked:
            for (int side = 0; side < 6; side++)
            {
                const Math::Vector4 color = probe.State == IrradianceVolumeManager::ProbeState::Used ? display(probe.Irradiance[side]) : Math::Vector4(0.5f, 0.5f, 0.5f, 0.6f);
                Render::DrawLine(probe.Position, probe.Position + axes[side] * arm, color);
            }
            if ((probe.Position - probe.GridPosition).LengthSquared() > 0.0001f)
            {
                Render::DrawLine(probe.GridPosition, probe.Position, Math::Vector4(0.6f, 0.6f, 0.6f, 0.5f));
            }
            break;
        case IrradianceVolumeManager::ProbeState::Inside:
            if (m_showUnusedProbes)
            {
                const Math::Vector4 color(1.0f, 0.2f, 0.2f, 0.8f);
                const float size = arm * 0.5f;
                Render::DrawLine(probe.Position - Math::Vector3(size, size, size), probe.Position + Math::Vector3(size, size, size), color);
                Render::DrawLine(probe.Position - Math::Vector3(size, -size, size), probe.Position + Math::Vector3(size, -size, size), color);
            }
            break;
        }
    }
}
#endif
