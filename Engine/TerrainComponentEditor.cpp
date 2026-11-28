// Inspector UI of the terrain component (creation, layers, grass, details, shader, settings). The brushes are in
// Editor/TerrainEditor, which reuses the per item editors below
#include "TerrainComponent.h"

#ifdef EDITOR
#include "src/IMGUI/imgui.h"
#include "Editor.h"
#include "EditorUtils.h"
#include "PropertyWindowFactory.h"
#include <MaterialEditor.h>
#include <Thumbnail.h>
#include "UndoTerrain.h"
#include "TerrainTools.h"
#include "TerrainRenderer.h"
#include "DefaultMaterial.h"
#include "Texture.h"
#include "Shader.h"
#include "Model.h"
#include "GameObject.h"
#include "IOManager.h"
#include "Logger.h"
#include <algorithm>

namespace fs = std::filesystem;

#define ICON_FA_MOUNTAIN "\xef\x9b\xbc"
#define ICON_FA_TRASH "\xef\x87\xb8"
#define ICON_FA_FILE_EXPORT "\xef\x95\xae"
#define ICON_FA_FILE_IMPORT "\xef\x95\xaf"
#define ICON_FA_CODE "\xef\x84\xa1"

namespace
{
    TerrainTools::NoiseSettings s_creationNoise;
    int s_creationMode = 0; // 0 = flat, 1 = generated, 2 = height map
    char s_rawPath[260] = "";

    bool TextureSlot(const char* label, std::shared_ptr<Texture>& texture)
    {
        bool changed = false;
        ImGui::PushID(label);
        const ImVec2 size(48.0f, 48.0f);
        if (texture && texture->GetResourceView())
        {
            if (ImGui::ImageButton("##texture", texture->GetResourceView().Get(), size))
            {
                PropertyWindowFactory::SelectTexture(texture, texture->GetFilename());
            }
        }
        else if (ImGui::Button("Drop\ntexture", ImVec2(size.x + 8.0f, size.y + 8.0f)))
        {
            PropertyWindowFactory::SelectTexture(texture);
        }
        std::shared_ptr<Texture> previous = texture;
        changed |= Editor::GetInstance()->GetDropResource(texture);
        if (ImGui::BeginPopupContextItem("##clear"))
        {
            if (ImGui::MenuItem("Clear"))
            {
                texture = nullptr;
                changed = true;
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::TextUnformatted(label);
        ImGui::TextDisabled("%s", texture ? texture->GetFilename().c_str() : "None (drop a texture)");
        ImGui::EndGroup();
        ImGui::PopID();
        return changed || previous != texture;
    }

    const int Resolutions[] = { 256, 512, 1024, 2048, 4096 };
}

void TerrainComponent::CreationEditor()
{
    ImGui::TextWrapped("A terrain is a height field with paint layers, holes, grass and scattered meshes. Pick its size and how it starts.");
    ImGui::Spacing();

    int resolutionIndex = 1;
    for (int i = 0; i < IM_ARRAYSIZE(Resolutions); i++)
    {
        if (Resolutions[i] == m_newResolution)
        {
            resolutionIndex = i;
        }
    }
    const char* resolutionNames[] = { "256 x 256", "512 x 512", "1024 x 1024", "2048 x 2048", "4096 x 4096" };
    if (ImGui::Combo("Cells", &resolutionIndex, resolutionNames, IM_ARRAYSIZE(resolutionNames)))
    {
        m_newResolution = Resolutions[resolutionIndex];
    }
    ImGui::DragFloat("Cell Size", &m_newCellSize, 0.01f, 0.1f, 16.0f, "%.2f m");
    m_newCellSize = std::clamp(m_newCellSize, 0.1f, 16.0f);
    const float size = m_newResolution * m_newCellSize;
    const float megabytes = (static_cast<float>(m_newResolution + 1) * (m_newResolution + 1) * 8.0f + static_cast<float>(m_newResolution) * m_newResolution * 13.0f) / (1024.0f * 1024.0f);
    ImGui::TextDisabled("%.0f x %.0f m, about %.0f MB of maps", size, size, megabytes);

    ImGui::SeparatorText("Start From");
    ImGui::RadioButton("Flat", &s_creationMode, 0);
    ImGui::SameLine();
    ImGui::RadioButton("Generated", &s_creationMode, 1);
    ImGui::SameLine();
    ImGui::RadioButton("Height Map", &s_creationMode, 2);

    if (s_creationMode == 0)
    {
        ImGui::DragFloat("Height", &m_newHeight, 0.1f, -1000.0f, 1000.0f, "%.1f m");
    }
    else if (s_creationMode == 1)
    {
        ImGui::DragInt("Seed", &s_creationNoise.Seed);
        ImGui::DragFloat("Feature Size", &s_creationNoise.FeatureSize, 1.0f, 10.0f, 5000.0f, "%.0f m");
        ImGui::DragFloat("Max Height", &s_creationNoise.Height, 0.5f, 0.0f, 2000.0f, "%.0f m");
        ImGui::SliderFloat("Ridges", &s_creationNoise.Ridges, 0.0f, 1.0f);
        ImGui::SliderFloat("Warp", &s_creationNoise.Warp, 0.0f, 2.0f);
        ImGui::SliderFloat("Valleys", &s_creationNoise.Valleys, 0.3f, 4.0f);
        ImGui::SliderFloat("Island Edges", &s_creationNoise.FalloffEdges, 0.0f, 1.0f);
    }
    else
    {
        TextureSlot("Height Texture", m_importTexture);
        ImGui::InputTextWithHint("Or RAW File", "path/to/height.r16 (16 bit, square)", s_rawPath, sizeof(s_rawPath));
        ImGui::DragFloat("Height Range", &m_importHeightScale, 0.5f, 0.0f, 5000.0f, "%.0f m");
        ImGui::DragFloat("Base Height", &m_newHeight, 0.1f, -1000.0f, 1000.0f, "%.1f m");
    }

    ImGui::Spacing();
    if (ImGui::Button(ICON_FA_MOUNTAIN "  Create Terrain", ImVec2(-1.0f, 32.0f)))
    {
        CreateFlat(m_newResolution, m_newCellSize, s_creationMode == 1 ? 0.0f : m_newHeight);
        if (s_creationMode == 1)
        {
            TerrainTools::GenerateNoise(*m_data, s_creationNoise);
        }
        else if (s_creationMode == 2)
        {
            bool imported = false;
            if (s_rawPath[0])
            {
                fs::path path = s_rawPath;
                if (path.is_relative())
                {
                    path = IOManager::ProjectDirectory / path;
                }
                imported = TerrainTools::ImportRaw16(*m_data, path, m_importHeightScale, m_newHeight);
            }
            if (!imported && m_importTexture)
            {
                imported = TerrainTools::ImportHeightTexture(*m_data, *m_importTexture, m_importHeightScale, m_newHeight);
            }
            if (!imported)
            {
                Logger::Warning("Terrain {}: no height map was imported, it starts flat", m_owner->GetName());
            }
        }
    }
}

bool TerrainComponent::LayerPalette(int& selected, float thumbnailSize)
{
    bool changed = false;
    const float available = ImGui::GetContentRegionAvail().x;
    const float itemWidth = thumbnailSize + ImGui::GetStyle().FramePadding.x * 2.0f + ImGui::GetStyle().ItemSpacing.x;
    const int perRow = std::max(1, static_cast<int>(available / itemWidth));
    for (int i = 0; i < static_cast<int>(m_layers.size()); i++)
    {
        ImGui::PushID(i);
        if (i % perRow != 0)
        {
            ImGui::SameLine();
        }
        const bool isSelected = i == selected;
        ImGui::PushStyleColor(ImGuiCol_Button, isSelected ? ImVec4(0.95f, 0.65f, 0.15f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Button));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3.0f, 3.0f));
        bool clicked = false;
        if (m_layers[i].Material)
        {
            clicked = ImGui::ImageButton("##layer", ThumbnailManager::GetThumbnail(m_layers[i].Material.get())->GetSRV(), ImVec2(thumbnailSize, thumbnailSize));
        }
        else
        {
            clicked = ImGui::Button(("Layer\n" + std::to_string(i)).c_str(), ImVec2(thumbnailSize + 6.0f, thumbnailSize + 6.0f));
        }
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        if (Editor::GetInstance()->GetDropResource(m_layers[i].Material))
        {
            changed = true;
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%d: %s\nDrop a material here", i + 1, GetLayerName(i).c_str());
        }
        if (clicked && selected != i)
        {
            selected = i;
            changed = true;
        }
        ImGui::PopID();
    }
    return changed;
}

bool TerrainComponent::EditLayer(int index)
{
    if (index < 0 || index >= static_cast<int>(m_layers.size()))
    {
        return false;
    }
    TerrainLayer& layer = m_layers[index];
    bool changed = false;
    ImGui::PushID(index);
    ImGui::SeparatorText(GetLayerName(index).c_str());
    if (layer.Material)
    {
        ImGui::Image(ThumbnailManager::GetThumbnail(layer.Material.get())->GetSRV(), ImVec2(48.0f, 48.0f));
    }
    else
    {
        ImGui::Button("Drop\nmaterial", ImVec2(56.0f, 56.0f));
    }
    changed |= Editor::GetInstance()->GetDropResource(layer.Material);
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(layer.Material ? layer.Material->GetFilename().c_str() : "No material");
    ImGui::TextDisabled("Base color, normal and roughness\n(or combined) textures of the material");
    ImGui::EndGroup();
    if (layer.Material && ImGui::TreeNode("Material"))
    {
        MaterialEditor::RenderGUI(layer.Material);
        ImGui::TreePop();
    }

    changed |= ImGui::DragFloat("Tile Size", &layer.TileSize, 0.05f, 0.1f, 500.0f, "%.2f m");
    layer.TileSize = std::max(layer.TileSize, 0.05f);
    changed |= ImGui::SliderFloat("Height Blend", &layer.HeightBlend, 0.0f, 2.0f);
    ImGui::SetItemTooltip("How much the texture's bright parts (stones, tufts) push through the neighbouring layers");
    changed |= ImGui::SliderFloat("Height Offset", &layer.HeightOffset, -1.0f, 1.0f);
    changed |= ImGui::SliderFloat("Normal Strength", &layer.NormalStrength, 0.0f, 3.0f);
    changed |= ImGui::SliderFloat("AO Strength", &layer.AOStrength, 0.0f, 1.0f);
    changed |= ImGui::Checkbox("Triplanar on Slopes", &layer.Triplanar);
    ImGui::SetItemTooltip("Cliffs get the texture projected from the sides instead of stretched (three times the samples there)");
    if (layer.Triplanar)
    {
        changed |= ImGui::SliderFloat("From Steepness", &layer.TriplanarSteepness, 0.0f, 1.0f);
    }
    if (ImGui::TreeNode("Auto Paint Rules"))
    {
        changed |= ImGui::Checkbox("Use Rules", &layer.UseRules);
        ImGui::SetItemTooltip("Apply Rules (terrain editor) paints this layer where the height and slope fit.\nLayers further down the list paint over the ones above");
        ImGui::BeginDisabled(!layer.UseRules);
        changed |= ImGui::DragFloatRange2("Height", &layer.RuleHeightMin, &layer.RuleHeightMax, 0.5f, -1000.0f, 10000.0f, "%.1f m", "%.1f m");
        changed |= ImGui::DragFloatRange2("Slope", &layer.RuleSlopeMin, &layer.RuleSlopeMax, 0.25f, 0.0f, 90.0f, "%.0f deg", "%.0f deg");
        changed |= ImGui::DragFloat("Fade", &layer.RuleFade, 0.1f, 0.0f, 100.0f, "%.1f");
        changed |= ImGui::SliderFloat("Noise", &layer.RuleNoise, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("Strength", &layer.RuleStrength, 0.0f, 1.0f);
        ImGui::EndDisabled();
        ImGui::TreePop();
    }
    ImGui::PopID();
    return changed;
}

void TerrainComponent::RemoveLayer(int index)
{
    if (index < 0 || index >= static_cast<int>(m_layers.size()))
    {
        return;
    }
    if (HasData())
    {
        auto undo = std::make_shared<UndoTerrain>(m_owner);
        undo->Capture(*m_data, UndoTerrain::Map::Paint, { 0, 0, m_data->Resolution, m_data->Resolution });
        const size_t cells = m_data->Splat[0].size();
        for (size_t i = 0; i < cells; i++)
        {
            float weights[TerrainData::MaxLayers];
            TerrainTools::UnpackWeights(m_data->Splat[0][i], m_data->Splat[1][i], weights);
            for (int l = index; l < TerrainData::MaxLayers - 1; l++)
            {
                weights[l] = weights[l + 1];
            }
            weights[TerrainData::MaxLayers - 1] = 0.0f;
            TerrainTools::PackWeights(weights, m_data->Splat[0][i], m_data->Splat[1][i]);
        }
        m_data->PaintChanged({ 0, 0, m_data->Resolution, m_data->Resolution });
        Editor::GetInstance()->AddUndoAction(undo);
    }
    m_layers.erase(m_layers.begin() + index);
    for (TerrainGrassType& grass : m_grassTypes)
    {
        if (grass.Layer == index)
        {
            grass.Layer = -1;
        }
        else if (grass.Layer > index)
        {
            grass.Layer--;
        }
    }
}

bool TerrainComponent::EditGrassType(int index)
{
    if (index < 0 || index >= static_cast<int>(m_grassTypes.size()))
    {
        return false;
    }
    TerrainGrassType& grass = m_grassTypes[index];
    bool changed = false;
    ImGui::PushID(index);
    char name[64];
    strncpy_s(name, grass.Name.c_str(), _TRUNCATE);
    if (ImGui::InputText("Name", name, sizeof(name)))
    {
        grass.Name = name;
        changed = true;
    }
    changed |= ImGui::Checkbox("Enabled", &grass.Enabled);
    ImGui::SeparatorText("Look");
    changed |= ImGui::ColorEdit3("Root Color", &grass.BaseColor.x);
    changed |= ImGui::ColorEdit3("Tip Color", &grass.TipColor.x);
    changed |= ImGui::ColorEdit3("Dry Color", &grass.DryColor.x);
    changed |= ImGui::SliderFloat("Dry Patches", &grass.DryAmount, 0.0f, 1.0f);
    changed |= ImGui::SliderFloat("Variation", &grass.Variation, 0.0f, 0.5f);
    ImGui::SetItemTooltip("Random brightness and hue per blade");
    changed |= ImGui::SliderFloat("Field Variation", &grass.FieldVariation, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Slow color changes over the field, from lush to yellowed, patches about 25 m across (the ground under the grass too)");
    changed |= ImGui::SliderFloat("Translucency", &grass.Translucency, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Sunlight shining through the blades: fields glow when you look towards the sun");
    changed |= ImGui::Checkbox("Cast Shadows", &grass.CastShadows);
    ImGui::SetItemTooltip("Blades shadow each other and the ground in the near sun shadow cascades");
    changed |= ImGui::DragFloatRange2("Height", &grass.HeightMin, &grass.HeightMax, 0.01f, 0.02f, 5.0f, "%.2f m", "%.2f m");
    changed |= ImGui::DragFloat("Width", &grass.Width, 0.001f, 0.005f, 0.5f, "%.3f m");
    changed |= ImGui::SliderFloat("Distant Thickness", &grass.DistantThickness, 0.0f, 4.0f, "%.1f px");
    ImGui::SetItemTooltip("Far blades get at least about this width on screen. Blades thinner than a pixel flicker in and\n"
        "out as the camera moves, a pixel or two makes distant fields calmer. Close blades keep their Width. 0 = off");
    changed |= ImGui::SliderFloat("Bend", &grass.Bend, 0.0f, 1.0f);
    changed |= ImGui::SliderFloat("Roughness", &grass.Roughness, 0.0f, 1.0f);
    changed |= ImGui::SliderFloat("Soft Normals", &grass.NormalBlend, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Blends the blades' normals towards the ground's: softer, less noisy fields");
    changed |= ImGui::SliderFloat("Roundness", &grass.Roundness, 0.0f, 1.0f);
    changed |= ImGui::SliderFloat("Face Camera", &grass.FaceCamera, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Blades seen from the side turn towards the camera until they show at least this share of their\n"
        "width, so no blade disappears edge-on. Only the shape turns, the lighting stays the blade's own. 0 = off");
    ImGui::SetItemTooltip("Tilts the normals outwards across each blade, so a flat blade shades like a curved one:\n"
        "one half catches the light, the other is in shade. 1 = the edges face 70 degrees outwards");
    changed |= TextureSlot("Blade Texture", grass.BladeTexture);
    ImGui::SetItemTooltip("Optional small texture over every blade: u across the blade, v from the tip (top) to the root.\n"
        "Its pattern is applied around the blade colors above, its average color counts as unchanged");
    if (!grass.BladeTexture)
    {
        changed |= ImGui::SliderFloat("Blade Detail", &grass.BladeDetail, 0.0f, 1.0f);
        ImGui::SetItemTooltip("Built-in pattern when there is no blade texture: lighter midrib, darker edges, fine veins");
    }
    changed |= ImGui::SliderInt("Segments", &grass.Segments, 1, 8);
    changed |= ImGui::SliderFloat("Clumping", &grass.Clumping, 0.0f, 1.0f);
    ImGui::SetItemTooltip("Share of the blades that grow in tufts, the rest are scattered");
    changed |= ImGui::DragFloat("Clump Size", &grass.ClumpSize, 0.01f, 0.1f, 5.0f, "%.2f m");
    changed |= ImGui::SliderFloat("Ground Tint", &grass.GroundTint, 0.0f, 1.0f);
    ImGui::SetItemTooltip("The terrain under the grass takes on its color: no bare ground between blades, far fields stay green");
    ImGui::SeparatorText("Amount");
    changed |= ImGui::DragFloat("Density", &grass.Density, 0.1f, 0.0f, 64.0f, "%.1f blades / m2");
    changed |= ImGui::DragFloat("Draw Distance", &grass.MaxDistance, 0.5f, 5.0f, 1000.0f, "%.0f m");
    std::string preview = grass.Layer >= 0 ? GetLayerName(grass.Layer) : "Only painted";
    if (ImGui::BeginCombo("Grows On Layer", preview.c_str()))
    {
        if (ImGui::Selectable("Only painted", grass.Layer < 0))
        {
            grass.Layer = -1;
            changed = true;
        }
        for (int l = 0; l < static_cast<int>(m_layers.size()); l++)
        {
            if (ImGui::Selectable((std::to_string(l + 1) + ": " + GetLayerName(l)).c_str(), grass.Layer == l))
            {
                grass.Layer = l;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("The grass also grows wherever this paint layer is, without painting it");
    if (grass.Layer >= 0)
    {
        changed |= ImGui::SliderFloat("Layer Density", &grass.LayerDensity, 0.0f, 1.0f);
    }
    ImGui::SeparatorText("Wind");
    changed |= ImGui::SliderFloat("Wind Strength", &grass.WindStrength, 0.0f, 2.0f);
    changed |= ImGui::SliderFloat("Wind Speed", &grass.WindSpeed, 0.0f, 5.0f);
    ImGui::PopID();
    return changed;
}

void TerrainComponent::RemoveGrassType(int index)
{
    if (index < 0 || index >= static_cast<int>(m_grassTypes.size()))
    {
        return;
    }
    if (HasData())
    {
        auto undo = std::make_shared<UndoTerrain>(m_owner);
        undo->Capture(*m_data, UndoTerrain::Map::Grass, { 0, 0, m_data->Resolution, m_data->Resolution });
        // The channels above move down one
        for (uint32_t& packed : m_data->Grass)
        {
            uint32_t result = 0;
            int out = 0;
            for (int c = 0; c < TerrainData::MaxGrassTypes; c++)
            {
                if (c != index)
                {
                    result |= ((packed >> (c * 8)) & 0xFF) << (out * 8);
                    out++;
                }
            }
            packed = result;
        }
        m_data->GrassChanged({ 0, 0, m_data->Resolution, m_data->Resolution });
        Editor::GetInstance()->AddUndoAction(undo);
    }
    m_grassTypes.erase(m_grassTypes.begin() + index);
}

bool TerrainComponent::EditDetailType(int index)
{
    if (index < 0 || index >= static_cast<int>(m_detailTypes.size()))
    {
        return false;
    }
    TerrainDetailType& detail = m_detailTypes[index];
    bool changed = false;
    ImGui::PushID(index);
    if (detail.Model)
    {
        ImGui::Image(ThumbnailManager::GetThumbnail(detail.Model.get())->GetSRV(), ImVec2(48.0f, 48.0f));
    }
    else
    {
        ImGui::Button("Drop\nmodel", ImVec2(56.0f, 56.0f));
    }
    changed |= Editor::GetInstance()->GetDropResource(detail.Model);
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted(detail.Model ? detail.Model->GetFilename().c_str() : "No model");
    size_t painted = 0;
    if (HasData() && detail.Model)
    {
        auto it = m_data->Details.find(detail.Model->GetFilename());
        painted = it != m_data->Details.end() ? it->second.size() : 0;
    }
    ImGui::TextDisabled("%zu painted", painted);
    ImGui::EndGroup();
    changed |= ImGui::DragFloat("Density", &detail.Density, 0.05f, 0.0f, 500.0f, "%.2f / 100 m2");
    changed |= ImGui::DragFloat("Spacing", &detail.MinSpacing, 0.05f, 0.0f, 100.0f, "%.2f m");
    ImGui::SetItemTooltip("Smallest distance to any other painted mesh");
    changed |= ImGui::DragFloatRange2("Scale", &detail.ScaleMin, &detail.ScaleMax, 0.01f, 0.01f, 20.0f, "%.2f", "%.2f");
    changed |= ImGui::Checkbox("Random Rotation", &detail.RandomYaw);
    changed |= ImGui::SliderFloat("Align To Ground", &detail.AlignToNormal, 0.0f, 1.0f);
    changed |= ImGui::DragFloat("Sink", &detail.Sink, 0.01f, -10.0f, 10.0f, "%.2f m");
    changed |= ImGui::SliderFloat("Max Slope", &detail.SlopeMax, 0.0f, 90.0f, "%.0f deg");
    changed |= ImGui::DragFloat("Draw Distance", &detail.CullDistance, 1.0f, 5.0f, 10000.0f, "%.0f m");
    {
        static const char* collisionNames[] = { "None", "Auto", "Trunk", "Convex Hull", "Triangle Mesh" };
        int collision = static_cast<int>(detail.Collision);
        if (ImGui::Combo("Collision", &collision, collisionNames, IM_ARRAYSIZE(collisionNames)))
        {
            detail.Collision = static_cast<TerrainDetailType::CollisionShape>(collision);
            changed = true;
        }
        ImGui::SetItemTooltip("What the painted copies collide with while the game plays.\n"
            "Auto: generated trees their trunk, generated plants under 3 m (bushes) nothing, other models their convex hull.\n"
            "Trunk: an upright capsule fitted to the trunk. Triangle Mesh: exact, but every leaf card blocks too");
    }
    if (detail.Model && detail.Model->HasLods())
    {
        const auto& distances = detail.Model->m_lodDistances;
        ImGui::TextDisabled("%d LODs, switching at %.0f / %.0f m%s", detail.Model->GetLodCount(), distances[0], distances.size() > 1 ? distances[1] : 0.0f,
            distances.size() > 3 ? ", impostor beyond" : "");
        ImGui::SetItemTooltip("For a copy at scale 1, larger copies switch later. Draw Distance ends the last LOD");
        if (ImGui::SmallButton("Draw Distance From Model"))
        {
            detail.CullDistance = distances.back();
            changed = true;
        }
    }
    if (painted > 0 && ImGui::Button(ICON_FA_TRASH "  Clear Painted"))
    {
        auto undo = std::make_shared<UndoTerrain>(m_owner);
        undo->CaptureDetails(*m_data);
        m_data->Details.erase(detail.Model->GetFilename());
        m_data->DetailsChanged();
        Editor::GetInstance()->AddUndoAction(undo);
    }
    ImGui::PopID();
    return changed;
}

void TerrainComponent::ShaderEditor()
{
    ImGui::TextWrapped("A project shader that includes SpectralTerrain.hlsli replaces the standard terrain pixel shader. "
        "Asset Browser: Edit > New Terrain Shader, then drop it here.");
    if (m_shader)
    {
        ImGui::Text("%s %s", ICON_FA_CODE, m_shader->GetFilename().c_str());
    }
    else
    {
        ImGui::Button("Drop a terrain shader here", ImVec2(-1.0f, 28.0f));
    }
    Editor::GetInstance()->GetDropResource(m_shader);
    if (!m_shader)
    {
        return;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Edit"))
    {
        EditorUtils::OpenWithDefaultApp(m_shader->GetPath(), true);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Remove"))
    {
        m_shader = nullptr;
        return;
    }
    if (!m_shader->IsTerrainShader() && m_shader->GetPixelShader())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "Not a terrain shader: it has to #include \"SpectralTerrain.hlsli\"");
    }
    if (m_shader->HasError())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, m_shader->LastCompileFailed() ? ImVec4(1.0f, 0.4f, 0.35f, 1.0f) : ImVec4(1.0f, 0.75f, 0.3f, 1.0f));
        ImGui::TextWrapped("%s", m_shader->GetError().c_str());
        ImGui::PopStyleColor();
    }
    for (const Shader::TextureSlot& slot : m_shader->GetTextures())
    {
        std::shared_ptr<Texture>& texture = m_shaderTextures[slot.Name];
        TextureSlot(slot.Name.c_str(), texture);
    }
    for (const Shader::Parameter& parameter : m_shader->GetParameters())
    {
        auto it = m_shaderParameters.find(parameter.Name);
        Math::Vector4 value = it != m_shaderParameters.end() ? it->second : Math::Vector4(parameter.Default[0], parameter.Default[1], parameter.Default[2], parameter.Default[3]);
        bool edited = false;
        ImGui::PushID(parameter.Name.c_str());
        if (parameter.IsColor())
        {
            edited = parameter.Components == 4 ? ImGui::ColorEdit4(parameter.Name.c_str(), &value.x) : ImGui::ColorEdit3(parameter.Name.c_str(), &value.x);
        }
        else
        {
            switch (parameter.Components)
            {
            case 1: edited = ImGui::DragFloat(parameter.Name.c_str(), &value.x, 0.01f); break;
            case 2: edited = ImGui::DragFloat2(parameter.Name.c_str(), &value.x, 0.01f); break;
            case 3: edited = ImGui::DragFloat3(parameter.Name.c_str(), &value.x, 0.01f); break;
            default: edited = ImGui::DragFloat4(parameter.Name.c_str(), &value.x, 0.01f); break;
            }
        }
        if (edited)
        {
            m_shaderParameters[parameter.Name] = value;
        }
        if (it != m_shaderParameters.end() && ImGui::BeginPopupContextItem("##reset"))
        {
            if (ImGui::MenuItem("Reset to shader default"))
            {
                m_shaderParameters.erase(parameter.Name);
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
}

void TerrainComponent::SettingsEditor()
{
    ImGui::SeparatorText("Look");
    ImGui::SliderFloat("Height Blend", &m_settings.HeightBlend, 0.01f, 1.0f);
    ImGui::SetItemTooltip("Height difference over which layers blend into each other: small = crisp edges along stones");
    ImGui::SliderFloat("Macro Variation", &m_settings.MacroVariation, 0.0f, 0.6f);
    ImGui::SetItemTooltip("Slow brightness noise that hides the layer textures' repeat from far away");
    ImGui::DragFloat("Far Texture Start", &m_settings.FarStart, 0.5f, 0.0f, 2000.0f, "%.0f m");
    ImGui::DragFloat("Far Texture Range", &m_settings.FarRange, 0.5f, 1.0f, 2000.0f, "%.0f m");
    ImGui::SliderFloat("Far Texture Scale", &m_settings.FarScale, 0.05f, 1.0f);
    ImGui::SetItemTooltip("Far away the layer textures are drawn larger (scale < 1), so they don't tile visibly");
    TextureSlot("Color Map", m_colorMap);
    if (m_colorMap)
    {
        ImGui::SliderFloat("Color Map Strength", &m_settings.ColorMapStrength, 0.0f, 1.0f);
        ImGui::DragFloat("Color Map Distance", &m_settings.ColorMapDistance, 1.0f, 1.0f, 20000.0f, "%.0f m");
    }
    ImGui::SeparatorText("Detail");
    ImGui::SliderFloat("LOD Distance", &m_settings.LodDistance, 1.5f, 8.0f);
    ImGui::SetItemTooltip("How far the finest patches reach, in patch sizes. Higher = more triangles, less popping");
    ImGui::Checkbox("Cast Shadows", &m_settings.CastShadows);
    ImGui::Checkbox("Collision", &m_settings.Collision);
    ImGui::SeparatorText("Grass");
    ImGui::Checkbox("Use Scene Wind", &m_settings.UseSceneWind);
    ImGui::SetItemTooltip("The grass blows with Scene Settings > Wind and Weather, like the trees. Its strength scales each grass type's wind");
    if (!m_settings.UseSceneWind)
    {
        ImGui::SliderFloat("Wind Direction", &m_settings.WindDirection, 0.0f, 360.0f, "%.0f deg");
    }
    ImGui::Checkbox("Characters Push Grass", &m_settings.GrassInteraction);
    ImGui::SliderFloat("Grass Distance Scale", &m_settings.GrassDistanceScale, 0.1f, 3.0f);
    ImGui::SeparatorText("Ground Details");
    ImGui::Checkbox("Ground Details", &m_settings.GroundDetails);
    ImGui::SetItemTooltip("Tiny meshes (pebbles, twigs) the layer materials list under Ground Details in their material editor,\n"
        "scattered where each layer is painted, only around the camera, no collision");
    ImGui::DragFloat("Ground Detail Distance", &m_settings.GroundDetailDistance, 0.5f, 2.0f, 200.0f, "%.0f m");
    ImGui::SliderFloat("Ground Detail Density", &m_settings.GroundDetailDensity, 0.0f, 4.0f);
    ImGui::SetItemTooltip("Scales every material's ground detail density on this terrain");
    ImGui::TextDisabled("%zu ground details drawn", m_groundMatrices.size());
}

void TerrainComponent::ComponentEditor()
{
    if (!HasData())
    {
        CreationEditor();
        return;
    }

    ImGui::TextDisabled("%d x %d cells of %.2f m (%.0f m), %s", m_data->Resolution, m_data->Resolution, m_data->CellSize, m_data->GetSize(),
        m_data->File.generic_string().c_str());
    if (m_data->Dirty)
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "(unsaved)");
    }
    if (IsDataShared())
    {
        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.3f, 1.0f), "Another terrain in the scene uses the same data");
        if (ImGui::Button("Give This Terrain Its Own Copy"))
        {
            MakeDataUnique();
        }
    }
    if (ImGui::Button(ICON_FA_MOUNTAIN "  Edit Terrain  (sculpt, paint, holes, grass, details)", ImVec2(-1.0f, 32.0f)))
    {
        if (IsDataShared())
        {
            MakeDataUnique();
        }
        Editor::GetInstance()->OpenTerrainEditor(this);
    }

    if (ImGui::CollapsingHeader("Layers", ImGuiTreeNodeFlags_DefaultOpen))
    {
        m_selectedLayer = std::clamp(m_selectedLayer, 0, std::max(static_cast<int>(m_layers.size()) - 1, 0));
        LayerPalette(m_selectedLayer, 48.0f);
        if (m_layers.size() < TerrainData::MaxLayers && ImGui::Button("Add Layer"))
        {
            m_layers.emplace_back();
            m_selectedLayer = static_cast<int>(m_layers.size()) - 1;
        }
        if (m_layers.size() > 1)
        {
            ImGui::SameLine();
            if (ImGui::Button("Remove Layer"))
            {
                RemoveLayer(m_selectedLayer);
                m_selectedLayer = std::max(0, m_selectedLayer - 1);
            }
        }
        EditLayer(m_selectedLayer);
    }

    if (ImGui::CollapsingHeader("Grass"))
    {
        for (int i = 0; i < static_cast<int>(m_grassTypes.size()); i++)
        {
            ImGui::PushID(i);
            const TerrainGrassType& grass = m_grassTypes[i];
            ImGui::ColorButton("##color", ImVec4(grass.TipColor.x, grass.TipColor.y, grass.TipColor.z, 1.0f), ImGuiColorEditFlags_NoTooltip, ImVec2(16.0f, 16.0f));
            ImGui::SameLine();
            if (ImGui::Selectable(grass.Name.c_str(), m_selectedGrass == i))
            {
                m_selectedGrass = i;
            }
            ImGui::PopID();
        }
        if (m_grassTypes.size() < TerrainData::MaxGrassTypes && ImGui::Button("Add Grass Type"))
        {
            TerrainGrassType grass;
            grass.Name = "Grass " + std::to_string(m_grassTypes.size() + 1);
            m_grassTypes.push_back(grass);
            m_selectedGrass = static_cast<int>(m_grassTypes.size()) - 1;
        }
        if (!m_grassTypes.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("Remove Grass Type"))
            {
                RemoveGrassType(m_selectedGrass);
                m_selectedGrass = std::max(0, m_selectedGrass - 1);
            }
            EditGrassType(m_selectedGrass);
        }
    }

    if (ImGui::CollapsingHeader("Details (Meshes)"))
    {
        for (int i = 0; i < static_cast<int>(m_detailTypes.size()); i++)
        {
            ImGui::PushID(i);
            const TerrainDetailType& detail = m_detailTypes[i];
            if (ImGui::Selectable(detail.Model ? detail.Model->GetFilename().c_str() : "(no model)", m_selectedDetail == i))
            {
                m_selectedDetail = i;
            }
            ImGui::PopID();
        }
        ImGui::Button("Drop a model to add it", ImVec2(-1.0f, 24.0f));
        std::shared_ptr<Model> dropped;
        if (Editor::GetInstance()->GetDropResource(dropped) && dropped)
        {
            TerrainDetailType detail;
            detail.Model = dropped;
            m_detailTypes.push_back(detail);
            m_selectedDetail = static_cast<int>(m_detailTypes.size()) - 1;
        }
        if (!m_detailTypes.empty())
        {
            if (ImGui::Button("Remove Detail Type"))
            {
                m_detailTypes.erase(m_detailTypes.begin() + std::clamp(m_selectedDetail, 0, static_cast<int>(m_detailTypes.size()) - 1));
                m_selectedDetail = std::max(0, m_selectedDetail - 1);
            }
            ImGui::SetItemTooltip("Painted copies stay, clear them first if they should go");
            EditDetailType(m_selectedDetail);
        }
    }

    if (ImGui::CollapsingHeader("Shader"))
    {
        ShaderEditor();
    }

    if (ImGui::CollapsingHeader("Settings"))
    {
        SettingsEditor();
    }

    if (ImGui::CollapsingHeader("Size / Height Map"))
    {
        int resolutionIndex = 0;
        for (int i = 0; i < IM_ARRAYSIZE(Resolutions); i++)
        {
            if (Resolutions[i] <= m_data->Resolution)
            {
                resolutionIndex = i;
            }
        }
        const char* resolutionNames[] = { "256 x 256", "512 x 512", "1024 x 1024", "2048 x 2048", "4096 x 4096" };
        static int s_resizeIndex = -1;
        if (s_resizeIndex < 0)
        {
            s_resizeIndex = resolutionIndex;
        }
        ImGui::Combo("Cells##resize", &s_resizeIndex, resolutionNames, IM_ARRAYSIZE(resolutionNames));
        ImGui::SameLine();
        const int newResolution = Resolutions[std::clamp(s_resizeIndex, 0, IM_ARRAYSIZE(Resolutions) - 1)];
        ImGui::BeginDisabled(newResolution == m_data->Resolution);
        if (ImGui::Button("Resize"))
        {
            // The size stays, the cell size changes. Undo puts the old data back
            auto undo = std::make_shared<UndoTerrain>(m_owner);
            undo->CaptureData(m_data);
            SetData(TerrainTools::Resample(*m_data, newResolution));
            Editor::GetInstance()->AddUndoAction(undo);
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Resamples every map to the new number of cells, the terrain keeps its size (%.2f m cells)", m_data->GetSize() / newResolution);
        if (ImGui::Button(ICON_FA_TRASH "  Start Over"))
        {
            ImGui::OpenPopup("Start the terrain over?");
        }
        if (ImGui::BeginPopupModal("Start the terrain over?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("The heights, paint, holes, grass and painted meshes go (Ctrl+Z brings them back).\nLayers, grass types and settings stay.");
            if (ImGui::Button("Start Over", ImVec2(120.0f, 0.0f)))
            {
                // Kept alive by the undo step, so undoing the component change finds the data again
                auto undo = std::make_shared<UndoTerrain>(m_owner);
                undo->CaptureData(m_data);
                Editor::GetInstance()->AddUndoAction(undo);
                m_data = nullptr;
                ReleasePhysics();
                m_detailBatchVersion = ~0u;
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)))
            {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
            if (!m_data)
            {
                return;
            }
        }
        ImGui::SeparatorText("Export");
        if (ImGui::Button(ICON_FA_FILE_EXPORT "  Export RAW (16 bit)"))
        {
            const fs::path path = IOManager::ProjectDirectory / "Terrain" / (m_data->File.stem().string() + "_height.r16");
            std::error_code error;
            fs::create_directories(path.parent_path(), error);
            float low = 0.0f, high = 0.0f;
            if (TerrainTools::ExportRaw16(*m_data, path, low, high))
            {
                Logger::Warning("Exported {} ({} x {}), heights {} to {} m", path.string(), m_data->VertexCount(), m_data->VertexCount(), low, high);
            }
        }
        ImGui::SeparatorText("Import");
        TextureSlot("Height Texture", m_importTexture);
        ImGui::InputTextWithHint("RAW File", "path/to/height.r16", s_rawPath, sizeof(s_rawPath));
        ImGui::DragFloat("Height Range", &m_importHeightScale, 0.5f, 0.0f, 5000.0f, "%.0f m");
        ImGui::DragFloat("Base Height", &m_newHeight, 0.1f, -1000.0f, 1000.0f, "%.1f m");
        if (ImGui::Button(ICON_FA_FILE_IMPORT "  Import (replaces the heights)"))
        {
            auto undo = std::make_shared<UndoTerrain>(m_owner);
            undo->Capture(*m_data, UndoTerrain::Map::Heights, { 0, 0, m_data->VertexCount(), m_data->VertexCount() });
            bool imported = false;
            if (s_rawPath[0])
            {
                fs::path path = s_rawPath;
                if (path.is_relative())
                {
                    path = IOManager::ProjectDirectory / path;
                }
                imported = TerrainTools::ImportRaw16(*m_data, path, m_importHeightScale, m_newHeight);
            }
            else if (m_importTexture)
            {
                imported = TerrainTools::ImportHeightTexture(*m_data, *m_importTexture, m_importHeightScale, m_newHeight);
            }
            if (imported)
            {
                Editor::GetInstance()->AddUndoAction(undo);
            }
        }
    }
}
#endif // EDITOR
