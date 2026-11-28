#include "NavMeshBoundsComponent.h"
#include "GameObject.h"
#include "iRender.h"
#include "IOManager.h"
#include <algorithm>
#ifdef EDITOR
#include "Editor.h"
#endif

NavMeshBoundsComponent::NavMeshBoundsComponent(GameObject* owner)
    : Component(owner)
{
}

NavMeshBoundsComponent::NavMeshBoundsComponent(GameObject* owner, NavMeshBoundsComponent* other)
    : Component(owner)
    , m_size(other->m_size)
    , m_settings(other->m_settings)
{
}

void NavMeshBoundsComponent::SetSize(const Math::Vector3& size)
{
    m_size = Math::Vector3(std::max(size.x, 0.5f), std::max(size.y, 0.5f), std::max(size.z, 0.5f));
}

void NavMeshBoundsComponent::GetWorldBounds(Math::Vector3& min, Math::Vector3& max)
{
    const Math::Vector3 center = m_owner->GetWorldMatrix().GetPosition();
    const Math::Vector3 half = m_size * 0.5f;
    min = center - half;
    max = center + half;
}

void NavMeshBoundsComponent::ClampSettings()
{
    m_settings.CellSize = std::clamp(m_settings.CellSize, 0.05f, 2.0f);
    m_settings.CellHeight = std::clamp(m_settings.CellHeight, 0.05f, 2.0f);
    m_settings.AgentHeight = std::clamp(m_settings.AgentHeight, 0.1f, 20.0f);
    m_settings.AgentRadius = std::clamp(m_settings.AgentRadius, 0.0f, 10.0f);
    m_settings.AgentMaxClimb = std::clamp(m_settings.AgentMaxClimb, 0.0f, 10.0f);
    m_settings.AgentMaxSlope = std::clamp(m_settings.AgentMaxSlope, 0.0f, 89.0f);
    m_settings.RegionMinSize = std::clamp(m_settings.RegionMinSize, 0.0f, 150.0f);
    m_settings.RegionMergeSize = std::clamp(m_settings.RegionMergeSize, 0.0f, 150.0f);
}

Json::Object NavMeshBoundsComponent::SaveComponent()
{
    Json::Object object;
    object.emplace("Size", Json::Array{ m_size.x, m_size.y, m_size.z });
    object.emplace("CellSize", m_settings.CellSize);
    object.emplace("CellHeight", m_settings.CellHeight);
    object.emplace("AgentHeight", m_settings.AgentHeight);
    object.emplace("AgentRadius", m_settings.AgentRadius);
    object.emplace("AgentMaxClimb", m_settings.AgentMaxClimb);
    object.emplace("AgentMaxSlope", m_settings.AgentMaxSlope);
    object.emplace("RegionMinSize", m_settings.RegionMinSize);
    object.emplace("RegionMergeSize", m_settings.RegionMergeSize);
    return object;
}

void NavMeshBoundsComponent::LoadComponent(const rapidjson::Value& object)
{
    if (object.HasMember("Size") && object["Size"].IsArray() && object["Size"].Size() == 3)
    {
        const rapidjson::Value& size = object["Size"];
        if (size[0].IsNumber() && size[1].IsNumber() && size[2].IsNumber())
        {
            SetSize(Math::Vector3(size[0].GetFloat(), size[1].GetFloat(), size[2].GetFloat()));
        }
    }
    const auto readFloat = [&](const char* name, float& value)
    {
        if (object.HasMember(name) && object[name].IsNumber())
        {
            value = object[name].GetFloat();
        }
    };
    readFloat("CellSize", m_settings.CellSize);
    readFloat("CellHeight", m_settings.CellHeight);
    readFloat("AgentHeight", m_settings.AgentHeight);
    readFloat("AgentRadius", m_settings.AgentRadius);
    readFloat("AgentMaxClimb", m_settings.AgentMaxClimb);
    readFloat("AgentMaxSlope", m_settings.AgentMaxSlope);
    readFloat("RegionMinSize", m_settings.RegionMinSize);
    readFloat("RegionMergeSize", m_settings.RegionMergeSize);
    ClampSettings();
}

#ifdef EDITOR
void NavMeshBoundsComponent::ComponentEditor()
{
    Math::Vector3 size = m_size;
    if (ImGui::DragFloat3("Size", &size.x, 0.1f, 0.5f, 5000.0f))
    {
        SetSize(size);
    }
    ImGui::SetItemTooltip("The box the navmesh is baked in, centered on the object (axis aligned, rotation and scale are ignored).\n"
        "Static meshes and brushes with collision inside it are walkable ground or obstacles");

    bool changed = false;
    ImGui::SeparatorText("Agent");
    changed |= ImGui::DragFloat("Radius", &m_settings.AgentRadius, 0.01f, 0.0f, 10.0f, "%.2f m");
    ImGui::SetItemTooltip("How far the navmesh stays away from walls and obstacles");
    changed |= ImGui::DragFloat("Height", &m_settings.AgentHeight, 0.01f, 0.1f, 20.0f, "%.2f m");
    ImGui::SetItemTooltip("Places with less headroom are left out");
    changed |= ImGui::DragFloat("Max Climb", &m_settings.AgentMaxClimb, 0.01f, 0.0f, 10.0f, "%.2f m");
    ImGui::SetItemTooltip("Highest step an agent walks up");
    changed |= ImGui::DragFloat("Max Slope", &m_settings.AgentMaxSlope, 0.5f, 0.0f, 89.0f, "%.0f deg");
    ImGui::SeparatorText("Detail");
    changed |= ImGui::DragFloat("Cell Size", &m_settings.CellSize, 0.005f, 0.05f, 2.0f, "%.3f m");
    ImGui::SetItemTooltip("Horizontal voxel size. Smaller follows the geometry more closely but bakes slower, a single navmesh\n"
        "holds at most 65535 vertices, so large levels need larger cells or smaller bounds");
    changed |= ImGui::DragFloat("Cell Height", &m_settings.CellHeight, 0.005f, 0.05f, 2.0f, "%.3f m");
    changed |= ImGui::DragFloat("Min Region Size", &m_settings.RegionMinSize, 0.5f, 0.0f, 150.0f, "%.0f cells");
    ImGui::SetItemTooltip("Islands smaller than this (in cells across) are removed, e.g. tops of tables and crates");
    changed |= ImGui::DragFloat("Merge Region Size", &m_settings.RegionMergeSize, 0.5f, 0.0f, 150.0f, "%.0f cells");
    if (changed)
    {
        ClampSettings();
    }

    ImGui::Separator();
    NavigationManager* navigation = NavigationManager::GetInstance();
    const bool playing = Editor::GetInstance()->IsStarted();
    ImGui::BeginDisabled(playing);
    if (ImGui::Button("Bake Navmesh"))
    {
        if (!navigation->Bake())
        {
            Logger::Warning("Navmesh bake failed, see the log above");
        }
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Bakes the navmesh from the static geometry in the box and saves it to Scenes/%s.navmesh.\n"
        "It is loaded with the scene, bake again after the level or these settings changed", IOManager::CurrentSceneName.c_str());
    ImGui::SameLine();
    bool show = navigation->IsDebugRendering();
    if (ImGui::Checkbox("Show Navmesh", &show))
    {
        navigation->EnableDebugRender(show);
    }

    if (navigation->HasNavMesh())
    {
        ImGui::TextDisabled("%d polygons", navigation->GetPolygonCount());
        ImGui::SameLine();
        if (navigation->IsUpToDate())
        {
            ImGui::TextDisabled("(no changes found)");
        }
        else
        {
            ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Out of date, bake again");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(playing);
        if (ImGui::SmallButton("Check"))
        {
            navigation->CheckUpToDate();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Compares the scene's static geometry and these settings with the ones the navmesh was baked from.\nAlso done when the game starts");
    }
    else
    {
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Not baked");
    }
}

void NavMeshBoundsComponent::DrawGizmos(bool selected)
{
    if (!selected)
    {
        return;
    }
    const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
    const Math::Vector4 color(0.35f, 0.85f, 0.7f, 1.0f);
    const Math::Vector3 x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    Render::DrawWireBox(position, x, y, z, m_size * 0.5f, color);
    Render::DrawWireBox(position, x, y, z, m_size * 0.5f, Math::Vector4(color.x, color.y, color.z, 0.45f), true);
    // The baked result while the box is selected (the View menu's Navmesh render draws it all the time)
    if (!NavigationManager::GetInstance()->IsDebugRendering())
    {
        NavigationManager::GetInstance()->DrawNavMesh();
    }
}
#endif
