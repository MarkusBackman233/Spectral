#include "TerrainEditor.h"
#include <climits>
#include <cfloat>
#include <src/IMGUI/imgui.h>
#include "EditorUtils.h"
#include "Editor.h"
#include "UndoTerrain.h"
#include "UndoComponent.h"
#include "Thumbnail.h"
#include <GameObject.h>
#include <TimeManager.h>
#include <iRender.h>
#include <MathFunctions.h>
#include <Model.h>
#include <DefaultMaterial.h>
#include <TerrainTools.h>
#include <TerrainRenderer.h>
#include <Json.h>
#include <Logger.h>
#include <algorithm>
#include <cmath>

#define ICON_FA_MOUNTAIN "\xef\x9b\xbc"
#define ICON_FA_PAINTBRUSH "\xef\x87\xbc"
#define ICON_FA_CIRCLE_NOTCH "\xef\x87\x8e"
#define ICON_FA_SEEDLING "\xef\x93\x98"
#define ICON_FA_TREE "\xef\x86\xbb"
#ifndef ICON_FA_TABLE_CELLS
#define ICON_FA_TABLE_CELLS "\xef\x80\x8a"
#endif
#define ICON_FA_WAND_MAGIC_SPARKLES "\xee\x8b\x8a"
#define ICON_FA_GEAR "\xef\x80\x93"
#define ICON_FA_XMARK "\xef\x80\x8d"
#define ICON_FA_TRASH "\xef\x87\xb8"
#define ICON_FA_EYE "\xef\x81\xae"

namespace
{
    const char* ToolNames[] = { "Sculpt", "Paint", "Holes", "Grass", "Details", "Segments", "Generate", "Settings" };
    const char* ToolIcons[] = { ICON_FA_MOUNTAIN, ICON_FA_PAINTBRUSH, ICON_FA_CIRCLE_NOTCH, ICON_FA_SEEDLING, ICON_FA_TREE, ICON_FA_TABLE_CELLS, ICON_FA_WAND_MAGIC_SPARKLES, ICON_FA_GEAR };
    const char* ToolHelp[] =
    {
        "Shape the ground. Ctrl lowers, Shift smooths",
        "Paint material layers. Ctrl erases the layer",
        "Cut holes for caves and tunnels. Ctrl fills them",
        "Paint where grass grows. Ctrl removes it",
        "Scatter meshes (rocks, bushes, trees). Ctrl erases",
        "Grow the terrain: click a + square at its edge. Ctrl + click removes a square",
        "Whole terrain: generate, erode, auto paint, smooth",
        "Terrain settings and its shader",
    };
    const char* SculptNames[] = { "Raise / Lower", "Smooth", "Flatten", "Set Height", "Noise", "Terrace", "Erode", "Ramp" };
    const char* SculptHelp[] =
    {
        "Raises the ground, Ctrl lowers it, Shift smooths",
        "Evens out bumps",
        "Levels the ground to the height where the stroke started",
        "Levels the ground to a set height. Shift + click picks the height",
        "Adds rough bumps, Ctrl the opposite",
        "Cuts the slopes into steps",
        "Water erosion: gullies on slopes, sediment in valleys",
        "Drag from the start to the end of a ramp",
    };

    TerrainTools::NoiseSettings s_noise;
    TerrainTools::ErosionSettings s_erosion;
    int s_smoothPasses = 2;
    float s_flattenHeight = 0.0f;

    float Hash(int x, int z)
    {
        uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(z) * 668265263u;
        h = (h ^ (h >> 13)) * 1274126177u;
        return ((h ^ (h >> 16)) & 0xFFFFFF) / static_cast<float>(0xFFFFFF);
    }

    // Value noise fBm, -1..1
    float BrushNoise(float x, float z)
    {
        float sum = 0.0f;
        float amplitude = 0.5f;
        float total = 0.0f;
        for (int octave = 0; octave < 4; octave++)
        {
            const int xi = static_cast<int>(std::floor(x));
            const int zi = static_cast<int>(std::floor(z));
            float fx = x - xi;
            float fz = z - zi;
            fx = fx * fx * (3.0f - 2.0f * fx);
            fz = fz * fz * (3.0f - 2.0f * fz);
            const float a = Hash(xi, zi), b = Hash(xi + 1, zi), c = Hash(xi, zi + 1), d = Hash(xi + 1, zi + 1);
            sum += ((a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz) * amplitude;
            total += amplitude;
            amplitude *= 0.5f;
            x = x * 2.03f + 13.1f;
            z = z * 2.03f + 7.7f;
        }
        return (sum / total) * 2.0f - 1.0f;
    }

    long long GridKey(int x, int z)
    {
        return (static_cast<long long>(x) << 32) ^ static_cast<unsigned int>(z);
    }

    // Upright (up = normal) rotation matrix, rows are the rotated axes
    Math::Matrix AlignMatrix(const Math::Vector3& normal)
    {
        Math::Vector3 right = normal.Cross(Math::Vector3(0.0f, 0.0f, 1.0f));
        if (right.LengthSquared() < 1e-6f)
        {
            right = Math::Vector3(1.0f, 0.0f, 0.0f);
        }
        right.Normalize();
        const Math::Vector3 front = right.Cross(normal).GetNormal();
        Math::Matrix m;
        m.SetLeft(right);
        m.SetUp(normal);
        m.SetFront(front);
        return m;
    }

    void SelectableTile(const char* label, bool selected, const ImVec2& size, bool& clicked)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, selected ? ImVec4(0.90f, 0.55f, 0.12f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Button));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, selected ? ImVec4(1.0f, 0.65f, 0.2f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_ButtonHovered));
        clicked = ImGui::Button(label, size);
        ImGui::PopStyleColor(2);
    }
}

TerrainEditor::TerrainEditor(TerrainComponent* terrainComponent)
    : m_object(terrainComponent->GetOwner())
    , m_random(std::random_device{}())
{
    if (TerrainData* data = terrainComponent->GetData())
    {
        // A brush about a twentieth of the terrain
        m_brush.Radius = std::clamp(data->GetSize() / 40.0f, 2.0f, 50.0f);
        float low, high;
        data->GetHeightRange(low, high);
        m_targetHeight = (low + high) * 0.5f;
        s_flattenHeight = low;
    }
}

TerrainEditor::~TerrainEditor()
{
    TerrainRenderer::GetBrush().Terrain = nullptr;
    TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::None;
    TerrainRenderer::ShowGrid() = false;
}

TerrainComponent* TerrainEditor::GetTerrain() const
{
    // Undo of an inspector change replaces the component, so it is looked up every frame
    auto terrain = m_object ? m_object->GetComponentOfType<TerrainComponent>() : nullptr;
    return terrain.get();
}

bool TerrainEditor::IsBrushTool() const
{
    return m_tool == Tool::Sculpt || m_tool == Tool::Paint || m_tool == Tool::Holes || m_tool == Tool::Grass || m_tool == Tool::Details;
}

float TerrainEditor::Falloff(float normalizedDistance) const
{
    if (normalizedDistance >= 1.0f)
    {
        return 0.0f;
    }
    const float hardness = std::clamp(m_brush.Hardness, 0.0f, 0.99f);
    if (normalizedDistance <= hardness)
    {
        return 1.0f;
    }
    const float t = (normalizedDistance - hardness) / (1.0f - hardness);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

// ======================================================================================================================
// Update

bool TerrainEditor::Update()
{
    bool open = true;
    TerrainComponent* terrain = GetTerrain();
    TerrainRenderer::Brush& overlay = TerrainRenderer::GetBrush();
    overlay.Terrain = nullptr;

    ImGui::SetNextWindowSize(ImVec2(380.0f, 720.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Terrain Editor", &open))
    {
        if (!terrain || !terrain->HasData())
        {
            ImGui::TextWrapped("The terrain has no data yet. Create it in the inspector first.");
            if (ImGui::Button("Close", ImVec2(-1.0f, 0.0f)))
            {
                open = false;
            }
            ImGui::End();
            return open && terrain != nullptr;
        }

        if (m_settingsTerrain != terrain)
        {
            m_settingsEditing = false;
            m_settingsTerrain = terrain;
        }
        BeginSettingsEdit(*terrain);

        TerrainData& data = *terrain->GetData();
        ImGui::Text("%s %s", ICON_FA_MOUNTAIN, m_object->GetName().c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%.0f m, %d cells%s", data.GetSize(), data.Resolution, data.Dirty ? ", unsaved (Ctrl+S)" : "");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x + ImGui::GetCursorPosX() - 24.0f);
        if (ImGui::Button(ICON_FA_XMARK, ImVec2(24.0f, 0.0f)))
        {
            open = false;
        }
        ImGui::SetItemTooltip("Close the terrain editor");

        ToolBar();
        ImGui::TextDisabled("%s", ToolHelp[static_cast<int>(m_tool)]);
        ImGui::Separator();

        switch (m_tool)
        {
        case Tool::Sculpt: SculptPanel(*terrain); break;
        case Tool::Paint: PaintPanel(*terrain); break;
        case Tool::Holes: HolesPanel(*terrain); break;
        case Tool::Grass: GrassPanel(*terrain); break;
        case Tool::Details: DetailsPanel(*terrain); break;
        case Tool::Segments: SegmentsPanel(*terrain); break;
        case Tool::Generate: GeneratePanel(*terrain); break;
        case Tool::Settings:
            terrain->SettingsEditor();
            ImGui::SeparatorText("Shader");
            terrain->ShaderEditor();
            break;
        default: break;
        }

        ImGui::Spacing();
        ViewPanel(*terrain);
        EndSettingsEdit(*terrain);
    }
    ImGui::End();

    if (terrain && terrain->HasData())
    {
        Shortcuts();
        UpdateBrush(*terrain);
        if (m_tool == Tool::Segments)
        {
            UpdateSegments(*terrain);
        }
    }
    if (!open && m_stroking && terrain)
    {
        EndStroke(*terrain);
    }
    return open;
}

void TerrainEditor::ToolBar()
{
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * (static_cast<int>(Tool::Count) - 1)) / static_cast<int>(Tool::Count);
    const ImVec2 size(std::max(width, 40.0f), 46.0f);
    for (int i = 0; i < static_cast<int>(Tool::Count); i++)
    {
        if (i > 0)
        {
            ImGui::SameLine();
        }
        bool clicked = false;
        const std::string label = std::string(ToolIcons[i]) + "\n" + ToolNames[i] + "##tool";
        SelectableTile(label.c_str(), static_cast<int>(m_tool) == i, size, clicked);
        ImGui::SetItemTooltip("%s (%d)\n%s", ToolNames[i], i + 1, ToolHelp[i]);
        if (clicked)
        {
            m_tool = static_cast<Tool>(i);
        }
    }
}

void TerrainEditor::BrushSettings(bool showStrength)
{
    ImGui::SeparatorText("Brush");
    ImGui::DragFloat("Size", &m_brush.Radius, 0.1f, 0.25f, 500.0f, "%.1f m");
    ImGui::SetItemTooltip("Radius. [ and ] change it");
    m_brush.Radius = std::clamp(m_brush.Radius, 0.25f, 500.0f);
    if (showStrength)
    {
        ImGui::SliderFloat("Strength", &m_brush.Strength, 0.01f, 1.0f);
        ImGui::SetItemTooltip("- and = change it");
    }
    ImGui::SliderFloat("Hardness", &m_brush.Hardness, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Share of the radius at full strength, the rest fades out");
}

void TerrainEditor::Shortcuts()
{
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || !Editor::GetInstance()->HasKeyboardFocus())
    {
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket))
    {
        m_brush.Radius = std::max(m_brush.Radius / 1.15f, 0.25f);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightBracket))
    {
        m_brush.Radius = std::min(m_brush.Radius * 1.15f, 500.0f);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Minus))
    {
        m_brush.Strength = std::max(m_brush.Strength - 0.05f, 0.01f);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Equal))
    {
        m_brush.Strength = std::min(m_brush.Strength + 0.05f, 1.0f);
    }
    // Over the viewport: wheel = size, Shift + wheel = strength, Ctrl + wheel = hardness
    if (io.MouseWheel != 0.0f && Editor::GetInstance()->IsViewportHovered() && IsBrushTool())
    {
        const float notches = io.MouseWheel;
        if (io.KeyShift)
        {
            m_brush.Strength = std::clamp(m_brush.Strength + notches * 0.05f, 0.01f, 1.0f);
        }
        else if (io.KeyCtrl)
        {
            m_brush.Hardness = std::clamp(m_brush.Hardness + notches * 0.05f, 0.0f, 1.0f);
        }
        else
        {
            m_brush.Radius = std::clamp(m_brush.Radius * std::pow(1.12f, notches), 0.25f, 500.0f);
        }
    }
    if (!m_stroking && !io.KeyCtrl && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
    {
        for (int i = 0; i < static_cast<int>(Tool::Count); i++)
        {
            if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_1 + i), false))
            {
                m_tool = static_cast<Tool>(i);
            }
        }
    }
}

void TerrainEditor::ViewPanel(TerrainComponent& terrain)
{
    if (!ImGui::CollapsingHeader(ICON_FA_EYE "  View"))
    {
        return;
    }
    int view = static_cast<int>(TerrainRenderer::GetDebugView());
    const char* views[] = { "Shaded", "Paint Layers", "Slope", "LOD Patches" };
    if (ImGui::Combo("Show", &view, views, IM_ARRAYSIZE(views)))
    {
        TerrainRenderer::GetDebugView() = static_cast<TerrainRenderer::DebugView>(view);
    }
    ImGui::Checkbox("Grid (10 m, 1 m close up)", &TerrainRenderer::ShowGrid());
    ImGui::TextDisabled("%d patches, %d grass blades drawn", TerrainRenderer::GetLastPatchCount(), TerrainRenderer::GetLastGrassBladeCount());
    size_t details = 0;
    for (const auto& [model, poses] : terrain.GetData()->Details)
    {
        details += poses.size();
    }
    ImGui::TextDisabled("%zu painted meshes", details);
    ImGui::TextDisabled("Mouse: left paints, right + WASD moves the camera\nWheel size, Shift+wheel strength, Ctrl+wheel hardness\n[ ] size, - = strength, 1-8 tools, Ctrl+Z undo");
}

// ======================================================================================================================
// Panels

void TerrainEditor::SculptPanel(TerrainComponent& terrain)
{
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 3.0f) / 4.0f;
    for (int i = 0; i < static_cast<int>(SculptMode::Count); i++)
    {
        if (i % 4 != 0)
        {
            ImGui::SameLine();
        }
        bool clicked = false;
        SelectableTile(SculptNames[i], static_cast<int>(m_sculptMode) == i, ImVec2(width, 26.0f), clicked);
        ImGui::SetItemTooltip("%s", SculptHelp[i]);
        if (clicked)
        {
            m_sculptMode = static_cast<SculptMode>(i);
        }
    }
    ImGui::TextDisabled("%s", SculptHelp[static_cast<int>(m_sculptMode)]);
    BrushSettings(m_sculptMode != SculptMode::Ramp);

    switch (m_sculptMode)
    {
    case SculptMode::Flatten:
    case SculptMode::SetHeight:
        if (m_sculptMode == SculptMode::SetHeight)
        {
            ImGui::DragFloat("Height", &m_targetHeight, 0.05f, -10000.0f, 10000.0f, "%.2f m");
            ImGui::SetItemTooltip("Terrain space height. Shift + click on the terrain picks it");
        }
        ImGui::Checkbox("Only Raise", &m_onlyRaise);
        ImGui::SameLine();
        ImGui::Checkbox("Only Lower", &m_onlyLower);
        break;
    case SculptMode::Noise:
        ImGui::DragFloat("Noise Size", &m_noiseScale, 0.1f, 0.5f, 500.0f, "%.1f m");
        break;
    case SculptMode::Terrace:
        ImGui::DragFloat("Step Height", &m_terraceStep, 0.05f, 0.1f, 200.0f, "%.2f m");
        ImGui::SliderFloat("Sharpness", &m_terraceSharpness, 0.0f, 1.0f);
        break;
    case SculptMode::Ramp:
        ImGui::TextWrapped("Drag on the terrain from the bottom to the top of the ramp. Size is its half width, hardness how much of it is flat");
        break;
    default:
        break;
    }
    (void)terrain;
}

void TerrainEditor::PaintPanel(TerrainComponent& terrain)
{
    auto& layers = terrain.GetLayers();
    if (layers.empty())
    {
        layers.emplace_back();
    }
    m_layer = std::clamp(m_layer, 0, static_cast<int>(layers.size()) - 1);
    ImGui::SeparatorText("Layers");
    terrain.LayerPalette(m_layer, 52.0f);
    if (layers.size() < TerrainData::MaxLayers && ImGui::Button("Add Layer"))
    {
        layers.emplace_back();
        m_layer = static_cast<int>(layers.size()) - 1;
    }
    if (layers.size() > 1)
    {
        ImGui::SameLine();
        if (ImGui::Button("Remove Layer"))
        {
            terrain.RemoveLayer(m_layer);
            m_layer = std::max(0, m_layer - 1);
        }
    }
    ImGui::TextDisabled("Drop materials on the layers. The paint is shared out, layers add up to 100%%");

    BrushSettings();
    ImGui::SliderFloat("Target Opacity", &m_paintOpacity, 0.0f, 1.0f);
    ImGui::SetItemTooltip("The weight the brush paints the layer towards");
    ImGui::Checkbox("Rule Brush", &m_ruleBrush);
    ImGui::SetItemTooltip("Paints what the layers' auto paint rules give (height, slope) instead of the selected layer");

    terrain.EditLayer(m_layer);
}

void TerrainEditor::HolesPanel(TerrainComponent& terrain)
{
    BrushSettings(false);
    ImGui::TextWrapped("Holes cut the ground out of the drawing, the collision, the grass and the GI. "
        "Put meshes (a cave entrance, a tunnel) over the opening.");
    const TerrainData& data = *terrain.GetData();
    const size_t holes = std::count_if(data.Holes.begin(), data.Holes.end(), [](uint8_t h) { return h != 0; });
    ImGui::TextDisabled("%zu cells are holes", holes);
    if (holes > 0 && ImGui::Button(ICON_FA_TRASH "  Fill All Holes"))
    {
        RunWholeTerrain(terrain, MapHoles, [](TerrainData& d)
        {
            std::fill(d.Holes.begin(), d.Holes.end(), 0);
            d.HolesChanged({ 0, 0, d.Resolution, d.Resolution });
            d.PhysicsChanged({ 0, 0, d.VertexCount(), d.VertexCount() });
        });
    }
}

void TerrainEditor::GrassPanel(TerrainComponent& terrain)
{
    auto& grassTypes = terrain.GetGrassTypes();
    ImGui::SeparatorText("Grass Types");
    for (int i = 0; i < static_cast<int>(grassTypes.size()); i++)
    {
        ImGui::PushID(i);
        if (i > 0)
        {
            ImGui::SameLine();
        }
        const TerrainGrassType& grass = grassTypes[i];
        const bool selected = m_grassType == i;
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, selected ? 3.0f : 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, selected ? ImVec4(1.0f, 0.65f, 0.15f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Border));
        if (ImGui::ColorButton("##grass", ImVec4(grass.TipColor.x, grass.TipColor.y, grass.TipColor.z, 1.0f), ImGuiColorEditFlags_NoTooltip, ImVec2(52.0f, 52.0f)))
        {
            m_grassType = i;
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("%s", grass.Name.c_str());
        ImGui::PopID();
    }
    if (grassTypes.size() < TerrainData::MaxGrassTypes)
    {
        if (!grassTypes.empty())
        {
            ImGui::SameLine();
        }
        if (ImGui::Button("+##addgrass", ImVec2(52.0f, 52.0f)))
        {
            TerrainGrassType grass;
            grass.Name = "Grass " + std::to_string(grassTypes.size() + 1);
            grassTypes.push_back(grass);
            m_grassType = static_cast<int>(grassTypes.size()) - 1;
        }
        ImGui::SetItemTooltip("Add a grass type (up to 4)");
    }
    if (grassTypes.empty())
    {
        ImGui::TextWrapped("Add a grass type to paint it.");
        return;
    }
    m_grassType = std::clamp(m_grassType, 0, static_cast<int>(grassTypes.size()) - 1);

    BrushSettings();
    ImGui::SliderFloat("Target Density", &m_grassDensity, 0.0f, 1.0f);
    const int type = m_grassType;
    if (ImGui::Button("Fill Terrain"))
    {
        RunWholeTerrain(terrain, MapGrass, [this, type](TerrainData& d)
        {
            const uint32_t value = static_cast<uint32_t>(std::lround(m_grassDensity * 255.0f));
            for (uint32_t& packed : d.Grass)
            {
                packed = (packed & ~(0xFFu << (type * 8))) | (value << (type * 8));
            }
            d.GrassChanged({ 0, 0, d.Resolution, d.Resolution });
        });
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear"))
    {
        RunWholeTerrain(terrain, MapGrass, [type](TerrainData& d)
        {
            for (uint32_t& packed : d.Grass)
            {
                packed &= ~(0xFFu << (type * 8));
            }
            d.GrassChanged({ 0, 0, d.Resolution, d.Resolution });
        });
    }
    ImGui::SameLine();
    if (ImGui::Button("Remove Type"))
    {
        terrain.RemoveGrassType(m_grassType);
        m_grassType = std::max(0, m_grassType - 1);
        return;
    }
    ImGui::Separator();
    terrain.EditGrassType(m_grassType);
}

void TerrainEditor::DetailsPanel(TerrainComponent& terrain)
{
    auto& details = terrain.GetDetailTypes();
    ImGui::SeparatorText("Meshes");
    for (int i = 0; i < static_cast<int>(details.size()); i++)
    {
        ImGui::PushID(i);
        TerrainDetailType& detail = details[i];
        ImGui::Checkbox("##selected", &detail.Selected);
        ImGui::SetItemTooltip("The brush paints the checked meshes, picked at random");
        ImGui::SameLine();
        if (detail.Model)
        {
            ImGui::Image(ThumbnailManager::GetThumbnail(detail.Model.get())->GetSRV(), ImVec2(28.0f, 28.0f));
            ImGui::SameLine();
        }
        if (ImGui::Selectable(detail.Model ? detail.Model->GetFilename().c_str() : "(drop a model)", m_detailType == i, 0, ImVec2(0.0f, 28.0f)))
        {
            m_detailType = i;
        }
        ImGui::PopID();
    }
    ImGui::Button("Drop models here to add them", ImVec2(-1.0f, 28.0f));
    std::shared_ptr<Model> dropped;
    if (Editor::GetInstance()->GetDropResource(dropped) && dropped)
    {
        TerrainDetailType detail;
        detail.Model = dropped;
        details.push_back(detail);
        m_detailType = static_cast<int>(details.size()) - 1;
    }
    BrushSettings();
    ImGui::Checkbox("Erase Only Checked", &m_eraseOnlySelected);
    if (!terrain.GetData()->Details.empty() && ImGui::Button(ICON_FA_TRASH "  Clear All Painted Meshes"))
    {
        RunWholeTerrain(terrain, MapDetails, [](TerrainData& d)
        {
            d.Details.clear();
            d.DetailsChanged();
        });
    }
    if (!details.empty())
    {
        m_detailType = std::clamp(m_detailType, 0, static_cast<int>(details.size()) - 1);
        ImGui::Separator();
        if (ImGui::Button("Remove From List"))
        {
            details.erase(details.begin() + m_detailType);
            m_detailType = std::max(0, m_detailType - 1);
            return;
        }
        terrain.EditDetailType(m_detailType);
    }
}

void TerrainEditor::GeneratePanel(TerrainComponent& terrain)
{
    if (ImGui::CollapsingHeader("Generate Heights", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::DragInt("Seed", &s_noise.Seed);
        ImGui::SameLine();
        if (ImGui::SmallButton("Random"))
        {
            s_noise.Seed = static_cast<int>(m_random() % 100000);
        }
        ImGui::DragFloat("Feature Size", &s_noise.FeatureSize, 1.0f, 10.0f, 10000.0f, "%.0f m");
        ImGui::DragFloat("Height", &s_noise.Height, 0.5f, 0.0f, 5000.0f, "%.0f m");
        ImGui::SliderInt("Octaves", &s_noise.Octaves, 1, 10);
        ImGui::SliderFloat("Roughness", &s_noise.Roughness, 0.2f, 0.8f);
        ImGui::SliderFloat("Ridges", &s_noise.Ridges, 0.0f, 1.0f);
        ImGui::SliderFloat("Warp", &s_noise.Warp, 0.0f, 2.0f);
        ImGui::SliderFloat("Valleys", &s_noise.Valleys, 0.3f, 4.0f);
        ImGui::SetItemTooltip("Above 1 flattens the low ground and sharpens the peaks");
        ImGui::SliderFloat("Terraces", &s_noise.Terraces, 0.0f, 1.0f);
        ImGui::SliderFloat("Island Edges", &s_noise.FalloffEdges, 0.0f, 1.0f);
        if (ImGui::Button("Replace Heights", ImVec2(ImGui::GetContentRegionAvail().x * 0.5f - 4.0f, 0.0f)))
        {
            s_noise.Add = false;
            RunWholeTerrain(terrain, MapHeights, [](TerrainData& d) { TerrainTools::GenerateNoise(d, s_noise); });
        }
        ImGui::SameLine();
        if (ImGui::Button("Add To Heights", ImVec2(-1.0f, 0.0f)))
        {
            s_noise.Add = true;
            RunWholeTerrain(terrain, MapHeights, [](TerrainData& d) { TerrainTools::GenerateNoise(d, s_noise); });
        }
    }
    if (ImGui::CollapsingHeader("Erosion"))
    {
        ImGui::DragInt("Droplets", &s_erosion.Droplets, 1000.0f, 1000, 5000000);
        ImGui::SliderInt("Radius", &s_erosion.Radius, 1, 8);
        ImGui::SliderFloat("Erosion##speed", &s_erosion.Erosion, 0.01f, 1.0f);
        ImGui::SliderFloat("Deposition", &s_erosion.Deposition, 0.01f, 1.0f);
        ImGui::SliderFloat("Capacity", &s_erosion.Capacity, 0.5f, 16.0f);
        ImGui::SliderFloat("Evaporation", &s_erosion.Evaporation, 0.001f, 0.1f);
        ImGui::SliderFloat("Inertia", &s_erosion.Inertia, 0.0f, 0.9f);
        if (ImGui::Button("Erode Whole Terrain", ImVec2(-1.0f, 0.0f)))
        {
            s_erosion.Seed = static_cast<int>(m_random() % 100000);
            s_erosion.UpdatePhysics = true;
            RunWholeTerrain(terrain, MapHeights | MapDetails, [this](TerrainData& d)
            {
                TerrainTools::Erode(d, s_erosion);
            });
        }
        ImGui::TextDisabled("Takes a few seconds for a million droplets");
    }
    if (ImGui::CollapsingHeader("Smooth / Flatten"))
    {
        ImGui::SliderInt("Passes", &s_smoothPasses, 1, 20);
        if (ImGui::Button("Smooth Whole Terrain", ImVec2(-1.0f, 0.0f)))
        {
            RunWholeTerrain(terrain, MapHeights | MapDetails, [](TerrainData& d)
            {
                const int n = d.VertexCount();
                std::vector<float> next(d.Heights.size());
                for (int pass = 0; pass < s_smoothPasses; pass++)
                {
                    for (int z = 0; z < n; z++)
                    {
                        for (int x = 0; x < n; x++)
                        {
                            float sum = 0.0f;
                            for (int dz = -1; dz <= 1; dz++)
                            {
                                for (int dx = -1; dx <= 1; dx++)
                                {
                                    sum += d.GetHeight(x + dx, z + dz);
                                }
                            }
                            next[static_cast<size_t>(z) * n + x] = sum / 9.0f;
                        }
                    }
                    d.Heights.swap(next);
                }
                d.HeightsChanged({ 0, 0, n, n });
                d.PhysicsChanged({ 0, 0, n, n });
            });
        }
        ImGui::DragFloat("Flat Height", &s_flattenHeight, 0.1f, -10000.0f, 10000.0f, "%.1f m");
        if (ImGui::Button("Flatten Whole Terrain", ImVec2(-1.0f, 0.0f)))
        {
            RunWholeTerrain(terrain, MapHeights | MapDetails, [](TerrainData& d)
            {
                std::fill(d.Heights.begin(), d.Heights.end(), s_flattenHeight);
                d.HeightsChanged({ 0, 0, d.VertexCount(), d.VertexCount() });
                d.PhysicsChanged({ 0, 0, d.VertexCount(), d.VertexCount() });
            });
        }
    }
    if (ImGui::CollapsingHeader("Auto Paint", ImGuiTreeNodeFlags_DefaultOpen))
    {
        ImGui::TextWrapped("Paints the layers that have rules (Paint tool > a layer > Auto Paint Rules) by height and slope. "
            "Layers further down the list paint over the ones above.");
        auto& layers = terrain.GetLayers();
        int withRules = 0;
        for (const TerrainLayer& layer : layers)
        {
            withRules += layer.UseRules ? 1 : 0;
        }
        ImGui::TextDisabled("%d of %d layers have rules", withRules, static_cast<int>(layers.size()));
        ImGui::BeginDisabled(withRules == 0);
        if (ImGui::Button("Apply Rules To Whole Terrain", ImVec2(-1.0f, 0.0f)))
        {
            const std::vector<TerrainLayer> copy = layers;
            const int seed = static_cast<int>(m_random() % 100000);
            RunWholeTerrain(terrain, MapPaint, [copy, seed](TerrainData& d) { TerrainTools::ApplyLayerRules(d, copy, TerrainRect(), seed); });
        }
        ImGui::EndDisabled();
        if (ImGui::Button("Set Up Rules (grass, rock on slopes, snow on peaks)", ImVec2(-1.0f, 0.0f)))
        {
            // Sensible starting rules for the first layers, by the terrain's height range
            float low, high;
            terrain.GetData()->GetHeightRange(low, high);
            const float range = std::max(high - low, 1.0f);
            while (layers.size() < 3)
            {
                layers.emplace_back();
            }
            layers[0].UseRules = true;
            layers[0].RuleHeightMin = low - 1000.0f;
            layers[0].RuleHeightMax = high + 1000.0f;
            layers[0].RuleSlopeMin = 0.0f;
            layers[0].RuleSlopeMax = 90.0f;
            layers[1].UseRules = true;
            layers[1].RuleHeightMin = low - 1000.0f;
            layers[1].RuleHeightMax = high + 1000.0f;
            layers[1].RuleSlopeMin = 32.0f;
            layers[1].RuleSlopeMax = 90.0f;
            layers[1].RuleFade = 6.0f;
            layers[1].RuleNoise = 0.4f;
            layers[2].UseRules = true;
            layers[2].RuleHeightMin = low + range * 0.75f;
            layers[2].RuleHeightMax = high + 1000.0f;
            layers[2].RuleSlopeMin = 0.0f;
            layers[2].RuleSlopeMax = 38.0f;
            layers[2].RuleFade = std::max(range * 0.04f, 1.0f);
            layers[2].RuleNoise = 0.5f;
        }
    }
}

// ======================================================================================================================
// Settings undo

void TerrainEditor::BeginSettingsEdit(TerrainComponent& terrain)
{
    if (!m_settingsEditing)
    {
        m_settingsBefore = Json(terrain.SaveComponent()).ToString();
    }
}

void TerrainEditor::EndSettingsEdit(TerrainComponent& terrain)
{
    const std::string now = Json(terrain.SaveComponent()).ToString();
    if (now != m_settingsBefore)
    {
        m_settingsEditing = true;
    }
    // Drags are one step: committed once nothing is held any more
    if (m_settingsEditing && !ImGui::IsAnyItemActive())
    {
        if (now != m_settingsBefore)
        {
            Editor::GetInstance()->AddUndoAction(UndoComponent::Changed(m_object, &terrain, m_settingsBefore));
        }
        m_settingsEditing = false;
    }
}

void TerrainEditor::RunWholeTerrain(TerrainComponent& terrain, int maps, const std::function<void(TerrainData&)>& operation)
{
    TerrainData& data = *terrain.GetData();
    auto undo = std::make_shared<UndoTerrain>(m_object);
    const TerrainRect vertices{ 0, 0, data.VertexCount(), data.VertexCount() };
    const TerrainRect cells{ 0, 0, data.Resolution, data.Resolution };
    // Heights change under the painted meshes: they are snapped back onto the ground
    std::shared_ptr<TerrainData> before;
    if (maps & MapHeights)
    {
        undo->Capture(data, UndoTerrain::Map::Heights, vertices);
        before = std::make_shared<TerrainData>();
        before->Resolution = data.Resolution;
        before->CellSize = data.CellSize;
        before->Heights = data.Heights;
    }
    if (maps & MapPaint) undo->Capture(data, UndoTerrain::Map::Paint, cells);
    if (maps & MapHoles) undo->Capture(data, UndoTerrain::Map::Holes, cells);
    if (maps & MapGrass) undo->Capture(data, UndoTerrain::Map::Grass, cells);
    if ((maps & MapDetails) || (maps & MapHeights)) undo->CaptureDetails(data);
    operation(data);
    if (before)
    {
        m_snapshot = before;
        SnapDetails(data, vertices);
        m_snapshot = nullptr;
    }
    Editor::GetInstance()->AddUndoAction(undo);
}

// ======================================================================================================================
// Segments

void TerrainEditor::SegmentsPanel(TerrainComponent& terrain)
{
    const TerrainData& data = *terrain.GetData();
    const float meters = TerrainTools::SegmentCells * data.CellSize;
    ImGui::SeparatorText("Segments");
    ImGui::TextWrapped("The terrain is made of %.0f m squares (%d cells). Click a + square next to the terrain to grow it there, "
        "Ctrl + click a square to remove it. New squares continue the height and paint of the squares next to them.",
        meters, TerrainTools::SegmentCells);
    const int segments = TerrainTools::GetSegmentsPerSide(data);
    ImGui::TextDisabled("%d squares, grid of %d x %d (%.0f m)", TerrainTools::CountSegments(data), segments, segments, data.GetSize());
    ImGui::TextDisabled("Empty squares of the grid cost no drawing, their maps still take memory");
}

void TerrainEditor::UpdateSegments(TerrainComponent& terrain)
{
    TerrainData& data = *terrain.GetData();
    const int S = TerrainTools::SegmentCells;
    const float cs = data.CellSize;
    const int segments = TerrainTools::GetSegmentsPerSide(data);
    auto exists = [&](int sx, int sz) { return TerrainTools::SegmentExists(data, sx, sz); };
    auto toWorld = [&](float cellX, float cellZ, float height) { return terrain.TerrainToWorld(Math::Vector3(cellX * cs, height, cellZ * cs)); };

    // A line along the ground from cell a to cell b (follows the heights, clamped to the grid)
    auto groundLine = [&](int ax, int az, int bx, int bz, const Math::Vector4& color, float lift)
    {
        const int steps = std::max(std::abs(bx - ax), std::abs(bz - az)) / 8;
        Math::Vector3 previous;
        for (int i = 0; i <= std::max(steps, 1); i++)
        {
            const float t = static_cast<float>(i) / std::max(steps, 1);
            const float x = ax + (bx - ax) * t, z = az + (bz - az) * t;
            const Math::Vector3 p = toWorld(x, z, data.SampleHeight(std::clamp(x, 0.0f, static_cast<float>(data.Resolution)), std::clamp(z, 0.0f, static_cast<float>(data.Resolution))) + lift);
            if (i > 0)
            {
                Render::DrawLineOnTop(previous, p, color);
            }
            previous = p;
        }
    };
    // Height of a missing square: the average of the edges it shares with existing squares
    auto baseHeight = [&](int sx, int sz)
    {
        float sum = 0.0f;
        int count = 0;
        auto edge = [&](bool has, int ax, int az, int bx, int bz)
        {
            if (!has)
            {
                return;
            }
            for (int i = 0; i <= S; i += 8)
            {
                const float t = static_cast<float>(i) / S;
                sum += data.GetHeight(static_cast<int>(ax + (bx - ax) * t), static_cast<int>(az + (bz - az) * t));
                count++;
            }
        };
        edge(exists(sx - 1, sz), sx * S, sz * S, sx * S, (sz + 1) * S);
        edge(exists(sx + 1, sz), (sx + 1) * S, sz * S, (sx + 1) * S, (sz + 1) * S);
        edge(exists(sx, sz - 1), sx * S, sz * S, (sx + 1) * S, sz * S);
        edge(exists(sx, sz + 1), sx * S, (sz + 1) * S, (sx + 1) * S, (sz + 1) * S);
        return count > 0 ? sum / count : 0.0f;
    };

    // Squares that can be added: missing ones next to an existing one, inside or outside the grid
    struct Candidate
    {
        int X, Z;
        float Height;
    };
    std::vector<Candidate> candidates;
    for (int sz = -1; sz <= segments; sz++)
    {
        for (int sx = -1; sx <= segments; sx++)
        {
            if (!exists(sx, sz) && (exists(sx - 1, sz) || exists(sx + 1, sz) || exists(sx, sz - 1) || exists(sx, sz + 1)))
            {
                candidates.push_back({ sx, sz, baseHeight(sx, sz) });
            }
        }
    }

    // What the mouse points at: a + square (ray against its plane), or with Ctrl the existing square under it
    const ImGuiIO& io = ImGui::GetIO();
    const bool remove = io.KeyCtrl;
    int hoverX = INT_MIN, hoverZ = INT_MIN;
    Math::Vector3 origin, direction;
    if (Editor::GetInstance()->IsViewportHovered() && EditorUtils::CursorToWorldDirection(origin, direction))
    {
        if (remove)
        {
            float distance = 0.0f;
            if (terrain.Raycast(origin, direction, 100000.0f, distance))
            {
                const Math::Vector3 local = terrain.WorldToTerrain(origin + direction * distance);
                hoverX = static_cast<int>(std::floor(local.x / (S * cs)));
                hoverZ = static_cast<int>(std::floor(local.z / (S * cs)));
            }
        }
        else
        {
            const Math::Matrix toTerrain = terrain.GetTerrainToWorld().GetInverse();
            const Math::Vector3 o = origin.Transform(toTerrain);
            const Math::Vector3 d = direction.TransformNormal(toTerrain).GetNormal();
            float best = FLT_MAX;
            for (const Candidate& c : candidates)
            {
                if (std::fabs(d.y) < 1e-5f)
                {
                    continue;
                }
                const float t = (c.Height - o.y) / d.y;
                const float x = (o.x + d.x * t) / (S * cs), z = (o.z + d.z * t) / (S * cs);
                if (t > 0.0f && t < best && x >= c.X && x < c.X + 1 && z >= c.Z && z < c.Z + 1)
                {
                    best = t;
                    hoverX = c.X;
                    hoverZ = c.Z;
                }
            }
        }
    }

    // The existing squares' outlines, the hovered one red with Ctrl
    for (int sz = 0; sz < segments; sz++)
    {
        for (int sx = 0; sx < segments; sx++)
        {
            if (!exists(sx, sz))
            {
                continue;
            }
            const bool hovered = remove && sx == hoverX && sz == hoverZ;
            const Math::Vector4 color = hovered ? Math::Vector4(1.0f, 0.25f, 0.2f, 1.0f) : Math::Vector4(1.0f, 1.0f, 1.0f, 0.35f);
            const float lift = hovered ? 0.6f : 0.3f;
            const int x0 = sx * S, z0 = sz * S, x1 = std::min((sx + 1) * S, data.Resolution), z1 = std::min((sz + 1) * S, data.Resolution);
            groundLine(x0, z0, x1, z0, color, lift);
            groundLine(x1, z0, x1, z1, color, lift);
            groundLine(x1, z1, x0, z1, color, lift);
            groundLine(x0, z1, x0, z0, color, lift);
            if (hovered)
            {
                groundLine(x0, z0, x1, z1, color, lift);
                groundLine(x1, z0, x0, z1, color, lift);
            }
        }
    }
    // The + squares, flat at their neighbours' height
    if (!remove)
    {
        for (const Candidate& c : candidates)
        {
            const bool hovered = c.X == hoverX && c.Z == hoverZ;
            const Math::Vector4 color = hovered ? Math::Vector4(0.35f, 1.0f, 0.45f, 1.0f) : Math::Vector4(0.35f, 0.8f, 1.0f, 0.7f);
            const float inset = 0.06f * S;
            const float x0 = c.X * S + inset, z0 = c.Z * S + inset, x1 = (c.X + 1) * S - inset, z1 = (c.Z + 1) * S - inset;
            const float h = c.Height + 0.3f;
            const Math::Vector3 a = toWorld(x0, z0, h), b = toWorld(x1, z0, h), e = toWorld(x1, z1, h), f = toWorld(x0, z1, h);
            Render::DrawLineOnTop(a, b, color);
            Render::DrawLineOnTop(b, e, color);
            Render::DrawLineOnTop(e, f, color);
            Render::DrawLineOnTop(f, a, color);
            const float mx = (c.X + 0.5f) * S, mz = (c.Z + 0.5f) * S, arm = S * (hovered ? 0.3f : 0.2f);
            Render::DrawLineOnTop(toWorld(mx - arm, mz, h), toWorld(mx + arm, mz, h), color);
            Render::DrawLineOnTop(toWorld(mx, mz - arm, h), toWorld(mx, mz + arm, h), color);
            if (hovered)
            {
                // A denser frame so the picked square stands out
                for (int i = 1; i <= 3; i++)
                {
                    const float k = i * 0.012f * S;
                    Render::DrawLineOnTop(toWorld(x0 + k, z0 + k, h), toWorld(x1 - k, z0 + k, h), color);
                    Render::DrawLineOnTop(toWorld(x1 - k, z0 + k, h), toWorld(x1 - k, z1 - k, h), color);
                    Render::DrawLineOnTop(toWorld(x1 - k, z1 - k, h), toWorld(x0 + k, z1 - k, h), color);
                    Render::DrawLineOnTop(toWorld(x0 + k, z1 - k, h), toWorld(x0 + k, z0 + k, h), color);
                }
            }
        }
    }

    if (hoverX == INT_MIN || !ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right) || !EditorUtils::IsCursorInViewport())
    {
        return;
    }
    int shiftX = 0, shiftZ = 0;
    std::shared_ptr<TerrainData> changed = remove
        ? TerrainTools::RemoveSegment(data, hoverX, hoverZ, shiftX, shiftZ)
        : TerrainTools::AddSegment(data, hoverX, hoverZ, shiftX, shiftZ);
    if (!changed)
    {
        Logger::Warning(remove ? "The last square of a terrain can't be removed" : "The terrain can't grow past 8192 cells per side");
        return;
    }
    auto undo = std::make_shared<UndoTerrain>(m_object);
    undo->CaptureData(terrain.GetSharedData());
    undo->CaptureTransform(m_object);
    if (shiftX != 0 || shiftZ != 0)
    {
        // The grid's corner moved: so does the object, the terrain stays where it was in the world
        m_object->SetPosition(terrain.TerrainToWorld(Math::Vector3(shiftX * S * cs, 0.0f, shiftZ * S * cs)));
    }
    terrain.SetData(changed);
    Editor::GetInstance()->AddUndoAction(undo);
}

// ======================================================================================================================
// Brush strokes

void TerrainEditor::UpdateBrush(TerrainComponent& terrain)
{
    TerrainData& data = *terrain.GetData();
    TerrainRenderer::Brush& overlay = TerrainRenderer::GetBrush();
    m_hasHit = false;
    if (!IsBrushTool())
    {
        if (m_stroking)
        {
            EndStroke(terrain);
        }
        return;
    }

    Math::Vector3 origin, direction;
    const bool overViewport = Editor::GetInstance()->IsViewportHovered() || m_stroking;
    if (m_pinBrush)
    {
        m_hasHit = true;
    }
    else if (overViewport && EditorUtils::CursorToWorldDirection(origin, direction))
    {
        float distance = 0.0f;
        if (terrain.Raycast(origin, direction, 100000.0f, distance, m_tool == Tool::Holes))
        {
            m_hasHit = true;
            m_hitLocal = terrain.WorldToTerrain(origin + direction * distance);
        }
    }

    const ImGuiIO& io = ImGui::GetIO();
    const bool invert = io.KeyCtrl;
    if (m_hasHit)
    {
        overlay.Terrain = &terrain;
        overlay.Center = m_hitLocal;
        overlay.Radius = m_brush.Radius;
        overlay.Hardness = m_brush.Hardness;
        overlay.Strength = m_brush.Strength;
        Math::Vector4 color(1.0f, 0.62f, 0.15f, 1.0f);
        switch (m_tool)
        {
        case Tool::Paint: color = Math::Vector4(0.25f, 0.8f, 1.0f, 1.0f); break;
        case Tool::Holes: color = Math::Vector4(1.0f, 0.25f, 0.25f, 1.0f); break;
        case Tool::Grass: color = Math::Vector4(0.45f, 1.0f, 0.3f, 1.0f); break;
        case Tool::Details: color = Math::Vector4(0.8f, 0.45f, 1.0f, 1.0f); break;
        default: break;
        }
        if (invert)
        {
            color = Math::Vector4(1.0f, 0.3f, 0.35f, 1.0f);
        }
        overlay.Color = color;
    }

    // Ramp preview: a line from the start to the cursor and its edges
    if (m_stroking && m_tool == Tool::Sculpt && m_sculptMode == SculptMode::Ramp && m_hasHit)
    {
        const Math::Vector3 a = terrain.TerrainToWorld(m_rampStart + Math::Vector3(0.0f, 0.15f, 0.0f));
        const Math::Vector3 b = terrain.TerrainToWorld(m_hitLocal + Math::Vector3(0.0f, 0.15f, 0.0f));
        Math::Vector3 side = Math::Vector3(m_hitLocal.z - m_rampStart.z, 0.0f, m_rampStart.x - m_hitLocal.x);
        if (side.LengthSquared() > 1e-6f)
        {
            side = side.GetNormal() * m_brush.Radius;
            const Math::Vector3 sa = terrain.TerrainToWorld(m_rampStart + side + Math::Vector3(0.0f, 0.15f, 0.0f));
            const Math::Vector3 sb = terrain.TerrainToWorld(m_hitLocal + side + Math::Vector3(0.0f, 0.15f, 0.0f));
            const Math::Vector3 ta = terrain.TerrainToWorld(m_rampStart - side + Math::Vector3(0.0f, 0.15f, 0.0f));
            const Math::Vector3 tb = terrain.TerrainToWorld(m_hitLocal - side + Math::Vector3(0.0f, 0.15f, 0.0f));
            Render::DrawLineOnTop(sa, sb, Math::Vector4(1.0f, 0.8f, 0.2f, 1.0f));
            Render::DrawLineOnTop(ta, tb, Math::Vector4(1.0f, 0.8f, 0.2f, 1.0f));
            Render::DrawLineOnTop(sa, ta, Math::Vector4(1.0f, 0.8f, 0.2f, 1.0f));
            Render::DrawLineOnTop(sb, tb, Math::Vector4(1.0f, 0.8f, 0.2f, 1.0f));
        }
        Render::DrawLineOnTop(a, b, Math::Vector4(1.0f, 1.0f, 1.0f, 1.0f));
    }

    const bool down = ImGui::IsMouseDown(ImGuiMouseButton_Left) && !m_pinBrush;
    if (!m_pinBrush && !m_stroking && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && m_hasHit && EditorUtils::IsCursorInViewport() && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
    {
        BeginStroke(terrain, m_hitLocal);
    }
    else if (m_stroking && down && m_hasHit)
    {
        ApplyStroke(terrain, m_hitLocal, std::min(TimeManager::GetDeltaTime(), 0.1f));
    }
    if (m_stroking && !down)
    {
        EndStroke(terrain);
    }
    (void)data;
}

void TerrainEditor::BeginStroke(TerrainComponent& terrain, const Math::Vector3& center)
{
    TerrainData& data = *terrain.GetData();
    const ImGuiIO& io = ImGui::GetIO();
    if (m_tool == Tool::Sculpt && m_sculptMode == SculptMode::SetHeight && io.KeyShift)
    {
        m_targetHeight = data.SampleHeight(center.x / data.CellSize, center.z / data.CellSize);
        return;
    }
    m_stroking = true;
    m_strokeVertices = TerrainRect();
    m_strokeCells = TerrainRect();
    m_detailsChanged = false;
    m_strokeTarget = data.SampleHeight(center.x / data.CellSize, center.z / data.CellSize);
    m_rampStart = Math::Vector3(center.x, m_strokeTarget, center.z);

    // The maps this stroke changes, as they are now (the undo step copies its rectangle out at the end)
    m_snapshot = std::make_shared<TerrainData>();
    m_snapshot->Resolution = data.Resolution;
    m_snapshot->CellSize = data.CellSize;
    switch (m_tool)
    {
    case Tool::Sculpt:
        m_snapshot->Heights = data.Heights;
        m_snapshot->Details = data.Details;
        break;
    case Tool::Paint:
        m_snapshot->Splat = data.Splat;
        m_paintProgress.assign(data.Splat[0].size(), 0);
        break;
    case Tool::Holes: m_snapshot->Holes = data.Holes; break;
    case Tool::Grass: m_snapshot->Grass = data.Grass; break;
    case Tool::Details:
    {
        m_snapshot->Details = data.Details;
        // Every painted mesh in a grid, for the spacing test
        float spacing = 1.0f;
        for (const TerrainDetailType& type : terrain.GetDetailTypes())
        {
            spacing = std::max(spacing, type.MinSpacing);
        }
        m_detailGridCell = spacing;
        m_detailGrid.clear();
        for (const auto& [model, poses] : data.Details)
        {
            for (const Math::Matrix& pose : poses)
            {
                const Math::Vector3 p = pose.GetPosition();
                m_detailGrid[GridKey(static_cast<int>(std::floor(p.x / m_detailGridCell)), static_cast<int>(std::floor(p.z / m_detailGridCell)))].push_back(p);
            }
        }
        break;
    }
    default: break;
    }
    if (!(m_tool == Tool::Sculpt && m_sculptMode == SculptMode::Ramp))
    {
        ApplyStroke(terrain, center, std::min(TimeManager::GetDeltaTime(), 0.1f));
    }
}

void TerrainEditor::ApplyStroke(TerrainComponent& terrain, const Math::Vector3& center, float deltaTime)
{
    TerrainData& data = *terrain.GetData();
    const ImGuiIO& io = ImGui::GetIO();
    switch (m_tool)
    {
    case Tool::Sculpt:
        if (m_sculptMode == SculptMode::Ramp)
        {
            return; // Applied when the mouse is released
        }
        if (m_sculptMode == SculptMode::Erode)
        {
            const float cs = data.CellSize;
            const TerrainRect cells = TerrainRect{ static_cast<int>(std::floor((center.x - m_brush.Radius) / cs)), static_cast<int>(std::floor((center.z - m_brush.Radius) / cs)),
                static_cast<int>(std::ceil((center.x + m_brush.Radius) / cs)), static_cast<int>(std::ceil((center.z + m_brush.Radius) / cs)) }.Clamped(data.Resolution, data.Resolution);
            TerrainTools::ErosionSettings settings;
            settings.Seed = static_cast<int>(m_random() % 100000);
            settings.Droplets = std::max(1, static_cast<int>(m_brush.Strength * 900.0f * std::clamp(deltaTime * 60.0f, 0.25f, 2.0f)));
            settings.Radius = 2;
            settings.MaxSteps = 40;
            settings.UpdatePhysics = false;
            TerrainTools::Erode(data, settings, cells);
            m_strokeVertices.Add(cells.Expanded(4).Clamped(data.VertexCount(), data.VertexCount()));
            return;
        }
        Sculpt(data, center, deltaTime, io.KeyCtrl, io.KeyShift && m_sculptMode == SculptMode::Raise);
        break;
    case Tool::Paint: Paint(terrain, data, center, deltaTime, io.KeyCtrl); break;
    case Tool::Holes: CutHoles(data, center, io.KeyCtrl); break;
    case Tool::Grass: PaintGrass(data, center, deltaTime, io.KeyCtrl); break;
    case Tool::Details: PaintDetails(terrain, data, center, deltaTime, io.KeyCtrl); break;
    default: break;
    }
}

void TerrainEditor::EndStroke(TerrainComponent& terrain)
{
    m_stroking = false;
    TerrainData& data = *terrain.GetData();
    if (!m_snapshot)
    {
        return;
    }
    if (m_tool == Tool::Sculpt && m_sculptMode == SculptMode::Ramp && m_hasHit)
    {
        ApplyRamp(data, m_rampStart, m_hitLocal);
    }

    auto undo = std::make_shared<UndoTerrain>(m_object);
    switch (m_tool)
    {
    case Tool::Sculpt:
        if (!m_strokeVertices.IsEmpty())
        {
            undo->CaptureFrom(*m_snapshot, UndoTerrain::Map::Heights, m_strokeVertices);
            data.PhysicsChanged(m_strokeVertices);
            if (!data.Details.empty())
            {
                undo->CaptureDetails(*m_snapshot);
                SnapDetails(data, m_strokeVertices);
            }
        }
        break;
    case Tool::Paint:
        undo->CaptureFrom(*m_snapshot, UndoTerrain::Map::Paint, m_strokeCells);
        break;
    case Tool::Holes:
        if (!m_strokeCells.IsEmpty())
        {
            undo->CaptureFrom(*m_snapshot, UndoTerrain::Map::Holes, m_strokeCells);
            data.PhysicsChanged({ m_strokeCells.X0, m_strokeCells.Z0, m_strokeCells.X1 + 1, m_strokeCells.Z1 + 1 });
        }
        break;
    case Tool::Grass:
        undo->CaptureFrom(*m_snapshot, UndoTerrain::Map::Grass, m_strokeCells);
        break;
    case Tool::Details:
        if (m_detailsChanged)
        {
            undo->CaptureDetails(*m_snapshot);
        }
        break;
    default: break;
    }
    if (!undo->IsEmpty())
    {
        Editor::GetInstance()->AddUndoAction(undo);
    }
    m_snapshot = nullptr;
    m_detailGrid.clear();
}

// ======================================================================================================================
// Brushes

void TerrainEditor::Sculpt(TerrainData& data, const Math::Vector3& center, float deltaTime, bool invert, bool smooth)
{
    const float cs = data.CellSize;
    const float radius = m_brush.Radius;
    const int vertices = data.VertexCount();
    const TerrainRect rect = TerrainRect{ static_cast<int>(std::floor((center.x - radius) / cs)), static_cast<int>(std::floor((center.z - radius) / cs)),
        static_cast<int>(std::ceil((center.x + radius) / cs)) + 1, static_cast<int>(std::ceil((center.z + radius) / cs)) + 1 }.Clamped(vertices, vertices);
    if (rect.IsEmpty())
    {
        return;
    }
    const SculptMode mode = smooth ? SculptMode::Smooth : m_sculptMode;
    const float strength = m_brush.Strength;
    const int width = rect.X1 - rect.X0;
    const int height = rect.Z1 - rect.Z0;

    // Smoothing reads a blurred copy, so the result doesn't depend on the order vertices are visited
    std::vector<float> blurred;
    if (mode == SculptMode::Smooth)
    {
        const int blur = std::clamp(static_cast<int>(radius / cs / 8.0f), 1, 6);
        const int bw = width + blur * 2;
        const int bh = height + blur * 2;
        std::vector<float> source(static_cast<size_t>(bw) * bh);
        for (int z = 0; z < bh; z++)
        {
            for (int x = 0; x < bw; x++)
            {
                source[static_cast<size_t>(z) * bw + x] = data.GetHeight(rect.X0 + x - blur, rect.Z0 + z - blur);
            }
        }
        std::vector<float> horizontal(source.size());
        for (int z = 0; z < bh; z++)
        {
            for (int x = blur; x < bw - blur; x++)
            {
                float sum = 0.0f;
                for (int k = -blur; k <= blur; k++)
                {
                    sum += source[static_cast<size_t>(z) * bw + x + k];
                }
                horizontal[static_cast<size_t>(z) * bw + x] = sum / (blur * 2 + 1);
            }
        }
        blurred.resize(static_cast<size_t>(width) * height);
        for (int z = 0; z < height; z++)
        {
            for (int x = 0; x < width; x++)
            {
                float sum = 0.0f;
                for (int k = -blur; k <= blur; k++)
                {
                    sum += horizontal[static_cast<size_t>(z + blur + k) * bw + x + blur];
                }
                blurred[static_cast<size_t>(z) * width + x] = sum / (blur * 2 + 1);
            }
        }
    }

    const float raiseSpeed = strength * (2.0f + radius * 0.6f);
    for (int z = rect.Z0; z < rect.Z1; z++)
    {
        for (int x = rect.X0; x < rect.X1; x++)
        {
            const float dx = x * cs - center.x;
            const float dz = z * cs - center.z;
            const float falloff = Falloff(std::sqrt(dx * dx + dz * dz) / radius);
            if (falloff <= 0.0f)
            {
                continue;
            }
            float& h = data.Heights[static_cast<size_t>(z) * vertices + x];
            const float blend = std::clamp(strength * falloff * deltaTime * 10.0f, 0.0f, 1.0f);
            switch (mode)
            {
            case SculptMode::Raise:
                h += (invert ? -1.0f : 1.0f) * raiseSpeed * deltaTime * falloff;
                break;
            case SculptMode::Smooth:
                h += (blurred[static_cast<size_t>(z - rect.Z0) * width + (x - rect.X0)] - h) * std::clamp(strength * falloff * deltaTime * 14.0f, 0.0f, 1.0f);
                break;
            case SculptMode::Flatten:
            case SculptMode::SetHeight:
            {
                const float target = mode == SculptMode::Flatten ? m_strokeTarget : m_targetHeight;
                if ((m_onlyRaise && target < h) || (m_onlyLower && target > h))
                {
                    break;
                }
                h += (target - h) * blend;
                break;
            }
            case SculptMode::Noise:
            {
                const float n = BrushNoise(x * cs / m_noiseScale, z * cs / m_noiseScale);
                h += n * (invert ? -1.0f : 1.0f) * strength * (1.0f + radius * 0.25f) * deltaTime * falloff;
                break;
            }
            case SculptMode::Terrace:
            {
                const float step = std::max(m_terraceStep, 0.01f);
                const float base = std::floor(h / step) * step;
                const float fraction = (h - base) / step;
                // Most of each step flat, the rise at its end
                const float shaped = std::pow(fraction, 1.0f + m_terraceSharpness * 8.0f);
                h += (base + shaped * step - h) * blend;
                break;
            }
            default:
                break;
            }
        }
    }
    data.HeightsChanged(rect);
    m_strokeVertices.Add(rect);
}

void TerrainEditor::ApplyRamp(TerrainData& data, const Math::Vector3& start, const Math::Vector3& end)
{
    const float cs = data.CellSize;
    const float halfWidth = m_brush.Radius;
    const float endHeight = data.SampleHeight(end.x / cs, end.z / cs);
    const float ax = start.x, az = start.z;
    const float bx = end.x, bz = end.z;
    const float lengthSquared = (bx - ax) * (bx - ax) + (bz - az) * (bz - az);
    if (lengthSquared < 0.0001f)
    {
        return;
    }
    const int vertices = data.VertexCount();
    const TerrainRect rect = TerrainRect{
        static_cast<int>(std::floor((std::min(ax, bx) - halfWidth) / cs)), static_cast<int>(std::floor((std::min(az, bz) - halfWidth) / cs)),
        static_cast<int>(std::ceil((std::max(ax, bx) + halfWidth) / cs)) + 1, static_cast<int>(std::ceil((std::max(az, bz) + halfWidth) / cs)) + 1 }.Clamped(vertices, vertices);
    for (int z = rect.Z0; z < rect.Z1; z++)
    {
        for (int x = rect.X0; x < rect.X1; x++)
        {
            const float px = x * cs, pz = z * cs;
            float t = ((px - ax) * (bx - ax) + (pz - az) * (bz - az)) / lengthSquared;
            const float tClamped = std::clamp(t, 0.0f, 1.0f);
            const float cx = ax + (bx - ax) * tClamped;
            const float cz = az + (bz - az) * tClamped;
            const float d = std::sqrt((px - cx) * (px - cx) + (pz - cz) * (pz - cz));
            float falloff = Falloff(d / halfWidth);
            // The ends blend in as well
            if (t < 0.0f || t > 1.0f)
            {
                falloff *= 0.0f;
            }
            if (falloff <= 0.0f)
            {
                continue;
            }
            float& h = data.Heights[static_cast<size_t>(z) * vertices + x];
            const float target = start.y + (endHeight - start.y) * tClamped;
            h += (target - h) * falloff;
        }
    }
    data.HeightsChanged(rect);
    m_strokeVertices.Add(rect);
}

void TerrainEditor::Paint(TerrainComponent& terrain, TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase)
{
    const float cs = data.CellSize;
    const float radius = m_brush.Radius;
    const TerrainRect rect = TerrainRect{ static_cast<int>(std::floor((center.x - radius) / cs)), static_cast<int>(std::floor((center.z - radius) / cs)),
        static_cast<int>(std::ceil((center.x + radius) / cs)) + 1, static_cast<int>(std::ceil((center.z + radius) / cs)) + 1 }.Clamped(data.Resolution, data.Resolution);
    if (rect.IsEmpty())
    {
        return;
    }
    const int layer = std::clamp(m_layer, 0, TerrainData::MaxLayers - 1);
    const int width = rect.X1 - rect.X0;
    // The rule brush blends towards what the rules give for these cells
    std::vector<uint32_t> ruled[2];
    if (m_ruleBrush)
    {
        std::vector<uint32_t> before[2];
        for (int s = 0; s < 2; s++)
        {
            before[s].reserve(static_cast<size_t>(width) * (rect.Z1 - rect.Z0));
            for (int z = rect.Z0; z < rect.Z1; z++)
            {
                const uint32_t* row = &data.Splat[s][static_cast<size_t>(z) * data.Resolution];
                before[s].insert(before[s].end(), row + rect.X0, row + rect.X1);
            }
        }
        TerrainTools::ApplyLayerRules(data, terrain.GetLayers(), rect, 7);
        for (int s = 0; s < 2; s++)
        {
            ruled[s].reserve(before[s].size());
            for (int z = rect.Z0; z < rect.Z1; z++)
            {
                const uint32_t* row = &data.Splat[s][static_cast<size_t>(z) * data.Resolution];
                ruled[s].insert(ruled[s].end(), row + rect.X0, row + rect.X1);
                std::copy(before[s].begin() + static_cast<size_t>(z - rect.Z0) * width, before[s].begin() + static_cast<size_t>(z - rect.Z0 + 1) * width,
                    data.Splat[s].begin() + static_cast<size_t>(z) * data.Resolution + rect.X0);
            }
        }
    }
    for (int z = rect.Z0; z < rect.Z1; z++)
    {
        for (int x = rect.X0; x < rect.X1; x++)
        {
            const float dx = (x + 0.5f) * cs - center.x;
            const float dz = (z + 0.5f) * cs - center.z;
            const float falloff = Falloff(std::sqrt(dx * dx + dz * dz) / radius);
            if (falloff <= 0.0f)
            {
                continue;
            }
            const size_t i = static_cast<size_t>(z) * data.Resolution + x;
            // The falloff decides how far this stroke paints the cell, the strength how fast it gets there. Moving
            // the weights towards the full target at a rate scaled by the falloff painted every cell the brush lingered
            // over all the way, leaving a hard rim where the falloff got too small to move a byte
            const bool tracked = i < m_paintProgress.size() && m_snapshot && i < m_snapshot->Splat[0].size();
            const float reach = falloff * 255.0f;
            float progress = tracked ? m_paintProgress[i] : 0.0f;
            if (progress >= reach)
            {
                continue;
            }
            const float speed = std::clamp(m_brush.Strength * deltaTime * 8.0f, 0.0f, 1.0f);
            progress = std::min(reach, progress + std::max((reach - progress) * speed, 1.0f));
            float start[TerrainData::MaxLayers];
            if (tracked)
            {
                m_paintProgress[i] = static_cast<uint8_t>(std::lround(progress));
                TerrainTools::UnpackWeights(m_snapshot->Splat[0][i], m_snapshot->Splat[1][i], start);
            }
            else
            {
                TerrainTools::UnpackWeights(data.Splat[0][i], data.Splat[1][i], start);
            }
            float target[TerrainData::MaxLayers];
            if (m_ruleBrush)
            {
                const size_t r = static_cast<size_t>(z - rect.Z0) * width + (x - rect.X0);
                TerrainTools::UnpackWeights(ruled[0][r], ruled[1][r], target);
            }
            else
            {
                std::copy(start, start + TerrainData::MaxLayers, target);
                TerrainTools::PaintLayer(target, layer, erase ? 0.0f : m_paintOpacity, 1.0f);
            }
            const float t = progress / 255.0f;
            float weights[TerrainData::MaxLayers];
            for (int l = 0; l < TerrainData::MaxLayers; l++)
            {
                weights[l] = start[l] + (target[l] - start[l]) * t;
            }
            TerrainTools::PackWeights(weights, data.Splat[0][i], data.Splat[1][i]);
        }
    }
    data.PaintChanged(rect);
    m_strokeCells.Add(rect);
}

void TerrainEditor::CutHoles(TerrainData& data, const Math::Vector3& center, bool fill)
{
    const float cs = data.CellSize;
    const float radius = m_brush.Radius;
    const TerrainRect rect = TerrainRect{ static_cast<int>(std::floor((center.x - radius) / cs)), static_cast<int>(std::floor((center.z - radius) / cs)),
        static_cast<int>(std::ceil((center.x + radius) / cs)) + 1, static_cast<int>(std::ceil((center.z + radius) / cs)) + 1 }.Clamped(data.Resolution, data.Resolution);
    bool changed = false;
    for (int z = rect.Z0; z < rect.Z1; z++)
    {
        for (int x = rect.X0; x < rect.X1; x++)
        {
            const float dx = (x + 0.5f) * cs - center.x;
            const float dz = (z + 0.5f) * cs - center.z;
            if (dx * dx + dz * dz > radius * radius)
            {
                continue;
            }
            uint8_t& hole = data.Holes[static_cast<size_t>(z) * data.Resolution + x];
            const uint8_t value = fill ? 0 : 255; // The GPU blends the 0 / 255 map for smooth outlines
            if (hole != value)
            {
                hole = value;
                changed = true;
            }
        }
    }
    if (changed)
    {
        data.HolesChanged(rect);
        m_strokeCells.Add(rect);
    }
}

void TerrainEditor::PaintGrass(TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase)
{
    const float cs = data.CellSize;
    const float radius = m_brush.Radius;
    const TerrainRect rect = TerrainRect{ static_cast<int>(std::floor((center.x - radius) / cs)), static_cast<int>(std::floor((center.z - radius) / cs)),
        static_cast<int>(std::ceil((center.x + radius) / cs)) + 1, static_cast<int>(std::ceil((center.z + radius) / cs)) + 1 }.Clamped(data.Resolution, data.Resolution);
    const int channel = std::clamp(m_grassType, 0, TerrainData::MaxGrassTypes - 1);
    const float target = erase ? 0.0f : m_grassDensity * 255.0f;
    for (int z = rect.Z0; z < rect.Z1; z++)
    {
        for (int x = rect.X0; x < rect.X1; x++)
        {
            const float dx = (x + 0.5f) * cs - center.x;
            const float dz = (z + 0.5f) * cs - center.z;
            const float falloff = Falloff(std::sqrt(dx * dx + dz * dz) / radius);
            if (falloff <= 0.0f)
            {
                continue;
            }
            uint32_t& packed = data.Grass[static_cast<size_t>(z) * data.Resolution + x];
            const float current = static_cast<float>((packed >> (channel * 8)) & 0xFF);
            const float amount = std::clamp(m_brush.Strength * falloff * deltaTime * 8.0f, 0.0f, 1.0f);
            float next = current + (target - current) * amount;
            // At least one step, so weak brushes still get there
            if (std::fabs(next - current) < 1.0f && std::fabs(target - current) >= 1.0f && amount > 0.01f)
            {
                next = current + (target > current ? 1.0f : -1.0f);
            }
            const uint32_t value = static_cast<uint32_t>(std::clamp(std::lround(next), 0l, 255l));
            packed = (packed & ~(0xFFu << (channel * 8))) | (value << (channel * 8));
        }
    }
    data.GrassChanged(rect);
    m_strokeCells.Add(rect);
}

void TerrainEditor::PaintDetails(TerrainComponent& terrain, TerrainData& data, const Math::Vector3& center, float deltaTime, bool erase)
{
    auto& types = terrain.GetDetailTypes();
    const float radius = m_brush.Radius;
    const float cs = data.CellSize;
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    bool changed = false;

    if (erase)
    {
        std::vector<std::string> models;
        for (const TerrainDetailType& type : types)
        {
            if (type.Model && (type.Selected || !m_eraseOnlySelected))
            {
                models.push_back(type.Model->GetFilename());
            }
        }
        if (!m_eraseOnlySelected)
        {
            for (const auto& [model, poses] : data.Details)
            {
                if (std::find(models.begin(), models.end(), model) == models.end())
                {
                    models.push_back(model);
                }
            }
        }
        const float chance = std::clamp(m_brush.Strength * deltaTime * 12.0f, 0.0f, 1.0f);
        for (const std::string& model : models)
        {
            auto it = data.Details.find(model);
            if (it == data.Details.end())
            {
                continue;
            }
            auto& poses = it->second;
            const size_t before = poses.size();
            poses.erase(std::remove_if(poses.begin(), poses.end(), [&](const Math::Matrix& pose)
            {
                const Math::Vector3 p = pose.GetPosition();
                const float d = std::sqrt((p.x - center.x) * (p.x - center.x) + (p.z - center.z) * (p.z - center.z)) / radius;
                return d < 1.0f && unit(m_random) < chance * std::max(Falloff(d), 0.15f);
            }), poses.end());
            changed |= poses.size() != before;
            if (poses.empty())
            {
                data.Details.erase(it);
            }
        }
    }
    else
    {
        std::vector<int> selected;
        float totalDensity = 0.0f;
        for (int i = 0; i < static_cast<int>(types.size()); i++)
        {
            if (types[i].Model && types[i].Selected && types[i].Density > 0.0f)
            {
                selected.push_back(i);
                totalDensity += types[i].Density;
            }
        }
        if (selected.empty())
        {
            return;
        }
        const float area = Math::PI * radius * radius;
        const int attempts = std::clamp(static_cast<int>(std::ceil(totalDensity / 100.0f * area * m_brush.Strength * deltaTime * 3.0f)), 1, 400);
        for (int attempt = 0; attempt < attempts; attempt++)
        {
            // Uniform in the disc, kept by the falloff
            const float angle = unit(m_random) * Math::TwoPI;
            const float distance = std::sqrt(unit(m_random)) * radius;
            if (unit(m_random) > Falloff(distance / radius))
            {
                continue;
            }
            const float px = center.x + std::cos(angle) * distance;
            const float pz = center.z + std::sin(angle) * distance;
            const float cx = px / cs, cz = pz / cs;
            if (cx < 0.0f || cz < 0.0f || cx > data.Resolution || cz > data.Resolution || data.IsHole(cx, cz))
            {
                continue;
            }
            // A type weighted by density
            float pick = unit(m_random) * totalDensity;
            int typeIndex = selected.back();
            for (int i : selected)
            {
                pick -= types[i].Density;
                if (pick <= 0.0f)
                {
                    typeIndex = i;
                    break;
                }
            }
            const TerrainDetailType& type = types[typeIndex];
            const Math::Vector3 normal = data.SampleNormal(cx, cz);
            if (std::acos(std::clamp(normal.y, -1.0f, 1.0f)) * 57.29578f > type.SlopeMax)
            {
                continue;
            }
            // No other mesh within the spacing
            const float spacing = type.MinSpacing;
            const int gx = static_cast<int>(std::floor(px / m_detailGridCell));
            const int gz = static_cast<int>(std::floor(pz / m_detailGridCell));
            const int reach = static_cast<int>(std::ceil(spacing / m_detailGridCell));
            bool tooClose = false;
            for (int z = gz - reach; z <= gz + reach && !tooClose; z++)
            {
                for (int x = gx - reach; x <= gx + reach && !tooClose; x++)
                {
                    auto it = m_detailGrid.find(GridKey(x, z));
                    if (it == m_detailGrid.end())
                    {
                        continue;
                    }
                    for (const Math::Vector3& other : it->second)
                    {
                        if ((other.x - px) * (other.x - px) + (other.z - pz) * (other.z - pz) < spacing * spacing)
                        {
                            tooClose = true;
                            break;
                        }
                    }
                }
            }
            if (tooClose)
            {
                continue;
            }
            // Not more than the density in the brush
            auto& poses = data.Details[type.Model->GetFilename()];
            const float wanted = type.Density / 100.0f * area;
            int inBrush = 0;
            for (const Math::Matrix& pose : poses)
            {
                const Math::Vector3 p = pose.GetPosition();
                inBrush += (p.x - center.x) * (p.x - center.x) + (p.z - center.z) * (p.z - center.z) < radius * radius ? 1 : 0;
            }
            if (inBrush >= wanted)
            {
                continue;
            }

            const float scale = type.ScaleMin + (type.ScaleMax - type.ScaleMin) * unit(m_random);
            const float yaw = type.RandomYaw ? unit(m_random) * Math::TwoPI : 0.0f;
            const Math::Vector3 up = (Math::Vector3(0.0f, 1.0f, 0.0f) * (1.0f - type.AlignToNormal) + normal * type.AlignToNormal).GetNormal();
            Math::Matrix pose = Math::Matrix::MakeScale(Math::Vector3(scale, scale, scale)) * Math::Matrix::MakeRotationY(yaw) * AlignMatrix(up);
            const Math::Vector3 position(px, data.SampleHeight(cx, cz) - type.Sink * scale, pz);
            pose.SetPosition(position);
            poses.push_back(pose);
            m_detailGrid[GridKey(gx, gz)].push_back(position);
            changed = true;
        }
    }
    if (changed)
    {
        data.DetailsChanged();
        m_detailsChanged = true;
    }
}

void TerrainEditor::SnapDetails(TerrainData& data, const TerrainRect& vertices)
{
    if (!m_snapshot || m_snapshot->Heights.size() != data.Heights.size() || data.Details.empty())
    {
        return;
    }
    const float cs = data.CellSize;
    const float x0 = vertices.X0 * cs - cs, z0 = vertices.Z0 * cs - cs;
    const float x1 = vertices.X1 * cs + cs, z1 = vertices.Z1 * cs + cs;
    bool changed = false;
    for (auto& [model, poses] : data.Details)
    {
        for (Math::Matrix& pose : poses)
        {
            Math::Vector3 p = pose.GetPosition();
            if (p.x < x0 || p.x > x1 || p.z < z0 || p.z > z1)
            {
                continue;
            }
            const float before = m_snapshot->SampleHeight(p.x / cs, p.z / cs);
            const float after = data.SampleHeight(p.x / cs, p.z / cs);
            if (std::fabs(after - before) > 1e-4f)
            {
                p.y += after - before;
                pose.SetPosition(p);
                changed = true;
            }
        }
    }
    if (changed)
    {
        data.DetailsChanged();
    }
}
