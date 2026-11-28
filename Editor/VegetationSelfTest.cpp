#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "VegetationComponent.h"
#include "TreeGenerator.h"
#include "TerrainComponent.h"
#include "TerrainTools.h"
#include "NavigationManager.h"
#include "NavMeshBoundsComponent.h"
#include "TerrainEditor.h"
#include "SceneManager.h"
#include "Scene.h"
#include "ResourceManager.h"
#include "Model.h"
#include "Mesh.h"
#include "IOManager.h"
#include "iRender.h"
#include "Logger.h"
#include "iPhysics.h"
#include <filesystem>
#include <functional>

// "-vegetationtest": grows every tree preset next to each other on a test terrain far from the level, checks their
// LODs, saves three as assets (model with LODs + impostor, materials, textures), reads one back, paints a forest of
// them with the terrain's detail batches and takes screenshots near, far, in snow, rain and a storm. Saves
// vegetationtest_<view>.bmp next to the executable, deletes the test assets and closes the editor
void Editor::UpdateVegetationSelfTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-vegetationtest") != IOManager::LaunchArguments.end();
    if (!enabled)
    {
        return;
    }
    static int frame = 0;
    static int failures = 0;
    static GameObject* terrainObject = nullptr;
    static std::vector<GameObject*> trees;
    static std::vector<GameObject*> otherObjects;
    static std::vector<std::string> savedAssets;
    static std::vector<std::string> extraFolders;
    static Scene::LightingSettings weatherBefore;
    frame++;
    auto check = [](bool condition, const std::string& description)
    {
        if (condition) Logger::Warning("VEGETATIONTEST PASS: {}", description);
        else { failures++; Logger::Error("VEGETATIONTEST FAIL: {}", description); }
    };
    static const Math::Vector3 base(5000.0f, 0.0f, 5000.0f);
    auto shot = [](const std::string& name)
    {
        Editor::GetInstance()->RequestScreenshot(IOManager::ExecutableDirectory / ("vegetationtest_" + name + ".bmp"));
    };
    auto terrain = [&]() { return terrainObject ? terrainObject->GetComponentOfType<TerrainComponent>() : nullptr; };
    auto ground = [&](float x, float z)
    {
        float height = 0.0f;
        if (auto t = terrain())
        {
            t->GetHeightAt(base + Math::Vector3(x, 0.0f, z), height);
        }
        return height;
    };
    auto look = [&](const Math::Vector3& eye, const Math::Vector3& target)
    {
        m_editorCameraController.LookAt(base + eye, base + target);
    };
    auto& weather = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
    const auto& presets = TreeGen::GetPresetNames();

    // The viewport filling the window
    if (frame > 10)
    {
        const ImVec2 origin = ImGui::GetMainViewport()->Pos;
        const ImVec2 size = ImGui::GetMainViewport()->Size;
        ImGui::SetWindowPos("Viewport", ImVec2(origin.x, origin.y + 24.0f));
        ImGui::SetWindowSize("Viewport", ImVec2(size.x, size.y - 24.0f));
        ImGui::SetWindowFocus("Viewport");
    }

    if (frame == 20)
    {
        weatherBefore = weather;
        weather.WindStrength = 1.0f;
        weather.Snow = 0.0f;
        weather.Wetness = 0.0f;
        weather.FogColor.w = 0.0f; // Clear air, the trees are what is looked at

        terrainObject = ObjectManager::GetInstance()->CreateObject("VegetationTestTerrain");
        terrainObject->SetPosition(base);
        auto component = std::static_pointer_cast<TerrainComponent>(ComponentFactory::CreateComponent(terrainObject, Component::Type::Terrain));
        terrainObject->AddComponent(component);
        component->CreateFlat(256, 1.0f, 0.0f);
        TerrainTools::NoiseSettings noise;
        noise.Seed = 3;
        noise.FeatureSize = 120.0f;
        noise.Height = 6.0f;
        TerrainTools::GenerateNoise(*component->GetData(), noise);
        component->GetData()->AllChanged();

        // Segments: grow towards -x (the corner moves), heights carry over, the seam matches, empty squares aren't drawn,
        // removing the square crops the grid back
        {
            const TerrainData& before = *component->GetData();
            int shiftX = 0, shiftZ = 0;
            auto grown = TerrainTools::AddSegment(before, -1, 0, shiftX, shiftZ);
            const int S = TerrainTools::SegmentCells;
            check(grown && grown->Resolution == 384 && shiftX == -1 && shiftZ == 0 && TerrainTools::CountSegments(*grown) == 5,
                "a square added towards -x grows the grid to 3 x 3 squares and moves the corner");
            if (grown)
            {
                bool same = true, seam = true;
                for (int i = 0; i <= 256; i += 16)
                {
                    same &= std::fabs(grown->GetHeight(S + i, i) - before.GetHeight(i, i)) < 1e-4f;
                    seam &= std::fabs(grown->GetHeight(S, i) - before.GetHeight(0, i)) < 1e-4f;
                }
                check(same, "the old heights are where they were");
                check(seam && std::fabs(grown->GetHeight(S - 40, 60) - before.GetHeight(0, 60)) < 0.5f, "the new square continues the edge without a seam");
                const int node = (2 * S + 8) / TerrainData::PatchQuads;
                check(grown->IsNodeEmpty(0, 1, node) && !grown->IsNodeEmpty(0, 1, 1), "patches of missing squares aren't drawn");
                auto shrunk = TerrainTools::RemoveSegment(*grown, 0, 0, shiftX, shiftZ);
                check(shrunk && shrunk->Resolution == 256 && shiftX == 1 && std::fabs(shrunk->GetHeight(10, 10) - before.GetHeight(10, 10)) < 1e-4f,
                    "removing the square crops the grid back");
            }
            // The test terrain gets a square to the east for real
            auto east = TerrainTools::AddSegment(before, 2, 0, shiftX, shiftZ);
            check(east && shiftX == 0 && TerrainTools::SegmentExists(*east, 2, 0) && !TerrainTools::SegmentExists(*east, 2, 1), "a square added towards +x");
            if (east)
            {
                component->SetData(east);
            }
        }

        // The navmesh bakes on the terrain: across the seam to the added square, not over the square it doesn't have
        {
            GameObject* boundsObject = ObjectManager::GetInstance()->CreateObject("VegetationTest NavBounds");
            boundsObject->SetPosition(base + Math::Vector3(280.0f, 5.0f, 110.0f));
            auto bounds = std::static_pointer_cast<NavMeshBoundsComponent>(ComponentFactory::CreateComponent(boundsObject, Component::Type::NavMeshBounds));
            boundsObject->AddComponent(bounds);
            bounds->SetSize(Math::Vector3(60.0f, 60.0f, 100.0f));
            otherObjects.push_back(boundsObject);
            const bool baked = NavigationManager::GetInstance()->Bake();
            check(baked && NavigationManager::GetInstance()->GetPolygonCount() > 0, "the navmesh bakes on the terrain (" + std::to_string(NavigationManager::GetInstance()->GetPolygonCount()) + " polygons)");
            const Math::Vector3 onSeam = base + Math::Vector3(256.0f, ground(256.0f, 80.0f), 80.0f);
            const Math::Vector3 onNewSquare = base + Math::Vector3(290.0f, ground(290.0f, 80.0f), 80.0f);
            const Math::Vector3 overMissing = base + Math::Vector3(290.0f, ground(290.0f, 120.0f), 150.0f);
            check(NavigationManager::GetInstance()->IsPointOnNavMesh(onSeam, 1.0f) && NavigationManager::GetInstance()->IsPointOnNavMesh(onNewSquare, 1.0f),
                "the navmesh covers the seam and the added square");
            check(!NavigationManager::GetInstance()->IsPointOnNavMesh(overMissing, 1.0f), "no navmesh where the terrain has no square");
        }

        // One of each preset in a row
        for (size_t i = 0; i < presets.size(); i++)
        {
            const float x = 30.0f + static_cast<float>(i) * 16.0f;
            const float z = 60.0f;
            GameObject* object = ObjectManager::GetInstance()->CreateObject("VegetationTest " + presets[i]);
            object->SetPosition(base + Math::Vector3(x, ground(x, z) - 0.05f, z));
            auto vegetation = std::static_pointer_cast<VegetationComponent>(ComponentFactory::CreateComponent(object, Component::Type::Vegetation));
            object->AddComponent(vegetation);
            vegetation->SetSettings(TreeGen::MakePreset(presets[i]));
            trees.push_back(object);
            auto model = vegetation->GetModel();
            check(model && model->HasLods(), presets[i] + ": the model has LODs");
            if (model && model->HasLods())
            {
                int triangles[3] = {};
                for (int lod = 0; lod < 3; lod++)
                {
                    std::function<void(const SubMesh&)> count = [&](const SubMesh& subMesh)
                    {
                        if (subMesh.m_mesh)
                        {
                            triangles[lod] += static_cast<int>(subMesh.m_mesh->indices32.size() / 3);
                        }
                        for (const SubMesh& child : subMesh.m_submeshes)
                        {
                            count(child);
                        }
                    };
                    count(model->GetLodRoot(lod));
                }
                Logger::Warning("VEGETATIONTEST {}: {} / {} / {} triangles, {:.1f} m high", presets[i], triangles[0], triangles[1], triangles[2],
                    model->GetBoundingBoxMax().y);
                check(triangles[0] > 1000 && triangles[1] < triangles[0] && triangles[2] < triangles[1], presets[i] + ": every LOD has fewer triangles");
                check(model->SelectLod(5.0f, 1.0f) == 0 && model->SelectLod(1e6f, 1.0f) == -1, presets[i] + ": near = LOD 0, very far = not drawn");
                check(model->SelectLod(model->m_lodDistances[0] * 1.5f, 2.0f) == 0 && model->SelectLod(model->m_lodDistances[0] * 0.9f, 0.5f) > 0,
                    presets[i] + ": bigger copies switch later");
                // Cross fade: at each switch distance two LODs are drawn, away from it only one
                bool fades = true;
                for (int lod = 0; lod + 1 < model->GetLodCount(); lod++)
                {
                    const float at = model->m_lodDistances[lod];
                    int drawn = 0, drawnAway = 0;
                    for (int l = 0; l < model->GetLodCount(); l++)
                    {
                        drawn += at >= model->GetLodDrawStart(l, 1.0f) && at < model->GetLodDrawEnd(l, 1.0f) ? 1 : 0;
                        const float away = at * 0.8f;
                        drawnAway += away >= model->GetLodDrawStart(l, 1.0f) && away < model->GetLodDrawEnd(l, 1.0f) ? 1 : 0;
                    }
                    fades &= drawn == 2 && drawnAway == 1;
                }
                check(fades, presets[i] + ": neighbouring LODs overlap only around their switch distance");
            }
        }
        look(Math::Vector3(70.0f, ground(70.0f, 20.0f) + 4.0f, 20.0f), Math::Vector3(70.0f, ground(70.0f, 60.0f) + 6.0f, 60.0f));

        // Own textures: a red bark file and a leaf texture with a separate opacity map replace the generated ones
        {
            const auto folder = IOManager::ProjectDirectory / "Vegetation" / "Trees" / "__VegTest_Textures";
            std::filesystem::create_directories(folder);
            TreeGen::Image red, leaf, opacity;
            red.Resize(64, 32);
            leaf.Resize(32, 32);
            opacity.Resize(32, 32);
            for (size_t i = 0; i < red.Pixels.size(); i += 4) { red.Pixels[i] = 200; red.Pixels[i + 3] = 255; }
            for (size_t i = 0; i < leaf.Pixels.size(); i += 4) { leaf.Pixels[i + 1] = 180; leaf.Pixels[i + 3] = 255; }
            for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) opacity.At(x, y)[0] = x < 16 ? 255 : 0;
            TreeGen::WriteTga(folder / "__vegtest_bark.tga", red);
            TreeGen::WriteTga(folder / "__vegtest_leaf.tga", leaf);
            TreeGen::WriteTga(folder / "__vegtest_opacity.tga", opacity);
            TreeGen::TreeSettings settings = TreeGen::MakePreset("Oak");
            settings.TextureSize = 256;
            settings.BarkAlbedoFile = "__vegtest_bark.tga";
            settings.LeafAlbedoFile = "__vegtest_leaf.tga";
            settings.LeafOpacityFile = "__vegtest_opacity.tga";
            TreeGen::TreeTextures textures;
            TreeGen::GenerateTextures(settings, textures);
            check(textures.BarkAlbedo.Width == 64 && textures.BarkAlbedo.At(10, 10)[0] == 200, "a bark file replaces the generated bark");
            check(textures.LeafAlbedo.Width == 32 && textures.LeafAlbedo.At(4, 4)[3] == 255 && textures.LeafAlbedo.At(28, 4)[3] == 0,
                "a leaf file takes its cut out from the opacity map");
            extraFolders.push_back("__VegTest_Textures");
        }
    }
    else if (frame == 24)
    {
        shot("row");
    }
    else if (frame >= 25 && frame < 25 + static_cast<int>(presets.size()) * 5)
    {
        // Each preset close up: camera at frame 25 + 5i, screenshot four frames later
        const int i = (frame - 25) / 5;
        const float x = 30.0f + i * 16.0f;
        auto model = trees[i]->GetComponentOfType<VegetationComponent>()->GetModel();
        const float height = model ? model->GetBoundingBoxMax().y : 10.0f;
        if ((frame - 25) % 5 == 0)
        {
            look(Math::Vector3(x, ground(x, 60.0f - height * 1.25f) + height * 0.4f, 60.0f - height * 1.25f), Math::Vector3(x, ground(x, 60.0f) + height * 0.5f, 60.0f));
        }
        else if ((frame - 25) % 5 == 4)
        {
            std::string name = presets[i];
            std::replace(name.begin(), name.end(), ' ', '_');
            shot("tree_" + name);
        }
    }
    else if (frame == 26 + static_cast<int>(presets.size()) * 5)
    {
        // Assets: model + LODs + impostor, materials and textures written, the model reads back with its LODs
        for (const char* preset : { "Oak", "Spruce", "Bush" })
        {
            const auto it = std::find(presets.begin(), presets.end(), preset);
            auto vegetation = trees[it - presets.begin()]->GetComponentOfType<VegetationComponent>();
            const std::string name = std::string("__VegTest_") + preset;
            const std::string file = vegetation->SaveAsset(name);
            check(!file.empty(), std::string(preset) + ": the tree asset is saved");
            if (file.empty())
            {
                continue;
            }
            savedAssets.push_back(name);
            const auto folder = VegetationComponent::GetTreeFolder(name);
            bool allFiles = true;
            for (const std::string& part : { std::string(".model"), std::string("_Bark.material"), std::string("_Leaves.material"), std::string("_Impostor.material"),
                std::string("_BarkAlbedo.tga"), std::string("_LeafAlbedo.tga"), std::string("_ImpostorAlbedo.tga"), std::string("_ImpostorNormal.tga") })
            {
                allFiles &= std::filesystem::exists(folder / (name + part));
            }
            check(allFiles, std::string(preset) + ": model, materials and textures are on disk");
            Model loaded;
            loaded.Load(folder / file);
            check(loaded.HasLods() && loaded.GetLodCount() == 4 && loaded.GetMaterials().size() == 3, std::string(preset) + ": the saved model reads back with 3 LODs and the impostor");
            check(vegetation->GetModel() && vegetation->GetModel()->GetFilename() == file, std::string(preset) + ": the component draws the saved asset");
        }

        // A forest on the terrain with the detail batches: trees over the back of the terrain, bushes between them
        auto t = terrain();
        TerrainData& data = *t->GetData();
        uint32_t random = 12345;
        auto next = [&random]() { random = random * 1664525u + 1013904223u; return (random >> 8) / 16777216.0f; };
        for (const std::string& name : savedAssets)
        {
            auto model = ResourceManager::GetInstance()->GetResource<Model>(name + ".model", true);
            check(model != nullptr, name + ": the resource manager finds the saved model");
            if (!model)
            {
                continue;
            }
            TerrainDetailType detail;
            detail.Model = model;
            detail.CullDistance = model->m_lodDistances.back();
            t->GetDetailTypes().push_back(detail);
            const bool bush = name.find("Bush") != std::string::npos;
            auto& poses = data.Details[model->GetFilename()];
            for (int i = 0; i < (bush ? 400 : 260); i++)
            {
                const float x = 4.0f + next() * 248.0f;
                const float z = 90.0f + next() * 162.0f;
                const float scale = 0.8f + next() * 0.45f;
                Math::Matrix pose = Math::Matrix::MakeScale(Math::Vector3(scale, scale, scale)) * Math::Matrix::MakeRotationY(next() * 6.283f);
                pose.SetPosition(Math::Vector3(x, data.SampleHeight(x, z) - 0.1f, z));
                poses.push_back(pose);
            }
        }
        data.DetailsChanged();
        look(Math::Vector3(128.0f, ground(128.0f, 70.0f) + 3.0f, 70.0f), Math::Vector3(128.0f, ground(128.0f, 140.0f) + 6.0f, 140.0f));
    }
    else if (frame == 58)
    {
        shot("forest_inside");
        // The oak's bark up close
        look(Math::Vector3(30.0f, ground(30.0f, 57.0f) + 1.6f, 57.0f), Math::Vector3(30.0f, ground(30.0f, 60.0f) + 1.4f, 60.0f));
    }
    else if (frame == 62)
    {
        shot("bark");
        look(Math::Vector3(128.0f, 70.0f, -260.0f), Math::Vector3(128.0f, 0.0f, 170.0f));
    }
    else if (frame == 66)
    {
        shot("forest_far");
        // The oak up close: bark, leaves, shading of the crown
        look(Math::Vector3(24.0f, ground(24.0f, 50.0f) + 2.5f, 50.0f), Math::Vector3(30.0f, ground(30.0f, 60.0f) + 5.0f, 60.0f));
    }
    else if (frame == 70)
    {
        shot("oak_close");
        look(Math::Vector3(70.0f, ground(70.0f, 20.0f) + 4.0f, 20.0f), Math::Vector3(70.0f, ground(70.0f, 60.0f) + 6.0f, 60.0f));
        weather.Snow = 0.85f;
    }
    else if (frame == 74)
    {
        shot("snow");
        weather.Snow = 0.0f;
        weather.Wetness = 1.0f;
    }
    else if (frame == 78)
    {
        shot("rain");
        weather.Wetness = 0.0f;
        weather.WindStrength = 3.0f;
        weather.WindGustiness = 1.0f;
    }
    else if (frame == 90)
    {
        shot("storm");
        weather.WindStrength = 1.0f;
        weather.WindGustiness = 0.5f;
        // The same forest view with every saved tree as its impostor (LOD distances scaled way down)
        Model::LodBias = 0.02f;
        terrain()->GetData()->DetailsChanged();
        look(Math::Vector3(128.0f, ground(128.0f, 70.0f) + 3.0f, 70.0f), Math::Vector3(128.0f, ground(128.0f, 140.0f) + 6.0f, 140.0f));
    }
    else if (frame == 96)
    {
        shot("impostors");
        Model::LodBias = 0.25f;
        terrain()->GetData()->DetailsChanged();
    }
    else if (frame == 102)
    {
        shot("lod_far");
        Model::LodBias = 1.0f;

        // Painted details collide while playing: a tree's trunk stops a ray from the side, a bush lets it through
        // (Auto collision), and nothing is left after the reset
        auto t = terrain();
        const auto posesOf = [&](const std::string& name) -> const std::vector<Math::Matrix>*
        {
            auto model = ResourceManager::GetInstance()->GetResource<Model>(name + ".model", true);
            auto it = model ? t->GetData()->Details.find(model->GetFilename()) : t->GetData()->Details.end();
            return it != t->GetData()->Details.end() && !it->second.empty() ? &it->second : nullptr;
        };
        const auto sideRay = [&](const Math::Matrix& pose, float height, float distance, float aside = 0.0f)
        {
            const Math::Vector3 foot = pose.GetPosition() + base;
            return Physics::Raycast(foot + Math::Vector3(-distance, height, aside), Math::Vector3(1.0f, 0.0f, 0.0f), distance);
        };
        const auto* oaks = posesOf("__VegTest_Oak");
        const auto* bushes = posesOf("__VegTest_Bush");
        check(oaks && bushes, "the painted oaks and bushes are found for the collision test");
        if (oaks && bushes)
        {
            check(!sideRay((*oaks)[0], 1.2f, 4.0f).hasHit, "painted trees have no collision while editing");
            t->Start();
            const Physics::RaycastHit trunk = sideRay((*oaks)[0], 1.2f, 4.0f);
            check(trunk.hasHit && trunk.gameObject == terrainObject && trunk.distance > 3.0f && trunk.distance < 3.95f,
                "a painted tree's trunk stops a ray while playing (hit at " + std::to_string(4.0f - trunk.distance) + " m from its center)");
            // 2 m beside the trunk at crown height, which a convex hull of the whole tree would block
            const Physics::RaycastHit crown = sideRay((*oaks)[0], 5.0f, 4.0f, 2.0f);
            check(!crown.hasHit || crown.gameObject != terrainObject || crown.distance > 3.9f, "the leaves around the trunk don't block");
            const Physics::RaycastHit bush = sideRay((*bushes)[0], 0.6f, 1.2f);
            check(!bush.hasHit || bush.gameObject != terrainObject, "a painted bush can be walked through");
            t->Reset();
            check(!sideRay((*oaks)[0], 1.2f, 4.0f).hasHit, "the detail collision is gone after play stops");
        }
    }
    else if (frame == 104)
    {
        // The segment tool: the terrain's squares and the + squares around it, seen from above
        OpenTerrainEditor(terrain().get());
        m_terrainEditor->m_tool = TerrainEditor::Tool::Segments;
        look(Math::Vector3(190.0f, 420.0f, -260.0f), Math::Vector3(190.0f, 0.0f, 128.0f));
    }
    else if (frame == 110)
    {
        shot("segments");
    }
    else if (frame == 112)
    {
        m_terrainEditor.reset();
        m_undoFloor = m_undoFloorBeforeTerrainEditor;
    }
    else if (frame == 114)
    {
        // Clean up: the test trees, the terrain and the asset files
        weather = weatherBefore;
        for (GameObject* object : trees)
        {
            ObjectManager::GetInstance()->Destroy(object);
        }
        trees.clear();
        for (GameObject* object : otherObjects)
        {
            ObjectManager::GetInstance()->Destroy(object);
        }
        otherObjects.clear();
        if (terrainObject)
        {
            ObjectManager::GetInstance()->Destroy(terrainObject);
            terrainObject = nullptr;
        }
    }
    else if (frame == 116)
    {
        for (const auto* names : { &savedAssets, &extraFolders })
        {
            for (const std::string& name : *names)
            {
                std::error_code error;
                std::filesystem::remove_all(VegetationComponent::GetTreeFolder(name), error);
            }
        }
        Logger::Warning(failures == 0 ? "VEGETATIONTEST RESULT: ALL PASSED" : "VEGETATIONTEST RESULT: {} FAILED", failures);
        PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
    }
}
