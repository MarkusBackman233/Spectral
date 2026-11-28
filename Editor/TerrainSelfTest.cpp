#include "Editor.h"
#include "TerrainEditor.h"
#include "UndoComponent.h"
#include "EditorUtils.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "TerrainComponent.h"
#include "TerrainTools.h"
#include "TerrainRenderer.h"
#include "ResourceManager.h"
#include "DefaultMaterial.h"
#include "Shader.h"
#include "Model.h"
#include "IOManager.h"
#include "iPhysics.h"
#include "ProbeRayScene.h"
#include "DeviceResources.h"
#include "iRender.h"
#include "Json.h"
#include "Logger.h"
#include "LightComponent.h"
#include "Light.h"
#include "SceneManager.h"
#include "Scene.h"
#include "src/IMGUI/imgui.h"
#include <rapidjson/document.h>
#include <fstream>
#include <chrono>
#include <cmath>

// "-terraintest": builds a terrain far from the level and checks what the terrain editor relies on: generation, the
// CPU ray cast against the drawn height, the PhysX height fields (also through holes), every brush and its undo, the
// component's JSON undo sharing the terrain data, saving and loading the terrain file, a project terrain shader and
// grass. Saves terraintest_<view>.bmp next to the executable and closes the editor
void Editor::UpdateTerrainSelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-terraintest") != IOManager::LaunchArguments.end();
    if (!enabled)
    {
        return;
    }
    static int frame = 0;
    static int failures = 0;
    static GameObject* object = nullptr;
    static std::filesystem::path shaderPath;
    static GameObject* spotTestLight = nullptr;
    static float spotTestSunAttenuation = 0.0f;
    static Math::Vector4 spotTestAmbient;
    static float spotTestFog = 0.0f;
    static float spotTestFieldVariation = 0.0f;
    static float spotTestBend = 0.0f;
    static float spotTestThickness = 0.0f;
    static float spotTestFaceCamera = 0.0f;
    static std::shared_ptr<DefaultMaterial> groundTestPreviousMaterial;
    static std::vector<Math::Matrix> groundTestMatrices;
    static std::shared_ptr<DefaultMaterial> groundTestModelMaterial;
    frame++;
    auto check = [](bool condition, const std::string& description)
    {
        if (condition) Logger::Info("TERRAINTEST PASS: {}", description);
        else { failures++; Logger::Error("TERRAINTEST FAIL: {}", description); }
    };
    auto terrain = [&]() { return object ? object->GetComponentOfType<TerrainComponent>() : nullptr; };
    static const Math::Vector3 base(4000.0f, 10.0f, 4000.0f);
    auto shot = [](const std::string& name)
    {
        Editor::GetInstance()->RequestScreenshot(IOManager::ExecutableDirectory / ("terraintest_" + name + ".bmp"));
    };
    auto look = [&](const Math::Vector3& eye, const Math::Vector3& target)
    {
        m_editorCameraController.LookAt(base + eye, base + target);
    };
    // A stroke of the terrain editor's brush at a terrain space point, held for a few simulated frames
    auto stroke = [&](TerrainEditor::Tool tool, const Math::Vector3& at, int frames)
    {
        TerrainComponent* t = terrain().get();
        m_terrainEditor->m_tool = tool;
        m_terrainEditor->m_hasHit = true;
        m_terrainEditor->m_hitLocal = at;
        m_terrainEditor->BeginStroke(*t, at);
        for (int i = 1; i < frames; i++)
        {
            m_terrainEditor->ApplyStroke(*t, at, 1.0f / 30.0f);
        }
        m_terrainEditor->EndStroke(*t);
    };

    // The terrain editor's window on the right, the viewport filling the rest
    if (frame > 24 && m_terrainEditor)
    {
        const ImVec2 origin = ImGui::GetMainViewport()->Pos;
        const ImVec2 size = ImGui::GetMainViewport()->Size;
        ImGui::SetWindowPos("Viewport", ImVec2(origin.x, origin.y + 24.0f));
        ImGui::SetWindowSize("Viewport", ImVec2(size.x - 380.0f, size.y - 24.0f));
        ImGui::SetWindowPos("Terrain Editor", ImVec2(origin.x + size.x - 375.0f, origin.y + 24.0f));
        ImGui::SetWindowSize("Terrain Editor", ImVec2(375.0f, size.y - 24.0f));
        ImGui::SetWindowPos("Asset Browser", ImVec2(origin.x + size.x + 100.0f, origin.y + size.y + 100.0f));
        ImGui::SetWindowFocus("Viewport");
    }
    if (frame == 20)
    {
        object = ObjectManager::GetInstance()->CreateObject("TerrainTest");
        object->SetPosition(base);
        auto component = std::static_pointer_cast<TerrainComponent>(ComponentFactory::CreateComponent(object, Component::Type::Terrain));
        object->AddComponent(component);
        component->CreateFlat(256, 1.0f, 0.0f);
        check(component->HasData() && component->GetData()->Resolution == 256, "a flat 256 cell terrain is created");
        // Layers from whatever materials the project has
        int added = 0;
        for (const char* name : { "Damaged_Concrete_Floor.material", "Dirty_Concrete_Wall.material", "Painted_Concrete_Wall.material", "Damaged_Brick_Wall_Plaster.material" })
        {
            if (auto material = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(name, true))
            {
                if (added == 0)
                {
                    component->GetLayers()[0].Material = material;
                }
                else
                {
                    TerrainLayer layer;
                    layer.Material = material;
                    component->GetLayers().push_back(layer);
                }
                added++;
            }
        }
        while (component->GetLayers().size() < 3)
        {
            component->GetLayers().emplace_back();
        }
        Logger::Info("TERRAINTEST: {} layers, {} with project materials", component->GetLayers().size(), added);

        TerrainTools::NoiseSettings noise;
        noise.Seed = 7;
        noise.FeatureSize = 180.0f;
        noise.Height = 45.0f;
        TerrainTools::GenerateNoise(*component->GetData(), noise);
        float low, high;
        component->GetData()->GetHeightRange(low, high);
        check(high - low > 10.0f, "the noise generator makes hills (" + std::to_string(low) + " .. " + std::to_string(high) + " m)");

        auto& layers = component->GetLayers();
        layers[0].UseRules = true;
        layers[1].UseRules = true;
        layers[1].RuleSlopeMin = 22.0f;
        layers[1].RuleFade = 6.0f;
        layers[1].RuleNoise = 0.4f;
        layers[2].UseRules = true;
        layers[2].RuleHeightMin = low + (high - low) * 0.7f;
        layers[2].RuleSlopeMax = 30.0f;
        layers[2].RuleFade = 3.0f;
        TerrainTools::ApplyLayerRules(*component->GetData(), layers, TerrainRect(), 3);
        int painted[3] = {};
        for (int z = 0; z < 256; z += 4)
        {
            for (int x = 0; x < 256; x += 4)
            {
                const int dominant = component->GetData()->GetDominantLayer(x + 0.5f, z + 0.5f);
                if (dominant >= 0 && dominant < 3) painted[dominant]++;
            }
        }
        check(painted[0] > 0 && painted[1] > 0, "auto paint covers flat ground and slopes with different layers");

        TerrainGrassType grass;
        grass.Name = "Meadow";
        grass.Layer = 0;
        grass.LayerDensity = 0.8f;
        component->GetGrassTypes().push_back(grass);
        TerrainDetailType detail;
        detail.Model = ResourceManager::GetInstance()->GetResource<Model>("Default Cube");
        detail.Density = 6.0f;
        detail.ScaleMin = 0.4f;
        detail.ScaleMax = 0.9f;
        component->GetDetailTypes().push_back(detail);
        component->GetData()->File = "Terrain/__terraintest.terrain";
        TerrainData::Register(component->GetSharedData());
        look(Math::Vector3(-40.0f, 70.0f, -40.0f), Math::Vector3(128.0f, 0.0f, 128.0f));
    }
    else if (frame == 24)
    {
        auto t = terrain();
        TerrainData& data = *t->GetData();
        // CPU ray cast against the drawn triangles
        const Math::Vector3 local(100.3f, 0.0f, 77.6f);
        const float expected = data.SampleHeight(local.x, local.z);
        float distance = 0.0f;
        const Math::Vector3 above = base + Math::Vector3(local.x, 500.0f, local.z);
        const bool hit = t->Raycast(above, Math::Vector3(0.0f, -1.0f, 0.0f), 2000.0f, distance);
        check(hit && std::fabs((above.y - distance) - (base.y + expected)) < 0.02f, "the terrain ray cast hits the sampled height");
        float height = 0.0f;
        check(t->GetHeightAt(base + local, height) && std::fabs(height - (base.y + expected)) < 0.001f, "GetHeightAt is the terrain height in world space");
        // Collision was built by the last frames' Render
        const auto physicsHit = Physics::Raycast(above, Math::Vector3(0.0f, -1.0f, 0.0f), 2000.0f);
        check(physicsHit.hasHit && physicsHit.gameObject == object && std::fabs(physicsHit.position.y - (base.y + expected)) < 0.1f,
            "PhysX height fields match the terrain (" + std::to_string(physicsHit.position.y - base.y) + " vs " + std::to_string(expected) + ")");

        OpenTerrainEditor(t.get());
        check(m_terrainEditor != nullptr, "the terrain editor opens");
    }
    else if (frame == 26)
    {
        auto t = terrain();
        TerrainData& data = *t->GetData();
        const size_t undoBefore = m_undoStack.size();
        const std::vector<float> heightsBefore = data.Heights;
        const Math::Vector3 at(60.0f, data.SampleHeight(60.0f, 60.0f), 60.0f);
        m_terrainEditor->m_sculptMode = TerrainEditor::SculptMode::Raise;
        m_terrainEditor->m_brush.Radius = 10.0f;
        m_terrainEditor->m_brush.Strength = 1.0f;
        stroke(TerrainEditor::Tool::Sculpt, at, 10);
        check(data.SampleHeight(60.0f, 60.0f) > at.y + 1.0f, "the raise brush lifts the ground");
        check(m_undoStack.size() == undoBefore + 1, "a stroke is one undo step");
        UndoLast();
        check(data.Heights == heightsBefore, "undo puts every height back");

        for (int mode : { (int)TerrainEditor::SculptMode::Smooth, (int)TerrainEditor::SculptMode::Flatten, (int)TerrainEditor::SculptMode::Noise, (int)TerrainEditor::SculptMode::Terrace, (int)TerrainEditor::SculptMode::Erode })
        {
            m_terrainEditor->m_sculptMode = static_cast<TerrainEditor::SculptMode>(mode);
            stroke(TerrainEditor::Tool::Sculpt, at, 6);
        }
        check(data.Heights != heightsBefore, "smooth, flatten, noise, terrace and erode change the ground");
        for (int i = 0; i < 5; i++)
        {
            UndoLast();
        }
        check(data.Heights == heightsBefore, "their undo steps put the ground back");

        // Ramp from a low to a high point
        m_terrainEditor->m_sculptMode = TerrainEditor::SculptMode::Ramp;
        m_terrainEditor->m_tool = TerrainEditor::Tool::Sculpt;
        m_terrainEditor->m_brush.Radius = 4.0f;
        m_terrainEditor->m_brush.Hardness = 0.6f;
        const Math::Vector3 rampStart(30.0f, data.SampleHeight(30.0f, 200.0f), 200.0f);
        const Math::Vector3 rampEnd(80.0f, data.SampleHeight(80.0f, 200.0f), 200.0f);
        m_terrainEditor->m_hasHit = true;
        m_terrainEditor->m_hitLocal = rampStart;
        m_terrainEditor->BeginStroke(*t, rampStart);
        m_terrainEditor->m_hitLocal = rampEnd;
        m_terrainEditor->EndStroke(*t);
        const float middle = data.SampleHeight(55.0f, 200.0f);
        check(std::fabs(middle - (rampStart.y + rampEnd.y) * 0.5f) < 0.3f, "the ramp brush makes a straight slope");

        // Paint the third layer
        m_terrainEditor->m_layer = 2;
        m_terrainEditor->m_paintOpacity = 1.0f;
        m_terrainEditor->m_brush.Radius = 12.0f;
        m_terrainEditor->m_brush.Hardness = 0.5f;
        const auto splatBefore = data.Splat;
        stroke(TerrainEditor::Tool::Paint, Math::Vector3(128.0f, 0.0f, 128.0f), 20);
        check(data.GetLayerWeight(128.5f, 128.5f, 2) > 0.9f, "the paint brush paints the selected layer");
        float total = 0.0f;
        for (int l = 0; l < TerrainData::MaxLayers; l++)
        {
            total += data.GetLayerWeight(128.5f, 128.5f, l);
        }
        check(std::fabs(total - 1.0f) < 0.01f, "layer weights still add up to one");
        UndoLast();
        check(data.Splat == splatBefore, "undo puts the paint back");
        stroke(TerrainEditor::Tool::Paint, Math::Vector3(128.0f, 0.0f, 128.0f), 20);

        // Grass
        m_terrainEditor->m_grassType = 0;
        m_terrainEditor->m_grassDensity = 1.0f;
        stroke(TerrainEditor::Tool::Grass, Math::Vector3(150.0f, 0.0f, 100.0f), 20);
        check(data.GetGrassDensity(150.5f, 100.5f, 0) > 0.9f, "the grass brush paints density");
    }
    else if (frame == 28)
    {
        auto t = terrain();
        TerrainData& data = *t->GetData();
        // Holes: the ray casts, the collision and the drawing skip them
        m_terrainEditor->m_brush.Radius = 5.0f;
        const Math::Vector3 holeAt(180.0f, 0.0f, 180.0f);
        stroke(TerrainEditor::Tool::Holes, holeAt, 2);
        check(data.HasHoles() && t->IsHoleAt(base + Math::Vector3(holeAt.x, 0.0f, holeAt.z)), "the hole brush cuts a hole");
        const Math::Vector3 above = base + Math::Vector3(holeAt.x + 0.3f, 500.0f, holeAt.z + 0.2f);
        float distance = 0.0f;
        const bool cpuHit = t->Raycast(above, Math::Vector3(0.0f, -1.0f, 0.0f), 2000.0f, distance);
        check(!cpuHit, "terrain ray casts go through holes");
        check(t->Raycast(above, Math::Vector3(0.0f, -1.0f, 0.0f), 2000.0f, distance, true), "the hole brush's ray cast still finds the ground there");
    }
    else if (frame == 31)
    {
        auto t = terrain();
        const Math::Vector3 above = base + Math::Vector3(180.3f, 500.0f, 180.2f);
        const auto physicsHit = Physics::Raycast(above, Math::Vector3(0.0f, -1.0f, 0.0f), 2000.0f);
        check(!physicsHit.hasHit || physicsHit.gameObject != object, "physics rays fall through holes");
        UndoLast();
        check(!t->GetData()->HasHoles(), "undo fills the hole");

        // Details
        TerrainData& data = *t->GetData();
        m_terrainEditor->m_brush.Radius = 20.0f;
        m_terrainEditor->m_brush.Strength = 1.0f;
        m_terrainEditor->m_brush.Hardness = 0.8f;
        stroke(TerrainEditor::Tool::Details, Math::Vector3(90.0f, 0.0f, 150.0f), 40);
        size_t count = 0;
        for (const auto& [model, poses] : data.Details)
        {
            count += poses.size();
        }
        check(count > 5, "the detail brush scatters meshes (" + std::to_string(count) + ")");
        bool spaced = true;
        for (const auto& [model, poses] : data.Details)
        {
            for (size_t i = 0; i < poses.size(); i++)
            {
                for (size_t j = i + 1; j < poses.size(); j++)
                {
                    const Math::Vector3 a = poses[i].GetPosition(), b = poses[j].GetPosition();
                    spaced &= (a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z) >= 1.5f * 1.5f - 0.01f;
                }
            }
        }
        check(spaced, "painted meshes keep their spacing");
        // Sculpting under them moves them with the ground
        const Math::Matrix first = data.Details.begin()->second.front();
        const float groundBefore = data.SampleHeight(first.GetPosition().x, first.GetPosition().z);
        m_terrainEditor->m_sculptMode = TerrainEditor::SculptMode::Raise;
        stroke(TerrainEditor::Tool::Sculpt, first.GetPosition(), 8);
        const Math::Matrix moved = data.Details.begin()->second.front();
        const float groundAfter = data.SampleHeight(moved.GetPosition().x, moved.GetPosition().z);
        check(std::fabs((moved.GetPosition().y - first.GetPosition().y) - (groundAfter - groundBefore)) < 0.01f && groundAfter > groundBefore,
            "painted meshes follow the sculpted ground");
        UndoLast();
        check(std::fabs(data.Details.begin()->second.front().GetPosition().y - first.GetPosition().y) < 0.001f, "undo puts them back too");

        // An inspector change replaces the component, the new one shares the loaded data
        const std::string before = Json(t->SaveComponent()).ToString();
        t->GetSettings().MacroVariation = 0.5f;
        AddUndoAction(UndoComponent::Changed(object, t.get(), before));
        TerrainData* dataBefore = t->GetData();
        UndoLast();
        auto restored = terrain();
        check(restored && restored.get() != t.get() && restored->GetData() == dataBefore && restored->GetSettings().MacroVariation != 0.5f,
            "undo of a settings change keeps the unsaved terrain");
    }
    else if (frame == 33)
    {
        auto t = terrain();
        TerrainData& data = *t->GetData();
        // Save and load the file
        check(data.Save(), "the terrain file is written");
        TerrainData loaded;
        const bool read = loaded.Load(data.File);
        check(read && loaded.Resolution == data.Resolution && loaded.Heights == data.Heights && loaded.Splat == data.Splat && loaded.Grass == data.Grass &&
            loaded.Holes == data.Holes && loaded.Details.size() == data.Details.size(), "the terrain file loads back the same");
        std::error_code error;
        std::filesystem::remove(IOManager::ProjectDirectory / data.File, error);

        // Raw height map round trip
        const std::filesystem::path raw = IOManager::ExecutableDirectory / "terraintest_height.r16";
        float low = 0.0f, high = 0.0f;
        check(TerrainTools::ExportRaw16(data, raw, low, high), "RAW export");
        TerrainData copy;
        copy.Create(256, 1.0f, 0.0f);
        check(TerrainTools::ImportRaw16(copy, raw, high - low, low), "RAW import");
        float worst = 0.0f;
        for (size_t i = 0; i < copy.Heights.size(); i++)
        {
            worst = std::max(worst, std::fabs(copy.Heights[i] - data.Heights[i]));
        }
        check(worst < (high - low) / 60000.0f + 0.001f, "the RAW round trip keeps the heights (" + std::to_string(worst) + " m)");
        std::filesystem::remove(raw, error);

        // Resize keeps the shape over the same size
        auto resized = TerrainTools::Resample(data, 512);
        check(resized->Resolution == 512 && std::fabs(resized->CellSize - 0.5f) < 1e-6f &&
            std::fabs(resized->SampleHeight(200.6f, 155.2f) - data.SampleHeight(100.3f, 77.6f)) < 0.25f &&
            resized->GetLayerWeight(200.6f, 155.2f, 0) == data.GetLayerWeight(100.3f, 77.6f, 0), "resizing to 512 cells keeps heights and paint");

        // Paint weights math
        float weights[TerrainData::MaxLayers] = { 0.5f, 0.5f, 0, 0, 0, 0, 0, 0 };
        TerrainTools::PaintLayer(weights, 5, 1.0f, 0.5f);
        uint32_t a = 0, b = 0;
        TerrainTools::PackWeights(weights, a, b);
        int sum = 0;
        for (int i = 0; i < 4; i++)
        {
            sum += (a >> (i * 8)) & 0xFF;
            sum += (b >> (i * 8)) & 0xFF;
        }
        check(sum == 255 && std::fabs(weights[5] - 0.5f) < 0.001f && std::fabs(weights[0] - 0.25f) < 0.001f, "PaintLayer shares the weights out");

        {
            // Packing shares the rounding out by the largest remainders: two layers at half a unit don't both round up
            uint32_t first = 0, second = 0;
            float w[TerrainData::MaxLayers] = { 0.5f / 255.0f, 0.5f / 255.0f, 254.0f / 255.0f, 0, 0, 0, 0, 0 };
            TerrainTools::PackWeights(w, first, second);
            check(((first >> 16) & 0xFFu) == 254 && (first & 0xFFFFu) != 0x0101u, "packing keeps the heaviest layer's share when small layers round");
        }

        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::None;
        look(Math::Vector3(-30.0f, 60.0f, -30.0f), Math::Vector3(128.0f, 0.0f, 128.0f));
    }
    else if (frame == 40)
    {
        shot("overview");
    }
    else if (frame == 44)
    {
        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::Layers;
    }
    else if (frame == 47)
    {
        shot("layers");
    }
    else if (frame == 50)
    {
        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::Lod;
    }
    else if (frame == 53)
    {
        shot("lod");
    }
    else if (frame == 56)
    {
        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::None;
        auto t = terrain();
        TerrainData& data = *t->GetData();
        // Close to the grass, the painted meshes and a hole
        m_terrainEditor->m_brush.Radius = 4.0f;
        stroke(TerrainEditor::Tool::Holes, Math::Vector3(110.0f, 0.0f, 120.0f), 2);
        m_terrainEditor->m_brush.Radius = 30.0f;
        m_terrainEditor->m_grassType = 0;
        stroke(TerrainEditor::Tool::Grass, Math::Vector3(115.0f, 0.0f, 110.0f), 30);
        const float ground = data.SampleHeight(100.0f, 95.0f);
        look(Math::Vector3(100.0f, ground + 1.8f, 95.0f), Math::Vector3(115.0f, data.SampleHeight(115.0f, 125.0f) + 0.5f, 125.0f));
    }
    else if (frame == 62)
    {
        check(TerrainRenderer::GetLastGrassBladeCount() > 1000, "grass blades are drawn near the camera (" + std::to_string(TerrainRenderer::GetLastGrassBladeCount()) + ")");
        check(TerrainRenderer::GetLastPatchCount() > 0, "terrain patches are drawn (" + std::to_string(TerrainRenderer::GetLastPatchCount()) + ")");
        shot("closeup");
    }
    else if (frame == 63)
    {
        // Grass at night under a spot light: every blade facing the lamp or not is lit (the foliage light model), no
        // speckle of black blades
        Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
        if (Light* sun = scene.GetSun())
        {
            spotTestSunAttenuation = sun->Attenuation;
            sun->Attenuation = 0.0f;
        }
        spotTestAmbient = scene.GetLightingSettings().AmbientLight;
        scene.GetLightingSettings().AmbientLight = Math::Vector4(0.0f, 0.0f, 0.0f, spotTestAmbient.w);
        spotTestFog = scene.GetLightingSettings().FogColor.w;
        scene.GetLightingSettings().FogColor.w = 0.0f;
        TerrainData& data = *terrain()->GetData();
        const Math::Vector3 lamp = base + Math::Vector3(101.0f, data.SampleHeight(101.0f, 99.0f) + 4.5f, 99.0f);
        const Math::Vector3 target = base + Math::Vector3(105.0f, data.SampleHeight(105.0f, 106.0f), 106.0f);
        spotTestLight = ObjectManager::GetInstance()->CreateObject("TerrainTest Spot");
        auto light = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(spotTestLight, Component::Type::Light));
        spotTestLight->AddComponent(light);
        light->GetLight()->Type = Light::LightType::Spot;
        light->SetColor(255, 230, 190);
        light->SetAttenuation(400.0f);
        light->SetConeAngles(20.0f, 32.0f);
        // Rows: x right, y up, z = the direction the light shines
        const Math::Vector3 front = (target - lamp).GetNormal();
        const Math::Vector3 right = Math::Vector3(0.0f, 1.0f, 0.0f).Cross(front).GetNormal();
        const Math::Vector3 up = front.Cross(right);
        Math::Matrix matrix;
        const Math::Vector3 rows[3] = { right, up, front };
        for (int row = 0; row < 3; row++)
        {
            matrix.data[row][0] = rows[row].x;
            matrix.data[row][1] = rows[row].y;
            matrix.data[row][2] = rows[row].z;
        }
        matrix.SetPosition(lamp);
        spotTestLight->SetWorldMatrix(matrix);
    }
    else if (frame == 66)
    {
        shot("grass_spot");
    }
    else if (frame == 68)
    {
        Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
        if (Light* sun = scene.GetSun())
        {
            sun->Attenuation = spotTestSunAttenuation;
        }
        scene.GetLightingSettings().AmbientLight = spotTestAmbient;
        if (spotTestLight)
        {
            ObjectManager::GetInstance()->Destroy(spotTestLight);
            spotTestLight = nullptr;
        }
        // The field from above in clear air with Field Variation at full: lush and yellowed patches on the blades and
        // on the ground under them
        spotTestFieldVariation = terrain()->GetGrassTypes()[0].FieldVariation;
        terrain()->GetGrassTypes()[0].FieldVariation = 1.0f;
        TerrainData& data = *terrain()->GetData();
        look(Math::Vector3(100.0f, data.SampleHeight(100.0f, 80.0f) + 14.0f, 80.0f), Math::Vector3(125.0f, data.SampleHeight(125.0f, 135.0f), 135.0f));
    }
    else if (frame == 71)
    {
        shot("grass_field");
    }
    else if (frame == 73)
    {
        // The same field with Distant Thickness: far blades at least 2 pixels wide
        spotTestThickness = terrain()->GetGrassTypes()[0].DistantThickness;
        terrain()->GetGrassTypes()[0].DistantThickness = 2.0f;
    }
    else if (frame == 75)
    {
        shot("grass_field_thick");
    }
    else if (frame == 77)
    {
        // Blades bent over sideways, low and close: without Face Camera the ones seen edge-on are lines, with it at 1
        // every blade shows its full width
        TerrainGrassType& grass = terrain()->GetGrassTypes()[0];
        grass.FieldVariation = spotTestFieldVariation;
        grass.DistantThickness = spotTestThickness;
        spotTestBend = grass.Bend;
        spotTestFaceCamera = grass.FaceCamera;
        grass.Bend = 1.0f;
        grass.FaceCamera = 0.0f;
        TerrainData& data = *terrain()->GetData();
        look(Math::Vector3(100.0f, data.SampleHeight(100.0f, 95.0f) + 0.6f, 95.0f), Math::Vector3(106.0f, data.SampleHeight(106.0f, 104.0f) + 0.2f, 104.0f));
    }
    else if (frame == 79)
    {
        shot("grass_edge_off");
    }
    else if (frame == 81)
    {
        terrain()->GetGrassTypes()[0].FaceCamera = 1.0f;
    }
    else if (frame == 83)
    {
        shot("grass_edge_on");
    }
    else if (frame == 85)
    {
        TerrainGrassType& grass = terrain()->GetGrassTypes()[0];
        grass.Bend = spotTestBend;
        grass.FaceCamera = spotTestFaceCamera;
    }
    else if (frame == 87)
    {
        // Ground details: layer 0's material lists a tiny mesh, the terrain scatters it around the camera where layer 0
        // is painted
        auto& layer = terrain()->GetLayers()[0];
        groundTestPreviousMaterial = layer.Material;
        auto material = std::make_shared<DefaultMaterial>();
        material->GetMaterialSettings().Color = Math::Vector4(0.45f, 0.42f, 0.38f, 1.0f);
        DefaultMaterial::GroundDetail pebble;
        pebble.Model = "Default Sphere";
        pebble.Density = 3.0f;
        pebble.ScaleMin = 0.06f;
        pebble.ScaleMax = 0.16f;
        material->GetGroundDetails().push_back(pebble);
        layer.Material = material;
        TerrainData& data = *terrain()->GetData();
        look(Math::Vector3(100.0f, data.SampleHeight(100.0f, 95.0f) + 1.8f, 95.0f), Math::Vector3(106.0f, data.SampleHeight(106.0f, 104.0f), 104.0f));
    }
    else if (frame == 90)
    {
        auto t = terrain();
        const auto& matrices = t->GetGroundDetailMatrices();
        check(!matrices.empty() && matrices.size() < 20000, "ground details are drawn around the camera (" + std::to_string(matrices.size()) + ")");
        // Only where layer 0 is painted (the terrain sits at base, unrotated)
        const TerrainData& data = *t->GetData();
        int outside = 0;
        float farthest = 0.0f;
        const Math::Vector3 camera = Render::GetCameraPosition();
        for (const Math::Matrix& matrix : matrices)
        {
            const Math::Vector3 local = matrix.GetPosition() - base;
            // As the terrain draws the layer (noise-moved, bilinear), which is what placement follows
            if (data.GetDrawnLayerWeight(local.x / data.CellSize, local.z / data.CellSize, 0) <= 0.0f)
            {
                outside++;
            }
            farthest = std::max(farthest, (matrix.GetPosition() - camera).Length());
        }
        check(outside == 0, "every ground detail is on ground painted with its layer (" + std::to_string(outside) + " outside)");
        check(farthest <= t->GetSettings().GroundDetailDistance + 0.5f, "ground details end at the ground detail distance (" + std::to_string(farthest) + " m)");
        groundTestMatrices = matrices;
        shot("ground_details");
    }
    else if (frame == 92)
    {
        // Far off the terrain: every cell leaves the pool
        look(Math::Vector3(-400.0f, 50.0f, -400.0f), Math::Vector3(-400.0f, 0.0f, -300.0f));
    }
    else if (frame == 95)
    {
        check(terrain()->GetGroundDetailCount() == 0, "no ground details far from the terrain");
        TerrainData& data = *terrain()->GetData();
        look(Math::Vector3(100.0f, data.SampleHeight(100.0f, 95.0f) + 1.8f, 95.0f), Math::Vector3(106.0f, data.SampleHeight(106.0f, 104.0f), 104.0f));
    }
    else if (frame == 98)
    {
        // Back again: the cells are filled anew with the same copies
        const auto& matrices = terrain()->GetGroundDetailMatrices();
        const bool same = matrices.size() == groundTestMatrices.size() &&
            std::equal(matrices.begin(), matrices.end(), groundTestMatrices.begin(), [](const Math::Matrix& a, const Math::Matrix& b)
            {
                return (a.GetPosition() - b.GetPosition()).Length() < 1e-3f;
            });
        check(same, "coming back, the pool fills the cells with the same ground details");
        // A material assigned to the detail's model shows on the next frame, without loading the scene again
        if (auto sphere = ResourceManager::GetInstance()->GetResource<Model>("Default Sphere", true))
        {
            groundTestModelMaterial = sphere->GetMaterials().empty() ? nullptr : sphere->GetMaterials()[0];
            auto red = std::make_shared<DefaultMaterial>();
            red->GetMaterialSettings().Color = Math::Vector4(0.8f, 0.15f, 0.1f, 1.0f);
            if (!sphere->GetMaterials().empty())
            {
                sphere->GetMaterials()[0] = red;
            }
        }
    }
    else if (frame == 100)
    {
        shot("ground_details_material");
    }
    else if (frame == 102)
    {
        if (auto sphere = ResourceManager::GetInstance()->GetResource<Model>("Default Sphere", true))
        {
            if (!sphere->GetMaterials().empty())
            {
                sphere->GetMaterials()[0] = groundTestModelMaterial;
            }
        }
        groundTestModelMaterial.reset();
        terrain()->GetLayers()[0].Material = groundTestPreviousMaterial;
        groundTestPreviousMaterial.reset();
        groundTestMatrices.clear();
        SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w = spotTestFog;
    }
    else if (frame == 104)
    {
        // Looking down at the hole, the brush next to it
        auto t = terrain();
        TerrainData& data = *t->GetData();
        const float ground = data.SampleHeight(110.0f, 120.0f);
        look(Math::Vector3(108.0f, ground + 13.0f, 109.0f), Math::Vector3(111.0f, ground, 120.0f));
        m_terrainEditor->m_tool = TerrainEditor::Tool::Paint;
        m_terrainEditor->m_pinBrush = true;
        m_terrainEditor->m_hitLocal = Math::Vector3(120.0f, data.SampleHeight(120.0f, 114.0f), 114.0f);
        m_terrainEditor->m_brush.Radius = 5.0f;
        m_terrainEditor->m_brush.Hardness = 0.4f;
    }
    else if (frame == 105)
    {
        shot("hole");
        m_terrainEditor->m_pinBrush = false;
        const float ground = terrain()->GetData()->SampleHeight(110.0f, 120.0f);
        look(Math::Vector3(110.0f, ground + 30.0f, 112.0f), Math::Vector3(110.0f, ground, 120.0f));
    }
    else if (frame == 108)
    {
        shot("topdown");
        // The GI bake's ray scene has the terrain (every second meter) and leaves the hole open
        auto t = terrain();
        TerrainData& data = *t->GetData();
        ProbeRayScene scene;
        {
            auto locked = Render::GetContext();
            scene.Build(Render::GetDevice(), locked.GetContext());
        }
        float hitT = 0.0f;
        bool backFace = false;
        const Math::Vector3 above = base + Math::Vector3(60.0f, 300.0f, 200.0f);
        const bool hit = scene.Trace(above, Math::Vector3(0.0f, -1.0f, 0.0f), 1000.0f, false, hitT, backFace);
        const float expected = above.y - (base.y + data.SampleHeight(60.0f, 200.0f));
        check(hit && std::fabs(hitT - expected) < 1.0f, "the GI ray scene has the terrain (" + std::to_string(hitT) + " vs " + std::to_string(expected) + ")");
        const Math::Vector3 overHole = base + Math::Vector3(110.0f, 300.0f, 120.0f);
        const bool holeHit = scene.Trace(overHole, Math::Vector3(0.0f, -1.0f, 0.0f), 1000.0f, false, hitT, backFace);
        check(!holeHit, "GI rays go through holes");
        scene.Release();
    }
    else if (frame == 110)
    {
        // A project terrain shader (the template: snow on the peaks)
        shaderPath = IOManager::ProjectDirectory / "__TerrainTestShader.hlsl";
        {
            std::ofstream file(shaderPath, std::ios::binary);
            file << Shader::TerrainTemplateSource();
        }
        auto shader = std::make_shared<Shader>();
        shader->Load(shaderPath);
        check(shader->GetPixelShader() != nullptr && !shader->LastCompileFailed(), "the terrain shader template compiles");
        check(shader->IsTerrainShader(), "it is recognised as a terrain shader");
        bool hasSnowTexture = false;
        for (const auto& slot : shader->GetTextures())
        {
            hasSnowTexture |= slot.Name == "SnowTexture";
        }
        check(hasSnowTexture && shader->FindParameter("SnowHeight") != nullptr, "its texture and parameters are reflected, the engine's terrain maps are not slots (" + std::to_string(shader->GetTextures().size()) + " slots)");
        if (!shader->GetError().empty())
        {
            Logger::Warning("TERRAINTEST shader messages: {}", shader->GetError());
        }
        auto t = terrain();
        t->SetShader(shader);
        float low, high;
        t->GetData()->GetHeightRange(low, high);
        t->GetShaderParameters()["SnowHeight"] = Math::Vector4(low + (high - low) * 0.6f, 0.0f, 0.0f, 0.0f);
        look(Math::Vector3(-30.0f, 60.0f, -30.0f), Math::Vector3(128.0f, 0.0f, 128.0f));
    }
    else if (frame == 116)
    {
        shot("shader");
    }
    else if (frame == 118)
    {
        // Big terrains: how long the whole terrain operations take (Debug builds are several times slower)
        const auto start = std::chrono::steady_clock::now();
        TerrainData big;
        big.Create(2048, 1.0f, 0.0f);
        const auto created = std::chrono::steady_clock::now();
        TerrainTools::NoiseSettings noise;
        TerrainTools::GenerateNoise(big, noise);
        const auto generated = std::chrono::steady_clock::now();
        TerrainTools::ApplyLayerRules(big, terrain()->GetLayers(), TerrainRect(), 1);
        const auto painted = std::chrono::steady_clock::now();
        auto ms = [](auto a, auto b) { return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count()); };
        Logger::Warning("TERRAINTEST timing 2048 cells: create {} ms, generate {} ms, auto paint {} ms", ms(start, created), ms(created, generated), ms(generated, painted));
        check(big.IsValid(), "a 2048 cell terrain can be created and generated");
    }
    else if (frame == 120)
    {
        // Painting another layer through grass that grows on layer 0, like a user removing grass with paint: a soft
        // brush dragged across the field at 60 fps
        auto t = terrain();
        t->SetShader(nullptr);
        TerrainData& data = *t->GetData();
        // Only the grass that grows on layer 0, the grass tests before painted the density map
        std::fill(data.Grass.begin(), data.Grass.end(), 0u);
        data.GrassChanged({ 0, 0, data.Resolution, data.Resolution });
        // Layer 0 everywhere, the grass type set up like a user's meadow
        std::fill(data.Splat[0].begin(), data.Splat[0].end(), 0xFFu);
        std::fill(data.Splat[1].begin(), data.Splat[1].end(), 0u);
        data.PaintChanged({ 0, 0, data.Resolution, data.Resolution });
        TerrainGrassType& grass = t->GetGrassTypes()[0];
        grass.Density = 52.0f;
        grass.DistantThickness = 4.0f;
        grass.Clumping = 0.0f;
        grass.HeightMax = 1.5f;
        grass.LayerDensity = 1.0f;
        grass.MaxDistance = 80.0f;
        t->GetSettings().GrassDistanceScale = 2.35f;
        m_terrainEditor->m_tool = TerrainEditor::Tool::Paint;
        m_terrainEditor->m_ruleBrush = false;
        m_terrainEditor->m_layer = 1;
        m_terrainEditor->m_brush.Radius = 5.0f;
        m_terrainEditor->m_brush.Strength = 0.5f;
        m_terrainEditor->m_hasHit = true;
        const Math::Vector3 from(100.0f, 0.0f, 112.0f);
        const Math::Vector3 to(124.0f, 0.0f, 112.0f);
        m_terrainEditor->m_hitLocal = from;
        m_terrainEditor->BeginStroke(*t, from);
        for (int i = 1; i <= 120; i++)
        {
            Math::Vector3 at = from + (to - from) * (i / 120.0f);
            at.y = data.SampleHeight(at.x, at.z);
            m_terrainEditor->m_hitLocal = at;
            m_terrainEditor->ApplyStroke(*t, at, 1.0f / 60.0f);
        }
        m_terrainEditor->EndStroke(*t);
        // One round dab, held still: the grass must go in a circle
        const Math::Vector3 dab(124.0f, data.SampleHeight(124.0f, 102.0f), 102.0f);
        m_terrainEditor->m_hitLocal = dab;
        m_terrainEditor->BeginStroke(*t, dab);
        for (int i = 1; i < 60; i++)
        {
            m_terrainEditor->ApplyStroke(*t, dab, 1.0f / 60.0f);
        }
        m_terrainEditor->EndStroke(*t);
        // Held for a second at strength 0.5: the middle is painted all the way, the falloff stays a soft edge. Cell
        // (127, 102)'s center is 3.54 m out, 71% of the radius (falloff 0.48 with hardness 0.4): layer 0 keeps about half.
        // The brush used to paint every cell it lingered over all the way, which left a hard rim around strokes (grass
        // cut off in straight lines along a drag)
        const float middle = data.GetLayerWeight(124.0f, 102.0f, 0);
        const float edge = data.GetLayerWeight(127.0f, 102.0f, 0);
        const float outside = data.GetLayerWeight(130.0f, 102.0f, 0);
        check(middle < 0.02f, "a held paint dab paints its middle all the way (layer 0 left " + std::to_string(middle) + ")");
        check(edge > 0.4f && edge < 0.65f, "the brush falloff stays soft however long the brush is held (layer 0 at 71% of the radius " + std::to_string(edge) + ")");
        check(outside > 0.99f, "outside the brush nothing changes (" + std::to_string(outside) + ")");
        const float ground = data.SampleHeight(112.0f, 112.0f);
        look(Math::Vector3(112.0f, ground + 22.0f, 100.0f), Math::Vector3(112.0f, ground, 113.0f));
        spotTestFog = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w;
        SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w = 0.0f;
    }
    else if (frame == 124)
    {
        shot("grass_paint_over");
        TerrainData& data = *terrain()->GetData();
        look(Math::Vector3(112.0f, data.SampleHeight(112.0f, 90.0f) + 2.5f, 90.0f), Math::Vector3(112.0f, data.SampleHeight(112.0f, 112.0f), 112.0f));
    }
    else if (frame == 127)
    {
        shot("grass_paint_over_low");
        // Painting the layer a grass grows on with a small hard brush onto bare ground: the grass must come up round
        auto t = terrain();
        TerrainData& data = *t->GetData();
        std::fill(data.Splat[0].begin(), data.Splat[0].end(), 0xFFu);
        std::fill(data.Splat[1].begin(), data.Splat[1].end(), 0u);
        data.PaintChanged({ 0, 0, data.Resolution, data.Resolution });
        TerrainGrassType& grass = t->GetGrassTypes()[0];
        grass.Layer = 1;
        grass.DistantThickness = 0.0f;
        grass.HeightMax = 0.5f;
        grass.HeightMin = 0.3f;
        m_terrainEditor->m_layer = 1;
        m_terrainEditor->m_paintOpacity = 1.0f;
        m_terrainEditor->m_brush.Radius = 3.0f;
        m_terrainEditor->m_brush.Strength = 1.0f;
        m_terrainEditor->m_brush.Hardness = 1.0f;
        for (int d = 0; d < 3; d++)
        {
            const Math::Vector3 dab(104.0f + d * 9.3f, data.SampleHeight(104.0f + d * 9.3f, 112.4f), 112.4f);
            m_terrainEditor->m_hitLocal = dab;
            m_terrainEditor->BeginStroke(*t, dab);
            for (int i = 1; i < 30; i++)
            {
                m_terrainEditor->ApplyStroke(*t, dab, 1.0f / 60.0f);
            }
            m_terrainEditor->EndStroke(*t);
        }
        // The grass VS reads the paint bilinearly, half a cell past each painted cell: the tile there must not be skipped
        bool reached = true;
        for (int z = 1; z < data.Resolution - 1 && reached; z++)
        {
            for (int x = 1; x < data.Resolution - 1 && reached; x++)
            {
                if (((data.Splat[0][static_cast<size_t>(z) * data.Resolution + x] >> 8) & 0xFF) == 0)
                {
                    continue;
                }
                for (int n = 0; n < 4; n++)
                {
                    const int nx = x + (n == 0 ? -1 : n == 1 ? 1 : 0);
                    const int nz = z + (n == 2 ? -1 : n == 3 ? 1 : 0);
                    reached &= data.GetGrassTileMax(nx / TerrainData::GrassTileCells, nz / TerrainData::GrassTileCells)[5] > 0;
                }
            }
        }
        check(reached, "grass tiles next to painted cells count them (layer grown grass isn't cut off at tile edges)");
        const float ground = data.SampleHeight(112.0f, 112.0f);
        look(Math::Vector3(113.0f, ground + 14.0f, 106.0f), Math::Vector3(113.0f, ground, 112.4f));
        SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w = 0.0f;
    }
    else if (frame == 131)
    {
        shot("grass_layer_dab");
        // The paint in colors: its outline must be the grass's (both read the map at TerrainPaintCell)
        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::Layers;
    }
    else if (frame == 134)
    {
        shot("grass_layer_dab_layers");
    }
    else if (frame == 136)
    {
        TerrainRenderer::GetDebugView() = TerrainRenderer::DebugView::None;
        SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings().FogColor.w = spotTestFog;
    }
    else if (frame == 138)
    {
        std::error_code error;
        std::filesystem::remove(shaderPath, error);
        // The terrain editor closes, the test terrain is deleted
        m_terrainEditor.reset();
        m_undoFloor = m_undoFloorBeforeTerrainEditor;
        Logger::Warning(failures == 0 ? "TERRAINTEST RESULT: ALL PASSED" : "TERRAINTEST RESULT: {} FAILED", failures);
        PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
    }
}
