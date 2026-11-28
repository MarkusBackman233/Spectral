#include "VegetationComponent.h"
#include "src/IMGUI/imgui.h"
#include "iRender.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "Mesh.h"
#include "Model.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include "Texture.h"
#include "IOManager.h"
#include "TimeManager.h"
#include "TerrainComponent.h"
#include "Logger.h"
#include "MathFunctions.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#ifdef EDITOR
#include <Editor.h>
#include <UndoComponent.h>
#endif

namespace
{
    std::string HashText(uint64_t hash)
    {
        char text[24];
        snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(hash));
        return text;
    }

    // A file name from what the user typed: letters, digits, '_' and '-'
    std::string CleanName(const std::string& name)
    {
        std::string clean;
        for (char c : name)
        {
            if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-')
            {
                clean += c;
            }
            else if (c == ' ')
            {
                clean += '_';
            }
        }
        return clean;
    }
}

VegetationComponent::VegetationComponent(GameObject* owner)
    : Component(owner)
    , m_settings(TreeGen::MakePreset("Oak"))
{
}

VegetationComponent::VegetationComponent(GameObject* owner, VegetationComponent* vegetationComponent)
    : Component(owner)
    , m_settings(vegetationComponent->m_settings)
    , m_assetFile(vegetationComponent->m_assetFile)
    , m_assetHash(vegetationComponent->m_assetHash)
    , m_tree(vegetationComponent->m_tree)
    , m_model(vegetationComponent->m_model)
    , m_builtHash(vegetationComponent->m_builtHash)
    , m_built(vegetationComponent->m_built)
{
}

VegetationComponent::~VegetationComponent()
{
}

void VegetationComponent::Start()
{
}

Json::Object VegetationComponent::SaveComponent()
{
    Json::Object object;
    object.emplace("Tree", TreeGen::SaveSettings(m_settings));
    object.emplace("Asset", m_assetFile);
    object.emplace("AssetHash", m_assetHash);
    return object;
}

void VegetationComponent::LoadComponent(const rapidjson::Value& object)
{
    // Components saved before the tree generator have no settings and become an oak
    m_settings = TreeGen::MakePreset("Oak");
    if (object.HasMember("Tree") && object["Tree"].IsObject())
    {
        TreeGen::LoadSettings(object["Tree"], m_settings);
    }
    m_assetFile = object.HasMember("Asset") && object["Asset"].IsString() ? object["Asset"].GetString() : "";
    m_assetHash = object.HasMember("AssetHash") && object["AssetHash"].IsString() ? object["AssetHash"].GetString() : "";
    m_built = false;
}

void VegetationComponent::SetSettings(const TreeGen::TreeSettings& settings)
{
    m_settings = settings;
    EnsureBuilt(true);
}

std::shared_ptr<Model> VegetationComponent::GetModel()
{
    EnsureBuilt(true);
    return m_model;
}

void VegetationComponent::EnsureBuilt(bool force)
{
    const uint64_t hash = TreeGen::HashSettings(m_settings, false);
    if (m_built && hash == m_builtHash)
    {
        return;
    }
    // While a slider is dragged the old tree stays up, rebuilt a few times a second
    const float now = TimeManager::GetLifeTime();
#ifdef EDITOR
    if (!force && m_model && ImGui::GetCurrentContext() && ImGui::IsMouseDown(ImGuiMouseButton_Left) && now - m_lastBuildTime < 0.35f)
    {
        return;
    }
#endif
    m_lastBuildTime = now;
    m_built = true;
    m_builtHash = hash;

    // The saved asset while the settings still match it (loads fast, has the impostor)
    if (!m_assetFile.empty() && m_assetHash == HashText(hash))
    {
        if (auto model = ResourceManager::GetInstance()->GetResource<Model>(m_assetFile, true))
        {
            m_model = model;
            m_tree.reset();
            return;
        }
        Logger::Warning("The tree asset {} is missing, the tree is generated instead", m_assetFile);
    }
    m_tree = TreeGen::BuildTree(m_settings, "Tree_" + HashText(hash), false);
    m_model = m_tree ? m_tree->Model : nullptr;
}

void VegetationComponent::Render()
{
    EnsureBuilt(false);
    if (!m_model)
    {
        return;
    }
    const Math::Matrix& world = GetOwner()->GetWorldMatrix();
    const Math::Vector3 scale = world.GetScale();
    const float largestScale = std::max(scale.x, std::max(scale.y, scale.z));
    const float distance = (world.GetPosition() - Render::GetCameraPosition()).Length();
    auto& materials = m_model->GetMaterials();
    // Inside a fade band both LODs draw, their shaders dither them into each other
    for (int lod = 0; lod < m_model->GetLodCount(); lod++)
    {
        if (distance < m_model->GetLodDrawStart(lod, largestScale) || distance >= m_model->GetLodDrawEnd(lod, largestScale))
        {
            continue;
        }
        for (const SubMesh& child : m_model->GetLodRoot(lod).m_submeshes)
        {
            if (child.m_mesh && child.m_materialIndex < materials.size() && materials[child.m_materialIndex])
            {
                Render::DrawInstance(child.m_mesh, materials[child.m_materialIndex], child.m_localMatrix * world);
            }
        }
    }
}

std::filesystem::path VegetationComponent::GetTreeFolder(const std::string& name)
{
    return IOManager::ProjectDirectory / "Vegetation" / "Trees" / name;
}

std::string VegetationComponent::SaveAsset(const std::string& name)
{
    const std::string clean = CleanName(name);
    if (clean.empty())
    {
        Logger::Warning("A tree asset needs a name");
        return {};
    }
    const std::string file = TreeGen::SaveTreeAsset(m_settings, GetTreeFolder(clean), clean);
    if (!file.empty())
    {
        m_assetFile = file;
        m_assetHash = HashText(TreeGen::HashSettings(m_settings, false));
        m_built = false;
    }
    return file;
}

#ifdef EDITOR
void VegetationComponent::ComponentEditor()
{
    using namespace TreeGen;
    TreeSettings& s = m_settings;
    bool changed = false;

    // ---- Preset and seed
    const auto& presets = GetPresetNames();
    if (ImGui::BeginCombo("Preset", s.Preset.c_str()))
    {
        for (const std::string& preset : presets)
        {
            if (ImGui::Selectable(preset.c_str(), preset == s.Preset))
            {
                const uint32_t seed = s.Seed;
                s = MakePreset(preset);
                s.Seed = seed;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Starting points: every value below can be changed");
    int seed = static_cast<int>(s.Seed);
    if (ImGui::InputInt("Seed", &seed))
    {
        s.Seed = static_cast<uint32_t>(std::max(seed, 0));
        changed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("New"))
    {
        s.Seed = static_cast<uint32_t>(Math::Random(1.0f, 999999.0f));
        changed = true;
    }
    ImGui::SetItemTooltip("Another tree of the same kind");

    if (ImGui::CollapsingHeader("Trunk", ImGuiTreeNodeFlags_DefaultOpen))
    {
        changed |= ImGui::DragFloat("Height", &s.Height, 0.05f, 0.3f, 60.0f, "%.2f m");
        changed |= ImGui::DragFloat("Trunk Radius", &s.TrunkRadius, 0.002f, 0.01f, 3.0f, "%.3f m");
        changed |= ImGui::SliderFloat("Taper", &s.TrunkTaper, 0.01f, 1.0f);
        ImGui::SetItemTooltip("Radius at the top as a share of the base");
        changed |= ImGui::SliderFloat("Root Flare", &s.RootFlare, 0.0f, 2.0f);
        changed |= ImGui::SliderFloat("Wobble", &s.TrunkWobble, 0.0f, 1.5f);
        changed |= ImGui::SliderFloat("Lean", &s.Lean, 0.0f, 0.5f);
        changed |= ImGui::SliderInt("Stems", &s.Stems, 1, 16);
        ImGui::SetItemTooltip("More than one for bushes: stems from the ground leaning outwards");
        if (s.Stems > 1)
        {
            changed |= ImGui::SliderFloat("Stem Spread", &s.StemSpread, 0.0f, 80.0f, "%.0f deg");
        }
    }
    if (ImGui::CollapsingHeader("Crown and Branches", ImGuiTreeNodeFlags_DefaultOpen))
    {
        int crown = static_cast<int>(s.Crown);
        const char* crownNames[] = { GetCrownShapeName(CrownShape::Conical), GetCrownShapeName(CrownShape::Rounded),
            GetCrownShapeName(CrownShape::Columnar), GetCrownShapeName(CrownShape::Spreading) };
        if (ImGui::Combo("Crown Shape", &crown, crownNames, IM_ARRAYSIZE(crownNames)))
        {
            s.Crown = static_cast<CrownShape>(crown);
            changed = true;
        }
        changed |= ImGui::SliderFloat("Crown Start", &s.CrownStart, 0.0f, 0.95f);
        ImGui::SetItemTooltip("Branches start at this share of the height");
        changed |= ImGui::SliderFloat("Towards Light", &s.Upward, -0.5f, 1.0f);
        changed |= ImGui::SliderInt("Branch Levels", &s.Levels, 1, 3);
        for (int i = 0; i < s.Levels; i++)
        {
            ImGui::PushID(i);
            if (ImGui::TreeNode("Level", "Level %d%s", i + 1, i == 0 ? " (on the trunk)" : ""))
            {
                BranchLevel& l = s.Branches[i];
                changed |= ImGui::SliderInt("Count", &l.Count, 0, i == 0 ? 200 : 40);
                ImGui::SetItemTooltip(i == 0 ? "Branches on each trunk" : "Branches on an average length parent");
                changed |= ImGui::SliderFloat("Length", &l.Length, 0.02f, 1.2f);
                ImGui::SetItemTooltip(i == 0 ? "Share of the tree's height" : "Share of the parent's length");
                changed |= ImGui::SliderFloat("Angle", &l.Angle, 0.0f, 130.0f, "%.0f deg");
                changed |= ImGui::SliderFloat("Thickness", &l.Radius, 0.05f, 1.0f);
                changed |= ImGui::SliderFloat("Gravity", &l.Gravity, -1.0f, 1.5f);
                ImGui::SetItemTooltip("Positive droops, negative curves up");
                changed |= ImGui::SliderFloat("Wobble", &l.Wobble, 0.0f, 1.5f);
                if (i > 0)
                {
                    changed |= ImGui::SliderFloat("Start", &l.Start, 0.0f, 0.95f);
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
    }
    if (ImGui::CollapsingHeader("Leaves", ImGuiTreeNodeFlags_DefaultOpen))
    {
        int leaves = static_cast<int>(s.Leaves);
        const char* leafNames[] = { GetLeafStyleName(LeafStyle::Broadleaf), GetLeafStyleName(LeafStyle::Round),
            GetLeafStyleName(LeafStyle::Needles), GetLeafStyleName(LeafStyle::Small) };
        if (ImGui::Combo("Leaf Type", &leaves, leafNames, IM_ARRAYSIZE(leafNames)))
        {
            s.Leaves = static_cast<LeafStyle>(leaves);
            changed = true;
        }
        changed |= ImGui::DragFloat("Card Size", &s.LeafSize, 0.005f, 0.05f, 3.0f, "%.2f m");
        changed |= ImGui::SliderFloat("Density", &s.LeafDensity, 0.0f, 4.0f);
        changed |= ImGui::ColorEdit3("Leaf Color", &s.LeafColor.x);
        changed |= ImGui::SliderFloat("Color Variation", &s.LeafColorVariation, 0.0f, 1.0f);
        changed |= ImGui::SliderFloat("Autumn", &s.Autumn, 0.0f, 1.0f);
        ImGui::SetItemTooltip("Share of the leaves turned yellow, orange or red");
        changed |= ImGui::SliderFloat("Translucency", &s.Translucency, 0.0f, 1.0f);
    }
    if (ImGui::CollapsingHeader("Bark"))
    {
        int bark = static_cast<int>(s.Bark);
        const char* barkNames[] = { GetBarkStyleName(BarkStyle::Furrowed), GetBarkStyleName(BarkStyle::Plated),
            GetBarkStyleName(BarkStyle::Birch), GetBarkStyleName(BarkStyle::Smooth) };
        if (ImGui::Combo("Bark Type", &bark, barkNames, IM_ARRAYSIZE(barkNames)))
        {
            s.Bark = static_cast<BarkStyle>(bark);
            changed = true;
        }
        changed |= ImGui::ColorEdit3("Bark Color", &s.BarkColor.x);
        changed |= ImGui::SliderFloat("Tiling", &s.BarkTiling, 1.0f, 8.0f, "%.0f");
        ImGui::SetItemTooltip("Texture repeats around the trunk");
        changed |= ImGui::SliderFloat("Moss", &s.Moss, 0.0f, 1.0f);
    }
    if (ImGui::CollapsingHeader("Your Own Textures"))
    {
        ImGui::TextWrapped("Drop textures from the asset browser to replace the generated ones (Fab, Megascans, your own). "
            "Normal maps DirectX style. Leaves: clusters with the stem at the bottom middle, cut out in the alpha or an opacity map.");
        const auto slot = [&](const char* label, std::string& file)
        {
            ImGui::PushID(label);
            std::shared_ptr<Texture> dropped;
            ImGui::Button(file.empty() ? "Generated" : file.c_str(), ImVec2(ImGui::GetContentRegionAvail().x * 0.6f, 0.0f));
            if (Editor::GetInstance()->GetDropResource(dropped) && dropped)
            {
                file = dropped->GetFilename();
                changed = true;
            }
            ImGui::SameLine();
            ImGui::TextUnformatted(label);
            if (!file.empty())
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("x"))
                {
                    file.clear();
                    changed = true;
                }
            }
            ImGui::PopID();
        };
        slot("Bark Albedo", s.BarkAlbedoFile);
        slot("Bark Normal", s.BarkNormalFile);
        slot("Leaf Albedo", s.LeafAlbedoFile);
        slot("Leaf Normal", s.LeafNormalFile);
        slot("Leaf Opacity", s.LeafOpacityFile);
        if (!s.LeafAlbedoFile.empty())
        {
            changed |= ImGui::SliderInt("Clusters Per Side", &s.LeafAtlasCells, 1, 4);
            ImGui::SetItemTooltip("1 = the texture is one leaf cluster, 2 = a 2x2 atlas of clusters...");
        }
    }
    if (ImGui::CollapsingHeader("Wind"))
    {
        ImGui::TextDisabled("Meters at wind strength 1 (Scene Settings > Wind and Weather)");
        changed |= ImGui::SliderFloat("Trunk Bend", &s.TrunkBend, 0.0f, 2.0f, "%.2f m");
        changed |= ImGui::SliderFloat("Branch Sway", &s.BranchSway, 0.0f, 1.0f, "%.2f m");
        changed |= ImGui::SliderFloat("Leaf Flutter", &s.LeafFlutter, 0.0f, 0.2f, "%.3f m");
    }
    if (ImGui::CollapsingHeader("Optimization (LODs)"))
    {
        changed |= ImGui::DragFloat4("LOD Distances", s.LodDistances, 1.0f, 1.0f, 5000.0f, "%.0f m");
        ImGui::SetItemTooltip("Where LOD 0, LOD 1, LOD 2 and the impostor end (meters for the tree at scale 1).\n"
            "Larger copies switch later. Beyond the last one the tree isn't drawn");
        changed |= ImGui::Checkbox("Impostor", &s.Impostor);
        ImGui::SetItemTooltip("The tree photographed from 8 sides on a camera facing quad for the far distance.\n"
            "Baked when the asset is saved; the tree in the scene ends at LOD 2 until then");
        const int sizes[] = { 512, 1024, 2048 };
        const char* sizeNames[] = { "512", "1024", "2048" };
        int sizeIndex = s.TextureSize <= 512 ? 0 : s.TextureSize <= 1024 ? 1 : 2;
        if (ImGui::Combo("Texture Size", &sizeIndex, sizeNames, 3))
        {
            s.TextureSize = sizes[sizeIndex];
            changed = true;
        }
        if (m_tree)
        {
            ImGui::TextDisabled("Triangles: %d / %d / %d, built in %.2f s", m_tree->Triangles[0], m_tree->Triangles[1], m_tree->Triangles[2], m_tree->BuildSeconds);
        }
        else if (m_model)
        {
            ImGui::TextDisabled("Drawn from the saved asset %s", m_model->GetFilename().c_str());
        }
    }

    // ---- Asset
    ImGui::SeparatorText("Asset");
    if (m_assetName[0] == '\0')
    {
        const std::string suggestion = CleanName(m_assetFile.empty() ? s.Preset + "_" + std::to_string(s.Seed) : std::filesystem::path(m_assetFile).stem().string());
        snprintf(m_assetName, sizeof(m_assetName), "%s", suggestion.c_str());
    }
    ImGui::InputText("Name", m_assetName, sizeof(m_assetName));
    const bool upToDate = !m_assetFile.empty() && m_assetHash == HashText(HashSettings(s, false));
    if (ImGui::Button(upToDate ? "Save Tree Asset (saved)" : "Save Tree Asset"))
    {
        SaveAsset(m_assetName);
        changed = true;
    }
    ImGui::SetItemTooltip("Writes Vegetation/Trees/<Name>/: the model with its LODs and impostor, materials and textures.\n"
        "The terrain's detail brush paints it, a mesh component shows it");
    if (!m_assetFile.empty())
    {
        ImGui::TextDisabled("%s%s", m_assetFile.c_str(), upToDate ? "" : " (older settings)");
    }

    // Puts the saved tree into every terrain's detail list, ready for the brush
    std::vector<std::shared_ptr<TerrainComponent>> terrains;
    for (const auto& object : ObjectManager::GetMainInstance()->GetGameObjects())
    {
        if (auto terrain = object->GetComponentOfType<TerrainComponent>())
        {
            terrains.push_back(terrain);
        }
    }
    if (!terrains.empty() && ImGui::Button("Add To Terrain Details"))
    {
        if (!upToDate)
        {
            SaveAsset(m_assetName);
            changed = true;
        }
        auto model = m_assetFile.empty() ? nullptr : ResourceManager::GetInstance()->GetResource<Model>(m_assetFile, true);
        for (const auto& terrain : terrains)
        {
            if (!model)
            {
                break;
            }
            auto& details = terrain->GetDetailTypes();
            const bool present = std::any_of(details.begin(), details.end(), [&model](const TerrainDetailType& d) { return d.Model == model; });
            if (present)
            {
                continue;
            }
            const std::string before = UndoComponent::SaveState(terrain.get());
            TerrainDetailType detail;
            detail.Model = model;
            // Trees stand apart, bushes closer. The model's last LOD distance is how far it is drawn
            detail.MinSpacing = std::max(1.0f, s.Height * 0.25f);
            detail.Density = s.Height > 4.0f ? 1.5f : 6.0f;
            detail.Sink = std::min(0.3f, s.Height * 0.04f) * 0.5f;
            detail.SlopeMax = 35.0f;
            detail.CullDistance = model->HasLods() ? model->m_lodDistances.back() : detail.CullDistance;
            details.push_back(detail);
            Editor::GetInstance()->AddUndoAction(UndoComponent::Changed(terrain->GetOwner(), terrain.get(), before));
            Logger::Info("Added {} to the details of {}", model->GetFilename(), terrain->GetOwner()->GetName());
        }
    }
    if (!terrains.empty())
    {
        ImGui::SetItemTooltip("Saves the tree if needed and adds it to the terrain's Details, paint it with the detail brush");
    }
    if (ImGui::Button("Save All Presets As Assets"))
    {
        // One of each preset in Vegetation/Trees, for the terrain's detail brush
        for (const std::string& preset : presets)
        {
            const std::string name = CleanName(preset);
            TreeGen::SaveTreeAsset(MakePreset(preset), GetTreeFolder(name), name);
        }
        Editor::GetInstance()->GetAssetBrowser()->RefreshFolder();
    }
    ImGui::SetItemTooltip("Writes every preset (seed 1) to Vegetation/Trees/<Preset>");

    if (changed)
    {
        // Rebuilt in Render, throttled while a slider is dragged
        m_built = m_built && TreeGen::HashSettings(m_settings, false) == m_builtHash;
    }
}
#endif // EDITOR
