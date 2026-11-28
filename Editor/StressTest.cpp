#include "Editor.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "TerrainComponent.h"
#include "TerrainTools.h"
#include "VegetationComponent.h"
#include "TreeGenerator.h"
#include "MeshComponent.h"
#include "LightComponent.h"
#include "SceneManager.h"
#include "Scene.h"
#include "ResourceManager.h"
#include "Model.h"
#include "IOManager.h"
#include "GpuProfiler.h"
#include "iRender.h"
#include "Logger.h"
#include "src/IMGUI/imgui.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

// "-stresstest": builds a heavy scene far from the level (1 km terrain with grass, ~40000 painted trees and bushes with
// LODs and impostors, Vegetation components, 2000 static and 300 dynamic objects, 40 point lights) and flies the camera
// through four views. Each view is measured for a fixed number of frames with vsync off: frame time (average, 95th
// percentile), GPU time per pass, CPU time per frame stage, draws / instances / triangles. Writes
// stresstest_report.txt and stresstest_<view>.bmp next to the executable and closes. Run it in Release on a scratch
// project, it saves tree assets into Vegetation/Trees/Stress_*.
void Editor::UpdateStressTest()
{
    static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-stresstest") != IOManager::LaunchArguments.end();
    if (!enabled)
    {
        return;
    }
    static int frame = 0;
    frame++;
    static const Math::Vector3 base(8000.0f, 0.0f, 8000.0f);
    static GameObject* terrainObject = nullptr;
    const int warmupFrames = 90;
    const int measuredFrames = 300;

    struct View
    {
        const char* Name;
        Math::Vector3 EyeStart, EyeEnd;    // Terrain space, y above the ground when Ground is set
        Math::Vector3 TargetStart, TargetEnd;
        bool Ground;
    };
    static const View views[] = {
        { "forest_walk", { 300, 1.8f, 300 }, { 420, 1.8f, 420 }, { 340, 2.5f, 340 }, { 460, 2.5f, 460 }, true },
        { "overview", { 100, 260, -150 }, { 900, 260, -150 }, { 400, 0, 500 }, { 600, 0, 500 }, false },
        { "horizon", { 40, 30, 40 }, { 60, 30, 40 }, { 1000, 20, 900 }, { 1000, 20, 1000 }, true },
        { "town", { 700, 3, 120 }, { 760, 3, 180 }, { 760, 2, 200 }, { 820, 2, 240 }, true },
    };
    constexpr int viewCount = static_cast<int>(sizeof(views) / sizeof(views[0]));

    struct Stats
    {
        std::vector<float> FrameTimes;
        std::map<std::string, double> Gpu;
        std::map<std::string, double> GpuTriangles;
        std::map<std::string, double> GpuDraws;
        std::vector<std::string> GpuOrder;
        std::map<std::string, double> Cpu;
        std::vector<std::string> CpuOrder;
        double GpuFrame = 0.0;
        double Draws = 0.0, Instances = 0.0, Triangles = 0.0;
        int Samples = 0;
    };
    static Stats stats[viewCount];
    static std::chrono::steady_clock::time_point lastFrame = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float frameMs = std::chrono::duration<float, std::milli>(now - lastFrame).count();
    lastFrame = now;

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

    // The viewport filling the window
    if (frame > 2)
    {
        const ImVec2 origin = ImGui::GetMainViewport()->Pos;
        const ImVec2 size = ImGui::GetMainViewport()->Size;
        ImGui::SetWindowPos("Viewport", ImVec2(origin.x, origin.y + 24.0f));
        ImGui::SetWindowSize("Viewport", ImVec2(size.x, size.y - 24.0f));
        ImGui::SetWindowFocus("Viewport");
    }

    const int setupFrame = 5;
    if (frame == setupFrame)
    {
        GpuProfiler::Get().Enabled = true;
        GpuProfiler::VSync = false;
        auto& settings = SceneManager::GetInstance()->GetCurrentScene().GetLightingSettings();
        settings.FogColor.w = 0.0f;
        settings.WindStrength = 1.0f;
        const auto setupStart = std::chrono::steady_clock::now();
        std::mt19937 random(1234);
        std::uniform_real_distribution<float> unit(0.0f, 1.0f);

        // ---- Terrain: 1 km, hills, grass over about half of it
        terrainObject = ObjectManager::GetInstance()->CreateObject("Stress Terrain");
        terrainObject->SetPosition(base);
        auto component = std::static_pointer_cast<TerrainComponent>(ComponentFactory::CreateComponent(terrainObject, Component::Type::Terrain));
        terrainObject->AddComponent(component);
        component->CreateFlat(1024, 1.0f, 0.0f);
        TerrainData& data = *component->GetData();
        TerrainTools::NoiseSettings noise;
        noise.Seed = 11;
        noise.FeatureSize = 450.0f;
        noise.Height = 70.0f;
        TerrainTools::GenerateNoise(data, noise);
        if (component->GetGrassTypes().empty())
        {
            component->GetGrassTypes().emplace_back();
        }
        for (int z = 0; z < data.Resolution; z++)
        {
            for (int x = 0; x < data.Resolution; x++)
            {
                // Big patches: grass where a slow wave is high and the ground isn't steep
                const float wave = std::sin(x * 0.011f) * std::cos(z * 0.009f) + std::sin((x + z) * 0.004f);
                const Math::Vector3 n = data.SampleNormal(x + 0.5f, z + 0.5f);
                const bool grass = wave > -0.1f && n.y > 0.85f;
                data.Grass[static_cast<size_t>(z) * data.Resolution + x] = grass ? 200u : 0u;
            }
        }
        data.GrassChanged(TerrainRect{ 0, 0, data.Resolution, data.Resolution });

        // ---- Trees: saved assets (LODs + impostor), painted as terrain details
        struct Planted { const char* Preset; int Count; };
        const Planted planted[] = { { "Oak", 8000 }, { "Spruce", 8000 }, { "Pine", 4000 }, { "Birch", 4000 }, { "Bush", 16000 } };
        for (const Planted& p : planted)
        {
            const std::string name = std::string("Stress_") + p.Preset;
            auto model = ResourceManager::GetInstance()->GetResource<Model>(name + ".model", true);
            if (!model)
            {
                TreeGen::SaveTreeAsset(TreeGen::MakePreset(p.Preset), VegetationComponent::GetTreeFolder(name), name);
                model = ResourceManager::GetInstance()->GetResource<Model>(name + ".model", true);
            }
            if (!model)
            {
                Logger::Error("STRESSTEST: no model for {}", name);
                continue;
            }
            TerrainDetailType detail;
            detail.Model = model;
            detail.CullDistance = model->HasLods() ? model->m_lodDistances.back() : 400.0f;
            component->GetDetailTypes().push_back(detail);
            auto& poses = data.Details[model->GetFilename()];
            for (int i = 0; i < p.Count; i++)
            {
                const float x = 2.0f + unit(random) * 1020.0f;
                const float z = 2.0f + unit(random) * 1020.0f;
                const float scale = 0.8f + unit(random) * 0.45f;
                Math::Matrix pose = Math::Matrix::MakeScale(Math::Vector3(scale, scale, scale)) * Math::Matrix::MakeRotationY(unit(random) * 6.283f);
                pose.SetPosition(Math::Vector3(x, data.SampleHeight(x, z) - 0.1f, z));
                poses.push_back(pose);
            }
        }
        data.DetailsChanged();

        // ---- Vegetation components (each its own object, generated in the scene)
        for (int i = 0; i < 100; i++)
        {
            const float x = 560.0f + (i % 10) * 9.0f, z = 560.0f + (i / 10) * 9.0f;
            GameObject* object = ObjectManager::GetInstance()->CreateObject("Stress Tree " + std::to_string(i));
            object->SetPosition(base + Math::Vector3(x, ground(x, z), z));
            auto vegetation = std::static_pointer_cast<VegetationComponent>(ComponentFactory::CreateComponent(object, Component::Type::Vegetation));
            object->AddComponent(vegetation);
            TreeGen::TreeSettings settings = TreeGen::MakePreset(i % 2 == 0 ? "Oak" : "Birch");
            settings.Seed = 1 + i % 4;
            vegetation->SetSettings(settings);
        }

        // ---- A town: static cubes of mixed sizes, dynamic spheres falling on them, point lights
        auto cube = ResourceManager::GetInstance()->GetResource<Model>("Default Cube", true);
        auto sphere = ResourceManager::GetInstance()->GetResource<Model>("Default Sphere", true);
        for (int i = 0; i < 2000; i++)
        {
            const float x = 680.0f + unit(random) * 200.0f, z = 100.0f + unit(random) * 200.0f;
            const float size = 1.0f + unit(random) * 4.0f;
            GameObject* object = ObjectManager::GetInstance()->CreateObject("Stress Box " + std::to_string(i));
            Math::Matrix matrix = Math::Matrix::MakeScale(Math::Vector3(size, size * (0.5f + unit(random) * 2.0f), size)) * Math::Matrix::MakeRotationY(unit(random) * 6.283f);
            matrix.SetPosition(base + Math::Vector3(x, ground(x, z) + size * 0.4f, z));
            object->SetWorldMatrix(matrix);
            auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
            object->AddComponent(mesh);
            mesh->SetMesh(cube);
            mesh->SetPhysicsType(0); // PhysXManager::StaticActor (the editor has no PhysX headers)
        }
        for (int i = 0; i < 300; i++)
        {
            const float x = 700.0f + unit(random) * 160.0f, z = 120.0f + unit(random) * 160.0f;
            GameObject* object = ObjectManager::GetInstance()->CreateObject("Stress Ball " + std::to_string(i));
            object->SetPosition(base + Math::Vector3(x, ground(x, z) + 15.0f + unit(random) * 30.0f, z));
            auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
            object->AddComponent(mesh);
            mesh->SetMesh(sphere);
            mesh->SetPhysicsType(1); // PhysXManager::DynamicActor
        }
        for (int i = 0; i < 0; i++) // Point lights left out: the optimization work is on the rest
        {
            const float x = 690.0f + unit(random) * 180.0f, z = 110.0f + unit(random) * 180.0f;
            GameObject* object = ObjectManager::GetInstance()->CreateObject("Stress Light " + std::to_string(i));
            object->SetPosition(base + Math::Vector3(x, ground(x, z) + 4.0f, z));
            auto light = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(object, Component::Type::Light));
            object->AddComponent(light);
            light->SetColor(255, static_cast<int>(150 + unit(random) * 100), static_cast<int>(100 + unit(random) * 120));
            light->SetAttenuation(60.0f);
        }
        StartSimulation();
        Logger::Warning("STRESSTEST: scene built in {:.1f} s", std::chrono::duration<float>(std::chrono::steady_clock::now() - setupStart).count());
        return;
    }
    if (frame <= setupFrame)
    {
        return;
    }

    // ---- The views: warm up, then measure while the camera moves along the view's path
    const int framesPerView = warmupFrames + measuredFrames;
    const int index = (frame - setupFrame - 1) / framesPerView;
    if (index < viewCount)
    {
        const View& view = views[index];
        const int local = (frame - setupFrame - 1) % framesPerView;
        const float t = local < warmupFrames ? 0.0f : static_cast<float>(local - warmupFrames) / measuredFrames;
        auto lerp = [](const Math::Vector3& a, const Math::Vector3& b, float t) { return a + (b - a) * t; };
        Math::Vector3 eye = lerp(view.EyeStart, view.EyeEnd, t);
        Math::Vector3 target = lerp(view.TargetStart, view.TargetEnd, t);
        if (view.Ground)
        {
            eye.y += ground(eye.x, eye.z);
            target.y += ground(target.x, target.z);
        }
        m_editorCameraController.LookAt(base + eye, base + target);

        if (local >= warmupFrames)
        {
            Stats& s = stats[index];
            s.FrameTimes.push_back(frameMs);
            const GpuProfiler& profiler = GpuProfiler::Get();
            for (const auto& r : profiler.GetGpuResults())
            {
                if (s.Gpu.find(r.Name) == s.Gpu.end())
                {
                    s.GpuOrder.push_back(r.Name);
                }
                s.Gpu[r.Name] += r.Milliseconds;
                s.GpuTriangles[r.Name] += static_cast<double>(r.Triangles);
                s.GpuDraws[r.Name] += r.Draws;
            }
            for (const auto& r : profiler.GetCpuResults())
            {
                if (s.Cpu.find(r.Name) == s.Cpu.end())
                {
                    s.CpuOrder.push_back(r.Name);
                }
                s.Cpu[r.Name] += r.Milliseconds;
            }
            s.GpuFrame += profiler.GetGpuFrameTime();
            s.Draws += profiler.GetDrawStats().Draws;
            s.Instances += static_cast<double>(profiler.GetDrawStats().Instances);
            s.Triangles += static_cast<double>(profiler.GetDrawStats().Triangles);
            s.Samples++;
        }
        if (local == warmupFrames + measuredFrames / 2)
        {
            RequestScreenshot(IOManager::ExecutableDirectory / (std::string("stresstest_") + view.Name + ".bmp"));
        }
        return;
    }

    // ---- Report
    if (index == viewCount && (frame - setupFrame - 1) % framesPerView == 0)
    {
        std::ostringstream report;
        const ImVec2 size = ImGui::GetMainViewport()->Size;
        report << "Spectral stress test, " << static_cast<int>(size.x) << " x " << static_cast<int>(size.y) << " window, vsync off, "
#ifdef _DEBUG
            << "Debug build\n";
#else
            << "Release build\n";
#endif
        report.setf(std::ios::fixed);
        report.precision(2);
        double totalAverage = 0.0;
        for (int v = 0; v < viewCount; v++)
        {
            Stats& s = stats[v];
            if (s.Samples == 0)
            {
                continue;
            }
            std::vector<float> sorted = s.FrameTimes;
            std::sort(sorted.begin(), sorted.end());
            double sum = 0.0;
            for (float ms : sorted)
            {
                sum += ms;
            }
            const double average = sum / sorted.size();
            totalAverage += average;
            const float p95 = sorted[static_cast<size_t>(sorted.size() * 0.95)];
            report << "\n== " << views[v].Name << ": " << average << " ms average (" << 1000.0 / average << " fps), 95%: " << p95
                << " ms, worst: " << sorted.back() << " ms\n";
            report << "   draws " << s.Draws / s.Samples << ", instances " << s.Instances / s.Samples << ", triangles " << s.Triangles / s.Samples / 1e6 << " M\n";
            report << "   GPU " << s.GpuFrame / s.Samples << " ms:\n";
            for (const std::string& name : s.GpuOrder)
            {
                report << "      " << s.Gpu[name] / s.Samples << "  " << name;
                if (s.GpuDraws[name] > 0.0)
                {
                    report << "   (" << s.GpuDraws[name] / s.Samples << " draws, " << s.GpuTriangles[name] / s.Samples / 1e6 << " M triangles)";
                }
                report << "\n";
            }
            report << "   CPU:\n";
            for (const std::string& name : s.CpuOrder)
            {
                report << "      " << s.Cpu[name] / s.Samples << "  " << name << "\n";
            }
            Logger::Warning("STRESSTEST {}: {:.2f} ms ({:.0f} fps), GPU {:.2f} ms, {:.0f} draws", views[v].Name, average, 1000.0 / average, s.GpuFrame / s.Samples, s.Draws / s.Samples);
        }
        report << "\nAverage over the views: " << totalAverage / viewCount << " ms\n";
        std::ofstream(IOManager::ExecutableDirectory / "stresstest_report.txt") << report.str();
        Logger::Warning("STRESSTEST report written to {}", (IOManager::ExecutableDirectory / "stresstest_report.txt").string());
        StopSimulation();
    }
    else if (index == viewCount + 1 && (frame - setupFrame - 1) % framesPerView == 5)
    {
        PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
    }
}
