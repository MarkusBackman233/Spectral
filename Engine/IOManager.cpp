#include "IOManager.h"
#include "QuixelImport.h"
#include <iostream>
#include "Mesh.h"
#include "iRender.h"
#include "ObjectManager.h"
#include "Logger.h"
#include "Matrix.h"
#include <filesystem>
#include "ComponentFactory.h"
#include <ppltasks.h>
#include "StringUtils.h"
#include "SceneManager.h"
#include "RenderManager.h"
#include "Texture.h"
#include "DefaultMaterial.h"
#include "Editor.h"

#include "MeshComponent.h"
#include "EditorUtils.h"
#include "DefaultAssets.h"
#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp\scene.h>
#include <assimp/config.h>

#include <algorithm>
#include <execution>

#include "EditorCameraController.h"
#include "ProjectBrowserManager.h"

#include "AudioManager.h"
#include "ResourceManager.h"
#include <rapidjson/prettywriter.h>
#include "LightComponent.h"
#include "Light.h"
#include "MathFunctions.h"
#include "Model.h"
#include "AnimatorComponent.h"
#include "TerrainComponent.h"
#include "NavigationManager.h"
#include <set>
#include <map>
#include <functional>
std::string IOManager::IniFailedToFindItem = "NotFound";

std::string IOManager::ProjectName = "";
bool IOManager::GameMode = false;
std::string IOManager::CurrentSceneName = "asd";
std::vector<std::string> IOManager::LaunchArguments;

std::filesystem::path IOManager::ProjectDirectory = "";
std::filesystem::path IOManager::ExecutableDirectory = "";

std::array<IOManager::IOResourceData, static_cast<uint8_t>(ResourceType::Num)> IOManager::IOResources
{
    IOManager::IOResourceData{
        .Folder = "Models",
        .SpectralExtension = {".model"},
        .SupportedExtensions = { ".fbx" ,".blend", ".obj", ".gltf", ".glb" }
    },
    IOManager::IOResourceData{
        .Folder = "Textures",
        .SpectralExtension = {},
        .SupportedExtensions = { ".dds" ,".png" ,".jpg", ".jpeg", ".tga", ".hdr" }
    },
    IOManager::IOResourceData{
        .Folder = "Audio",
        .SpectralExtension = ".wav",
        .SupportedExtensions = { ".wav" }
    },
    IOManager::IOResourceData{
        .Folder = "Scenes",
        .SpectralExtension = ".scene",
        .SupportedExtensions = { ".scene" }
    },
    IOManager::IOResourceData{
        .Folder = "Scripts",
        .SpectralExtension = { ".lua" },
        .SupportedExtensions = { ".lua" }
    },
    IOManager::IOResourceData{
        .Folder = "Materials",
        .SpectralExtension = ".material",
        .SupportedExtensions = { ".material" }
    },
    IOManager::IOResourceData{
        .Folder = "Prefabs",
        .SpectralExtension = ".prefab",
        .SupportedExtensions = { ".prefab" }
    },
    IOManager::IOResourceData{
        .Folder = "Animations",
        .SpectralExtension = ".anim",
        .SupportedExtensions = { ".anim" }
    },
    IOManager::IOResourceData{
        .Folder = "Shaders",
        .SpectralExtension = ".hlsl",
        .SupportedExtensions = { ".hlsl" }
    },
    IOManager::IOResourceData{
        .Folder = "Effects",
        .SpectralExtension = ".vfx",
        .SupportedExtensions = { ".vfx" }
    },
};
static_assert(static_cast<size_t>(ResourceType::Num) == 10, "Every resource type needs an entry in IOResources");




void IOManager::SetExecutableDirectiory()
{
    WCHAR path[MAX_PATH];
    GetModuleFileName(NULL, path, MAX_PATH);
    IOManager::ExecutableDirectory = std::filesystem::path(path).parent_path();
}

bool IOManager::LoadProject(std::optional<std::string> forceProject /*= std::nullopt*/)
{
    SetExecutableDirectiory();
#ifdef EDITOR
    if (forceProject.has_value())
    {
        IOManager::ProjectDirectory = forceProject.value();
        IOManager::CollectProjectFiles();
        IOManager::LoadLastScene();
    }
    else
    {
        ProjectBrowserManager projectBrowserManager;// Will wait here until a project is selected and loaded;
        if (projectBrowserManager.HasLoadedProject() == false)
            return false;
    }
#else
    IOManager::ProjectDirectory = IOManager::ExecutableDirectory;
    IOManager::CollectProjectFiles();
    IOManager::LoadLastScene();
#endif

    Render::SetWindowSize(Math::Vector2i(1280, 720));
    Render::ShowWindow(true);

    return true;
}

namespace
{
    Math::Matrix ToMatrix(const aiMatrix4x4& aiMatrix)
    {
        // Assimp matrices are column major, the engine uses row vectors
        Math::Matrix matrix = *reinterpret_cast<const Math::Matrix*>(&aiMatrix);
        matrix.Transpose();
        return matrix;
    }

    bool SceneHasBones(const aiScene* scene)
    {
        for (unsigned int i = 0; i < scene->mNumMeshes; i++)
        {
            if (scene->mMeshes[i]->HasBones())
            {
                return true;
            }
        }
        return false;
    }

    void AddSkeletonNode(const aiNode* node, int32_t parent, Skeleton& skeleton)
    {
        const int32_t index = static_cast<int32_t>(skeleton.Nodes.size());
        skeleton.Nodes.push_back(SkeletonNode{ node->mName.C_Str(), parent, ToMatrix(node->mTransformation), -1 });
        for (unsigned int i = 0; i < node->mNumChildren; i++)
        {
            AddSkeletonNode(node->mChildren[i], index, skeleton);
        }
    }

    // Index of the node in the order AddSkeletonNode stores them, -1 if it is not below root
    int32_t FindNodeIndex(const aiNode* root, const aiNode* target, int32_t& counter)
    {
        const int32_t index = counter++;
        if (root == target)
        {
            return index;
        }
        for (unsigned int i = 0; i < root->mNumChildren; i++)
        {
            const int32_t found = FindNodeIndex(root->mChildren[i], target, counter);
            if (found >= 0)
            {
                return found;
            }
        }
        return -1;
    }

    // The whole node hierarchy is kept, animations can move nodes that are not bones
    void BuildSkeleton(const aiScene* scene, Skeleton& skeleton)
    {
        AddSkeletonNode(scene->mRootNode, -1, skeleton);

        for (unsigned int i = 0; i < scene->mNumMeshes; i++)
        {
            const aiMesh* mesh = scene->mMeshes[i];
            for (unsigned int j = 0; j < mesh->mNumBones; j++)
            {
                const aiBone* bone = mesh->mBones[j];
                const int32_t nodeIndex = skeleton.FindNode(bone->mName.C_Str());
                if (nodeIndex < 0)
                {
                    Logger::Error("Bone {} has no node in the skeleton", bone->mName.C_Str());
                    continue;
                }
                auto& node = skeleton.Nodes[nodeIndex];
                if (node.BoneIndex < 0)
                {
                    node.BoneIndex = static_cast<int32_t>(skeleton.BoneOffsets.size());
                    skeleton.BoneOffsets.push_back(ToMatrix(bone->mOffsetMatrix));
                }
            }
        }
    }

    std::string SanitizeFilename(std::string name)
    {
        const std::string invalidCharacters = "\\/:*?\"<>|. ";
        std::replace_if(name.begin(), name.end(), [&](char c) { return invalidCharacters.find(c) != std::string::npos; }, '_');
        return name;
    }

    // Returns the names of the created clips
    std::vector<std::string> ImportAnimations(const aiScene* scene, const std::filesystem::path& sourceFile, const std::filesystem::path& folder)
    {
        std::vector<std::string> clipNames;
        for (unsigned int i = 0; i < scene->mNumAnimations; i++)
        {
            const aiAnimation* animation = scene->mAnimations[i];
            const double ticksPerSecond = animation->mTicksPerSecond > 0.0 ? animation->mTicksPerSecond : 25.0;
            const auto ToSeconds = [ticksPerSecond](double ticks) { return static_cast<float>(ticks / ticksPerSecond); };

            auto clip = std::make_shared<AnimationClip>();
            clip->m_duration = ToSeconds(animation->mDuration);
            for (unsigned int j = 0; j < animation->mNumChannels; j++)
            {
                const aiNodeAnim* nodeAnim = animation->mChannels[j];
                AnimationClip::Channel& channel = clip->m_channels.emplace_back();
                channel.NodeName = nodeAnim->mNodeName.C_Str();
                for (unsigned int k = 0; k < nodeAnim->mNumPositionKeys; k++)
                {
                    const auto& key = nodeAnim->mPositionKeys[k];
                    channel.Positions.push_back({ ToSeconds(key.mTime), Math::Vector3(key.mValue.x, key.mValue.y, key.mValue.z) });
                }
                for (unsigned int k = 0; k < nodeAnim->mNumRotationKeys; k++)
                {
                    const auto& key = nodeAnim->mRotationKeys[k];
                    channel.Rotations.push_back({ ToSeconds(key.mTime), Math::Vector4(key.mValue.x, key.mValue.y, key.mValue.z, key.mValue.w) });
                }
                for (unsigned int k = 0; k < nodeAnim->mNumScalingKeys; k++)
                {
                    const auto& key = nodeAnim->mScalingKeys[k];
                    channel.Scales.push_back({ ToSeconds(key.mTime), Math::Vector3(key.mValue.x, key.mValue.y, key.mValue.z) });
                }
            }

            // A file with one animation names the clip after the file, e.g. Mixamo exports call every take "mixamo.com"
            std::string clipName = sourceFile.stem().string();
            if (scene->mNumAnimations > 1)
            {
                std::string animationName = animation->mName.length > 0 ? animation->mName.C_Str() : std::to_string(i);
                // Blender prefixes the take with the armature, "Armature|Run"
                animationName = animationName.substr(animationName.find_last_of('|') + 1);
                clipName += "_" + SanitizeFilename(animationName);
            }
            clipName += IOManager::GetResourceData<ResourceType::Animation>().SpectralExtension;

            clip->m_filename = clipName;
            clip->SetPath(folder / clipName);
            clip->Save();
            ResourceManager::GetInstance()->AddResource<AnimationClip>(clip);
            clipNames.push_back(clipName);
            Logger::Info("Imported animation {} ({} s, {} channels)", clipName, clip->m_duration, clip->m_channels.size());
        }
        return clipNames;
    }
}

bool IOManager::LoadFBX(const std::filesystem::path& filename, const ModelImportSettings& settings)
{
    Assimp::Importer importer;
    // Keeps bone names as they are in the file instead of adding $AssimpFbx$ helper nodes,
    // so animations exported on their own match the nodes of the skinned model
    importer.SetPropertyBool(AI_CONFIG_IMPORT_FBX_PRESERVE_PIVOTS, false);

    const aiScene* scene = importer.ReadFile(filename.string(), 0);
    std::string strippedFilename(filename.filename().string().c_str());
    if (scene == nullptr)
    {
        Logger::Error("Could not load model: {} {}", strippedFilename, importer.GetErrorString());
        return false;
    }

    const bool isAnimated = SceneHasBones(scene) || scene->HasAnimations();
    // Skinned meshes share one skeleton, so they stay one model
    const bool split = settings.SplitMeshes && !isAnimated;
    if (settings.SplitMeshes && isAnimated)
    {
        Logger::Warning("{} is skinned or animated, it is imported as one model", strippedFilename);
    }
    unsigned int postProcess =
        aiProcess_PopulateArmatureData |
        aiProcess_MakeLeftHanded |
        aiProcess_Triangulate |
        aiProcess_GlobalScale |
        aiProcess_GenNormals |
        aiProcess_CalcTangentSpace |
        aiProcess_ImproveCacheLocality |
        aiProcess_JoinIdenticalVertices |
        aiProcess_LimitBoneWeights;
    if (!isAnimated && !split)
    {
        // Merging meshes and nodes would remove the nodes bones and animations refer to,
        // and the objects a split import makes models of
        postProcess |= aiProcess_OptimizeMeshes | aiProcess_OptimizeGraph;
    }
    scene = importer.ApplyPostProcessing(postProcess);
    if (scene == nullptr)
    {
        Logger::Error("Could not load model: {} {}", strippedFilename, importer.GetErrorString());
        return false;
    }

    const std::filesystem::path folder = Editor::GetInstance()->GetAssetBrowser()->m_currentOpenFolder;
    const std::vector<std::string> clipNames = ImportAnimations(scene, filename, folder);

    if (!scene->HasMeshes())
    {
        // Animation only file, e.g. a Mixamo export without skin
        if (clipNames.empty())
        {
            Logger::Error("{} has no meshes or animations", strippedFilename);
            return false;
        }
        return true;
    }

    if (split)
    {
        return ImportSplitModels(scene, filename, folder, settings);
    }

    std::shared_ptr<Model> model = std::make_shared<Model>();
    model->m_filename = filename.filename().replace_extension(IOManager::GetResourceData<ResourceType::Model>().SpectralExtension).string();
    model->SetPath(folder / model->m_filename);
    if (isAnimated)
    {
        BuildSkeleton(scene, model->m_skeleton);
    }
    IOManager::ProcessNode(model.get(), std::filesystem::path(filename).parent_path(), scene->mRootNode, scene, model->m_root, Math::Matrix(), settings.Material);
    model->CalculateBoundingBox();
    ResourceManager::GetInstance()->AddResource<Model>(model);

    auto meshObject = ObjectManager::GetInstance()->CreateObject(strippedFilename);
    auto meshComponent = ComponentFactory::CreateComponent(meshObject, Component::Type::Mesh);
    std::static_pointer_cast<MeshComponent>(meshComponent)->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(model->m_filename));
    meshObject->AddComponent(meshComponent);

    if (model->IsSkinned() || (model->HasSkeleton() && !clipNames.empty()))
    {
        auto animatorComponent = std::static_pointer_cast<AnimatorComponent>(ComponentFactory::CreateComponent(meshObject, Component::Type::Animator));
        for (const auto& clipName : clipNames)
        {
            animatorComponent->AddClip(ResourceManager::GetInstance()->GetResource<AnimationClip>(clipName));
        }
        meshObject->AddComponent(animatorComponent);
        Logger::Info("Imported animated model {} with {} bones", model->m_filename, model->m_skeleton.BoneOffsets.size());
    }

    model->Save();
    return true;
}



bool IOManager::LoadDroppedResource(const std::filesystem::path& file, const ModelImportSettings& settings)
{
    namespace fs = std::filesystem;

    const std::string extension = file.extension().string();

    // Fab / Quixel Megascans surfaces: the zip, or the folder it was unzipped to, becomes textures and a .material
    const bool isFolder = fs::is_directory(file);
    if (StringUtils::StringEqualsCaseInsensitive(extension, ".zip") || isFolder)
    {
        if (isFolder && !QuixelImport::LooksLikeSurface(file))
        {
            Logger::Error("Dropped folder {} has no *_BaseColor / *_Albedo texture, only Fab / Quixel surface folders can be imported", file.filename().string());
            return false;
        }
        return !QuixelImport::Import(file, Editor::GetInstance()->GetAssetBrowser()->m_currentOpenFolder).empty();
    }

    std::string folder;
    ResourceType matchedType = ResourceType::Num;

    for (size_t i = 0; i < static_cast<size_t>(ResourceType::Num); ++i)
    {
        auto& data = IOResources[i];
        for (const auto& ext : data.SupportedExtensions)
        {
            if (StringUtils::StringContainsCaseInsensitive(extension, ext))
            {
                folder = data.Folder;
                matchedType = static_cast<ResourceType>(i);
                break;
            }
        }
        if (matchedType != ResourceType::Num) break;
    }

    if (matchedType == ResourceType::Num)
    {
        Logger::Error("Unsupported file extension: {}", extension);
        return false;
    }

    fs::path fileName = file.filename();
    
    if (matchedType != ResourceType::Model)
    {
        fs::path target = Editor::GetInstance()->GetAssetBrowser()->m_currentOpenFolder / fileName;

        try
        {
            fs::copy_file(file, target, fs::copy_options::overwrite_existing);
        }
        catch (const std::exception& e)
        {
            Logger::Error(e.what());
            return false;
        }
    }
    else
    {
        // Imported models are saved as .model files, the source file is not copied into the project
        return LoadFBX(file, settings);
    }


    std::shared_ptr<Resource> resource = nullptr;
    switch (matchedType)
    {
    case ResourceType::Audio:
        resource = ResourceManager::GetInstance()->GetResource<AudioSource>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Texture:
        resource = ResourceManager::GetInstance()->GetResource<Texture>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Model:
        resource = ResourceManager::GetInstance()->GetResource<Model>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Material:
        resource = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Script:
        resource = ResourceManager::GetInstance()->GetResource<Script>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Animation:
        resource = ResourceManager::GetInstance()->GetResource<AnimationClip>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Shader:
        // .hlsli headers match the extension too, they are only compiled as part of a shader
        if (!StringUtils::StringEqualsCaseInsensitive(extension, GetResourceData<ResourceType::Shader>().SpectralExtension))
        {
            return true;
        }
        resource = ResourceManager::GetInstance()->GetResource<Shader>(std::string(fileName.string().c_str()), true);
        break;
    case ResourceType::Scene:
        // not done
        break;
    default:
        break;
    }

    return resource != nullptr || matchedType == ResourceType::Script;
}


void IOManager::SaveSpectralScene(const std::string& sceneName)
{
    // Terrains keep their heights, paint and grass in their own files
    TerrainData::SaveAll();
    Scene& scene = SceneManager::GetInstance()->GetCurrentScene();

    Json::Object obj;
    obj.emplace("SceneName", sceneName);
    const auto& lightingSettings = scene.GetLightingSettings();

    auto ambientLight = lightingSettings.AmbientLight;
    obj.emplace("AmbientLight", Json::Array{ ambientLight.x,ambientLight.y,ambientLight.z,ambientLight.w });

    auto cameraPos = Render::GetCameraPosition();
    obj.emplace("LastCameraPosition", Json::Array{ cameraPos.x,cameraPos.y,cameraPos.z });

    auto fogColor = lightingSettings.FogColor;
    obj.emplace("FogColor", Json::Array{ fogColor.x,fogColor.y,fogColor.z,fogColor.w });

    obj.emplace("CameraDistance", lightingSettings.CameraDistance);
    obj.emplace("ShadowCameraSize", lightingSettings.ShadowCameraSize);
    obj.emplace("NearDepth", lightingSettings.NearDepth);
    obj.emplace("FarDepth", lightingSettings.FarDepth);
    obj.emplace("ShadowDistance", lightingSettings.ShadowDistance);
    obj.emplace("ShadowCascadeSplit", lightingSettings.ShadowCascadeSplit);
    obj.emplace("SSAOIntensity", lightingSettings.SSAOIntensity);
    obj.emplace("SSAORadius", lightingSettings.SSAORadius);
    obj.emplace("SSAOBias", lightingSettings.SSAOBias);
    obj.emplace("SSRIntensity", lightingSettings.SSRIntensity);
    obj.emplace("SSRMaxDistance", lightingSettings.SSRMaxDistance);
    obj.emplace("SSRThickness", lightingSettings.SSRThickness);
    obj.emplace("ExposureEV", lightingSettings.ExposureEV);
    obj.emplace("EditorExposureEV", lightingSettings.EditorExposureEV);
    obj.emplace("BloomIntensity", lightingSettings.BloomIntensity);
    obj.emplace("BloomThreshold", lightingSettings.BloomThreshold);
    obj.emplace("Tonemapper", lightingSettings.Tonemapper);
    obj.emplace("LookPreset", lightingSettings.LookPreset);
    obj.emplace("LookOffset", Json::Array{ lightingSettings.LookOffset.x, lightingSettings.LookOffset.y, lightingSettings.LookOffset.z });
    obj.emplace("LookSlope", Json::Array{ lightingSettings.LookSlope.x, lightingSettings.LookSlope.y, lightingSettings.LookSlope.z });
    obj.emplace("LookPower", Json::Array{ lightingSettings.LookPower.x, lightingSettings.LookPower.y, lightingSettings.LookPower.z });
    obj.emplace("LookSaturation", lightingSettings.LookSaturation);
    obj.emplace("WindDirection", lightingSettings.WindDirection);
    obj.emplace("WindStrength", lightingSettings.WindStrength);
    obj.emplace("WindGustiness", lightingSettings.WindGustiness);
    obj.emplace("Wetness", lightingSettings.Wetness);
    obj.emplace("Snow", lightingSettings.Snow);

   
    Json::Array gameObjects;
    std::vector<GameObject*> rootGameObjects;

    for (const auto& gameObject : ObjectManager::GetInstance()->GetGameObjects())
    {
        if (gameObject->GetParent() == nullptr)
        {
            rootGameObjects.push_back(gameObject.get());
        }
    }    

    // The object set has no order, saving in creation order keeps the file (and the hierarchy after loading) stable
    std::sort(rootGameObjects.begin(), rootGameObjects.end(), [](GameObject* a, GameObject* b) { return a->GetCreationIndex() < b->GetCreationIndex(); });
    for (const auto& gameObject : rootGameObjects)
    {
        gameObjects.push_back(SaveGameObject(gameObject));
    }

    obj.emplace("GameObjects", gameObjects);
    
    auto path = ProjectDirectory / GetResourceData<ResourceType::Scene>().Folder / (sceneName + ".json");

    std::filesystem::create_directories(path.parent_path());

    Json::Serialize(obj, path);
    // The baked GI goes next to the scene (Scenes/<scene>.gi), written next frame when it isn't there yet
    RenderManager::GetInstance()->GetIrradianceVolumeManager()->RequestSave();

    Logger::Info("Completed Saving Scene: " + sceneName);
#ifdef EDITOR
    Json projectDescription = Json::ParseFile(ProjectDirectory / "Project_Description.json");
    // emplace does not overwrite an existing key, LastScene would never change
    projectDescription.AsObjectRef().insert_or_assign("LastScene", Json(sceneName + ".json"));
    Json::Serialize(projectDescription, ProjectDirectory / "Project_Description.json");
#endif // EDITOR
}

void IOManager::LoadLastScene()
{
    Json projectDescription = Json::ParseFile(ProjectDirectory / "Project_Description.json");
    if (!projectDescription.HasError() && projectDescription.Has("LastScene"))
    {
        const std::string lastScene = projectDescription["LastScene"].AsString();
        if (std::filesystem::exists(ProjectDirectory / GetResourceData<ResourceType::Scene>().Folder / lastScene))
        {
            LoadSpectralScene(lastScene);
            return;
        }
        Logger::Error("Could not find last scene: {}", lastScene);
    }
    if (std::filesystem::exists(ProjectDirectory / GetResourceData<ResourceType::Scene>().Folder / "asd.json"))
    {
        LoadSpectralScene("asd.json");
        return;
    }
    CreateDefaultScene();
}

bool IOManager::LoadSpectralScene(const std::string& filename)
{
    CurrentSceneName = std::filesystem::path(filename).stem().string();
    NavigationManager::GetInstance()->SceneChanged();

    std::string jsonData;
    try {
        std::ifstream file(ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder / filename);
        Logger::Info((ProjectDirectory / IOManager::GetResourceData<ResourceType::Scene>().Folder / filename).string());
        std::stringstream buffer;
        buffer << file.rdbuf();

        jsonData = buffer.str();

    }
    catch (const std::exception& e) {
        Logger::Error(e.what());
        return 1;
    }

    rapidjson::Document document;
    if (document.Parse(jsonData.c_str()).HasParseError()) {
        Logger::Error("Error parsing JSON");
        return 1;
    }

    Scene& scene = SceneManager::GetInstance()->GetCurrentScene();
    {
        // Scenes without weather keep the defaults, not the previous scene's weather
        auto& weather = scene.GetLightingSettings();
        weather.WindDirection = 30.0f;
        weather.WindStrength = 1.0f;
        weather.WindGustiness = 0.5f;
        weather.Wetness = 0.0f;
        weather.Snow = 0.0f;
    }
#ifdef EDITOR
    if (document.HasMember("LastCameraPosition") && document["LastCameraPosition"].IsArray()) {
        const rapidjson::Value& cameraPositionObject = document["LastCameraPosition"];

        Math::Vector3 cameraPosition;
        cameraPosition.x = cameraPositionObject[0].GetFloat();
        cameraPosition.y = cameraPositionObject[1].GetFloat();
        cameraPosition.z = cameraPositionObject[2].GetFloat();

        Editor::GetInstance()->GetEditorCameraController()->GetWorldMatrix().SetPosition(cameraPosition);

    }
#endif // EDITOR


    if (document.HasMember("AmbientLight") && document["AmbientLight"].IsArray()) {
        const rapidjson::Value& ambientLightObject = document["AmbientLight"];
        auto& ambientLight = scene.GetLightingSettings().AmbientLight;
        ambientLight.x = ambientLightObject[0].GetFloat();
        ambientLight.y = ambientLightObject[1].GetFloat();
        ambientLight.z = ambientLightObject[2].GetFloat();
        ambientLight.w = ambientLightObject[3].GetFloat();
    }

    if (document.HasMember("FogColor") && document["FogColor"].IsArray()) {
        const rapidjson::Value& fogColorObject = document["FogColor"];
        auto& fogColor = scene.GetLightingSettings().FogColor;
        fogColor.x = fogColorObject[0].GetFloat();
        fogColor.y = fogColorObject[1].GetFloat();
        fogColor.z = fogColorObject[2].GetFloat();
        fogColor.w = fogColorObject[3].GetFloat();
    }    

    if (document.HasMember("CameraDistance") && document["CameraDistance"].IsNumber()) {
        scene.GetLightingSettings().CameraDistance = document["CameraDistance"].GetFloat();
    }    
    if (document.HasMember("ShadowCameraSize") && document["ShadowCameraSize"].IsNumber()) {
        scene.GetLightingSettings().ShadowCameraSize = document["ShadowCameraSize"].GetFloat();
    }    
    if (document.HasMember("NearDepth") && document["NearDepth"].IsNumber()) {
        scene.GetLightingSettings().NearDepth = document["NearDepth"].GetFloat();
    }    
    if (document.HasMember("FarDepth") && document["FarDepth"].IsNumber()) {
        scene.GetLightingSettings().FarDepth = document["FarDepth"].GetFloat();
    }
    // Older scenes have no SSAO or SSR settings and keep the defaults
    const auto loadSetting = [&](const char* name, float& value)
    {
        if (document.HasMember(name) && document[name].IsNumber())
        {
            value = document[name].GetFloat();
        }
    };
    loadSetting("SSAOIntensity", scene.GetLightingSettings().SSAOIntensity);
    loadSetting("ShadowDistance", scene.GetLightingSettings().ShadowDistance);
    loadSetting("ShadowCascadeSplit", scene.GetLightingSettings().ShadowCascadeSplit);
    loadSetting("SSAORadius", scene.GetLightingSettings().SSAORadius);
    loadSetting("SSAOBias", scene.GetLightingSettings().SSAOBias);
    loadSetting("SSRIntensity", scene.GetLightingSettings().SSRIntensity);
    loadSetting("SSRMaxDistance", scene.GetLightingSettings().SSRMaxDistance);
    loadSetting("SSRThickness", scene.GetLightingSettings().SSRThickness);
    loadSetting("ExposureEV", scene.GetLightingSettings().ExposureEV);
    loadSetting("EditorExposureEV", scene.GetLightingSettings().EditorExposureEV);
    loadSetting("BloomIntensity", scene.GetLightingSettings().BloomIntensity);
    loadSetting("BloomThreshold", scene.GetLightingSettings().BloomThreshold);
    loadSetting("LookSaturation", scene.GetLightingSettings().LookSaturation);
    loadSetting("WindDirection", scene.GetLightingSettings().WindDirection);
    loadSetting("WindStrength", scene.GetLightingSettings().WindStrength);
    loadSetting("WindGustiness", scene.GetLightingSettings().WindGustiness);
    loadSetting("Wetness", scene.GetLightingSettings().Wetness);
    loadSetting("Snow", scene.GetLightingSettings().Snow);
    const auto loadInt = [&](const char* name, int& value)
    {
        if (document.HasMember(name) && document[name].IsInt())
        {
            value = document[name].GetInt();
        }
    };
    loadInt("Tonemapper", scene.GetLightingSettings().Tonemapper);
    loadInt("LookPreset", scene.GetLightingSettings().LookPreset);
    const auto loadVector = [&](const char* name, Math::Vector4& value)
    {
        if (document.HasMember(name) && document[name].IsArray() && document[name].Size() == 3)
        {
            const rapidjson::Value& array = document[name];
            value = Math::Vector4(array[0].GetFloat(), array[1].GetFloat(), array[2].GetFloat(), 0.0f);
        }
    };
    loadVector("LookOffset", scene.GetLightingSettings().LookOffset);
    loadVector("LookSlope", scene.GetLightingSettings().LookSlope);
    loadVector("LookPower", scene.GetLightingSettings().LookPower);
    scene.LoadSceneSkybox();

    if (document.HasMember("GameObjects") && document["GameObjects"].IsArray()) {
        const rapidjson::Value& gameObjects = document["GameObjects"];
        for (rapidjson::SizeType i = 0; i < gameObjects.Size(); i++) {
            const rapidjson::Value& gameObject = gameObjects[i];
            LoadGameObject(gameObject, nullptr);
        }
    }


#ifdef EDITOR
    Json projectDescription = Json::ParseFile(ProjectDirectory / "Project_Description.json");

    projectDescription.AsObjectRef().insert_or_assign("LastScene", Json(filename));
    Json::Serialize(projectDescription, ProjectDirectory / "Project_Description.json");
#endif // EDITOR


    return true;
}

bool IOManager::CreateDefaultScene()
{
    NavigationManager::GetInstance()->SceneChanged();
    auto sunObject = ObjectManager::GetInstance()->CreateObject("Sun");

    auto lightComponent = ComponentFactory::CreateComponent(sunObject, Component::Type::Light);
    sunObject->AddComponent(lightComponent);
    std::static_pointer_cast<LightComponent>(lightComponent)->GetLight()->Type = Light::LightType::Directional;

    Math::Matrix m = sunObject->GetWorldMatrix();
    
    m = m * Math::Matrix::MakeRotationX(Math::ConvertToRadians(70.0f));
    sunObject->SetWorldMatrix(m);
    sunObject->SetPosition(Math::Vector3(10.0f, 4.0f, 0.0f));

    Editor::GetInstance()->GetEditorCameraController()->GetWorldMatrix().SetPosition(Math::Vector3(0.0f, 2.0f, -3.0f));

    return false;
}



void IOManager::CollectProjectFiles()
{
    DefaultAssets::Load();
    Logger::Info("Loading project files");
    std::filesystem::create_directories(ProjectDirectory);
    std::vector<std::filesystem::directory_entry> filesToLoad;
    for (auto& file : std::filesystem::recursive_directory_iterator(ProjectDirectory))
    {
        filesToLoad.push_back(file);
    }
    std::for_each(std::execution::par, filesToLoad.begin(), filesToLoad.end(), [](std::filesystem::directory_entry& file) 
    {

        auto extension = file.path().extension().string();
        if (!extension.empty())
        {
            auto* rm = ResourceManager::GetInstance();
            if (StringUtils::StringEqualsCaseInsensitive(extension , GetResourceData<ResourceType::Script>().SpectralExtension))
            {
                rm->GetResource<Script>(file.path());
            }
            else if (StringUtils::StringEqualsCaseInsensitive(extension , GetResourceData<ResourceType::Model>().SpectralExtension))
            {
                rm->GetResource<Model>(file.path());
            }
            else if (StringUtils::StringEqualsCaseInsensitive(extension , GetResourceData<ResourceType::Audio>().SpectralExtension))
            {
                rm->GetResource<AudioSource>(file.path());
            }
            else if (StringUtils::StringEqualsCaseInsensitive(extension , GetResourceData<ResourceType::Prefab>().SpectralExtension))
            {
                rm->GetResource<Prefab>(file.path());
            }
            else if (StringUtils::StringEqualsCaseInsensitive(extension , GetResourceData<ResourceType::Animation>().SpectralExtension))
            {
                rm->GetResource<AnimationClip>(file.path());
            }
            else if (StringUtils::StringEqualsCaseInsensitive(extension, GetResourceData<ResourceType::Shader>().SpectralExtension))
            {
                rm->GetResource<Shader>(file.path());
            }
            else
            {

                

                for (auto& filetype : GetResourceData<ResourceType::Texture>().SupportedExtensions)
                {
                    if (StringUtils::StringEqualsCaseInsensitive(extension, filetype))
                    {
                        rm->GetResource<Texture>(file.path());
                    }
                }
            }
        }

    });
    Logger::Info("Finished project files");
#ifdef EDITOR
    // VS Code IntelliSense for the project's HLSL shaders
    if (!GameMode)
    {
        Shader::WriteEditorSupportFiles();
    }
#endif
}


Json::Object IOManager::SaveGameObject(GameObject* gameObject)
{
    Json::Object obj;
    obj.emplace("Name", gameObject->GetName());
    {
        Json::Array mat;
        const auto &matrix = gameObject->GetWorldMatrix();
        for (size_t r = 0; r < 4; r++)
        {
            for (size_t c = 0; c < 4; c++)
            {
                mat.push_back(matrix.data[r][c]);
            }
        }
        obj.emplace("Matrix", mat);
    }
    {
        Json::Array mat;
        const auto &matrix = gameObject->GetLocalMatrix();
        for (size_t r = 0; r < 4; r++)
        {
            for (size_t c = 0; c < 4; c++)
            {
                mat.push_back(matrix.data[r][c]);
            }
        }
        obj.emplace("LocalMatrix", mat);
    }

    if (gameObject->IsPrefab())
    {
        obj.emplace("IsPrefab", true);
    }
    if (!gameObject->GetParentBone().empty())
    {
        obj.emplace("ParentBone", gameObject->GetParentBone());
    }
    // Only written when they differ from the default, older scenes stay the same
    if (!gameObject->IsEnabled())
    {
        obj.emplace("Enabled", false);
    }
    if (gameObject->IsGroup())
    {
        obj.emplace("Group", true);
    }
    {
        Json::Array componentsArray;
        for (const auto& comonent : gameObject->GetComponents())
        {
            auto componentObject = comonent->SaveComponent();
            auto it = ComponentFactory::ComponentTypes.find(comonent->GetComponentType());
            if (it != ComponentFactory::ComponentTypes.end())
            {
                componentObject.emplace("Name", it->second);
            }
            else
            {
                componentObject.emplace("Name", "null");
            }

            componentsArray.push_back(componentObject);
        }
        obj.emplace("Components", componentsArray);
    }

    {
        Json::Array childrenArray;
        for (auto& child : gameObject->GetChildren())
        {
            auto childObject = SaveGameObject(child);
            childrenArray.push_back(childObject);
        }
        obj.emplace("Children", childrenArray);
    }



    return std::move(obj);
}


void IOManager::LoadGameObject(const rapidjson::Value& object, GameObject* parent)
{
    std::string name;
    if (object.HasMember("Name") && object["Name"].IsString())
    {
        name = object["Name"].GetString();
    }
    GameObject* gameObject = ObjectManager::GetInstance()->CreateObject(name);

    if (object.HasMember("IsPrefab") && object["IsPrefab"].GetBool())
    {
        auto prefabObject = ResourceManager::GetInstance()->GetResource<Prefab>(gameObject->GetName() + GetResourceData<ResourceType::Prefab>().SpectralExtension);
        if (!prefabObject)
        {
            Logger::Error("Could not load prefab for: {}", name);
            return;
        }
        EditorUtils::DuplicateGameObject(gameObject, prefabObject->GetPrefabRoot());
        gameObject->SetPrefab(prefabObject);
    }


    {
        const rapidjson::Value& jsonMatrix = object["Matrix"];
        Math::Matrix matrix;
        int r = 0;
        int c = 0;
        for (rapidjson::SizeType i = 0; i < jsonMatrix.Size(); i++)
        {
   
            matrix.data[c][r] = jsonMatrix[i].GetFloat();
            r++;
            if (r >= 4)
            {
                r = 0;
                c++;
            }
        }
        if (gameObject->IsPrefab())
        {
            gameObject->SetWorldMatrix(matrix);
        }
        else
        {
            gameObject->SetWorldMatrixNoUpdate(matrix);
        }
    }

    if (object.HasMember("LocalMatrix") && object["LocalMatrix"].IsArray() && object["LocalMatrix"].Size() == 16)
    {
        const rapidjson::Value& jsonMatrix = object["LocalMatrix"];
        Math::Matrix matrix;
        int r = 0;
        int c = 0;
        for (rapidjson::SizeType i = 0; i < 16; i++)
        {
            matrix.data[c][r] = jsonMatrix[i].GetFloat();
            r++;
            if (r >= 4)
            {
                r = 0;
                c++;
            }
        }
        gameObject->SetLocalMatrixNoUpdate(matrix);
    }
    const Math::Matrix savedLocalMatrix = gameObject->GetLocalMatrix();


    if (parent != nullptr)
    {
        gameObject->SetParent(parent);
        if (object.HasMember("ParentBone") && object["ParentBone"].IsString())
        {
            // The bone may be posed differently now than when the scene was saved, the local matrix is what was placed
            gameObject->SetLocalMatrixNoUpdate(savedLocalMatrix);
            gameObject->SetParentBone(object["ParentBone"].GetString(), false);
        }
    }
    if (object.HasMember("Group") && object["Group"].IsBool())
    {
        gameObject->SetGroup(object["Group"].GetBool());
    }
    if (object.HasMember("Enabled") && object["Enabled"].IsBool())
    {
        gameObject->SetEnabled(object["Enabled"].GetBool());
    }
    if (gameObject->IsPrefab())
    {
        return;
    }

    if(object.HasMember("Components"))
    {
        const rapidjson::Value& components = object["Components"];
        for (rapidjson::SizeType i = 0; i < components.Size(); i++) {
            const rapidjson::Value& componentObject = components[i];


            if (!componentObject.HasMember("Name") || !componentObject["Name"].IsString() ||
                ComponentFactory::ComponentNames.find(componentObject["Name"].GetString()) == ComponentFactory::ComponentNames.end())
            {
                // Removed component types (the old "Particle Component") are skipped, the rest of the scene loads
                Logger::Error("Unknown component {} in game object {}, left out",
                    componentObject.HasMember("Name") && componentObject["Name"].IsString() ? componentObject["Name"].GetString() : "(no name)", name);
                continue;
            }

            auto component = ComponentFactory::CreateComponent(
                gameObject, 
                ComponentFactory::ComponentNames.find(componentObject["Name"].GetString())->second, 
                nullptr
            );
            if (component)
            {
                component->LoadComponent(componentObject);
                gameObject->AddComponent(component);
            }
        }
    }

    if (object.HasMember("Children") && object["Children"].IsArray()) {
        const rapidjson::Value& Children = object["Children"];
        for (rapidjson::SizeType i = 0; i < Children.Size(); i++) {
            const rapidjson::Value& child = Children[i];

            LoadGameObject(child, gameObject);
        }
    }
}


void IOManager::ProcessMesh(Model* model,
    const std::filesystem::path& path, 
    aiMesh* mesh, const aiScene* scene, 
    SubMesh& subMesh,
    const std::shared_ptr<DefaultMaterial>& materialOverride
)
{
    aiMaterial* material = scene->mMaterials[mesh->mMaterialIndex];

    std::string materialName = std::string(material->GetName().C_Str());
    materialName.append(GetResourceData<ResourceType::Material>().SpectralExtension);




    std::string meshName = std::string(mesh->mName.C_Str());

    subMesh.m_mesh = std::make_shared<Mesh>(meshName);
    for (UINT i = 0; i < mesh->mNumVertices; i++) {
        Mesh::Vertex vertex{};
        memcpy(&vertex.position, &mesh->mVertices[i], sizeof(float) * 3);
        memcpy(&vertex.normal, &mesh->mNormals[i], sizeof(float) * 3);

        if (mesh->mTangents)
        {
            memcpy(&vertex.tangent, &mesh->mTangents[i], sizeof(float) * 3);
        }
        else
        {
            Logger::Error("{} is missing tangents!", meshName);
        }

        if (mesh->mTextureCoords[0]) {
            vertex.uv.x = (float)mesh->mTextureCoords[0][i].x;
            vertex.uv.y = 1.0f - (float)mesh->mTextureCoords[0][i].y;
        }

        subMesh.m_mesh->vertexes.push_back(vertex);
    }

    for (UINT i = 0; i < mesh->mNumFaces; i++) {
        aiFace face = mesh->mFaces[i];

        for (UINT j = 0; j < mesh->mFaces[i].mNumIndices; j++)
        {
            subMesh.m_mesh->indices32.push_back(face.mIndices[j]);
        }
    }

    if (mesh->HasBones() && model->IsSkinned())
    {
        auto& skinWeights = subMesh.m_mesh->skinWeights;
        skinWeights.resize(mesh->mNumVertices, Mesh::SkinWeight{});
        for (UINT i = 0; i < mesh->mNumBones; i++)
        {
            const aiBone* bone = mesh->mBones[i];
            const int32_t nodeIndex = model->m_skeleton.FindNode(bone->mName.C_Str());
            if (nodeIndex < 0 || model->m_skeleton.Nodes[nodeIndex].BoneIndex < 0)
            {
                continue;
            }
            const uint32_t boneIndex = static_cast<uint32_t>(model->m_skeleton.Nodes[nodeIndex].BoneIndex);
            for (UINT j = 0; j < bone->mNumWeights; j++)
            {
                const aiVertexWeight& weight = bone->mWeights[j];
                Mesh::SkinWeight& skin = skinWeights[weight.mVertexId];
                // aiProcess_LimitBoneWeights leaves at most four weights per vertex
                for (int k = 0; k < 4; k++)
                {
                    if (skin.weights[k] == 0.0f)
                    {
                        skin.boneIndices[k] = boneIndex;
                        skin.weights[k] = weight.mWeight;
                        break;
                    }
                }
            }
        }
        // Exporters do not always normalize, partial weights would pull vertices toward the origin
        for (auto& skin : skinWeights)
        {
            const float total = skin.weights[0] + skin.weights[1] + skin.weights[2] + skin.weights[3];
            for (float& weight : skin.weights)
            {
                weight = total > 0.0f ? weight / total : 0.0f;
            }
        }
    }

    subMesh.m_mesh->CreateVertexAndIndexBuffer(Render::GetDevice());
    subMesh.m_mesh->CalculateBoundingBox();




    auto& materials = model->GetMaterials();
    if (materialOverride)
    {
        // One material for every mesh: nothing from the file's materials is imported
        if (materials.empty())
        {
            materials.push_back(materialOverride);
        }
        subMesh.m_materialIndex = 0;
        return;
    }

    int materialIndex = -1;

    for (int i = 0; i < static_cast<int>(materials.size()); i++)
    {
        if (materials[i]->GetFilename() == materialName)
        {
            materialIndex = i;
        }
    }

    if (materialIndex != -1)
    {
        subMesh.m_materialIndex = static_cast<uint8_t>(materialIndex);
        return;
    }

    materialIndex = static_cast<int>(materials.size());
    subMesh.m_materialIndex = static_cast<uint8_t>(materialIndex);


    std::shared_ptr<DefaultMaterial> m = ResourceManager::GetInstance()->GetResource<DefaultMaterial>(materialName, true);
    if (!m && materialName != "")
    {
    
        std::shared_ptr<DefaultMaterial> createdMaterial = std::make_shared<DefaultMaterial>();
    
        auto LoadAndApplyTexture = [&](DefaultMaterial::TextureType textureType, aiTextureType aiTextureType)
        {
            aiString textureFilename;
            material->GetTexture(aiTextureType, 0, &textureFilename);
            if (std::string(textureFilename.C_Str()) != "")
            {
                auto texturePath = std::filesystem::path(textureFilename.C_Str()).filename();
    
                if (IOManager::LoadDroppedResource(path / texturePath))
                {
                    createdMaterial->SetTexture(textureType, ResourceManager::GetInstance()->GetResource<Texture>(texturePath.string()));
                    return;
                }
            }
            switch (textureType)
            {
            case DefaultMaterial::BaseColor:
                createdMaterial->SetTexture(0, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_albedo.bmp"));
                break;
            case DefaultMaterial::Normal:
                createdMaterial->SetTexture(1, ResourceManager::GetInstance()->GetResource<Texture>("TemplateGrid_normal.bmp"));
                break;
            }
        };
    
    
    
        LoadAndApplyTexture(DefaultMaterial::TextureType::BaseColor, aiTextureType_DIFFUSE);
        LoadAndApplyTexture(DefaultMaterial::TextureType::BaseColor, aiTextureType_BASE_COLOR);
        LoadAndApplyTexture(DefaultMaterial::TextureType::Normal, aiTextureType_NORMALS);
        LoadAndApplyTexture(DefaultMaterial::TextureType::Roughness, aiTextureType_SPECULAR);
        LoadAndApplyTexture(DefaultMaterial::TextureType::Roughness, aiTextureType_DIFFUSE_ROUGHNESS);
        LoadAndApplyTexture(DefaultMaterial::TextureType::Metallic, aiTextureType_METALNESS);
        LoadAndApplyTexture(DefaultMaterial::TextureType::AmbientOcclusion, aiTextureType_AMBIENT_OCCLUSION);
        createdMaterial->m_filename = materialName;
        createdMaterial->SetPath(path / materialName);
        ResourceManager::GetInstance()->AddResource<DefaultMaterial>(createdMaterial);
        createdMaterial->Save();
        materials.push_back(createdMaterial);
    }
    else
    {
        if (m)
        {
            materials.push_back(m);
        }
        else
        {
            materials.push_back(ResourceManager::GetInstance()->GetResource<DefaultMaterial>("Default.material"));
        }
    }
}

void IOManager::ProcessNode(Model* model, const std::filesystem::path& path, aiNode* node, const aiScene* scene, SubMesh& subMesh, const Math::Matrix& accTransform, const std::shared_ptr<DefaultMaterial>& materialOverride)
{
    Math::Matrix matrix = *static_cast<Math::Matrix*>((void*)&node->mTransformation);
    matrix.Transpose();
    matrix = matrix * accTransform;

    for (UINT i = 0; i < node->mNumMeshes; i++)
    {
        SubMesh& child = subMesh.m_submeshes.emplace_back();
        UINT subMeshId = node->mMeshes[i];
        if (model->HasSkeleton())
        {
            // Bone offsets are relative to the mesh node, so the bind pose includes the node's own transform
            child.m_localMatrix = matrix;
            int32_t counter = 0;
            child.m_nodeIndex = FindNodeIndex(scene->mRootNode, node, counter);
        }
        else
        {
            // The node's own transform too: with only the parent's, a mesh on a transformed node (parts placed by
            // their nodes, instances of one mesh) landed where its raw vertices are
            child.m_localMatrix = matrix;
        }

        ProcessMesh(model, path, scene->mMeshes[subMeshId], scene, child, materialOverride);
    }

    for (UINT i = 0; i < node->mNumChildren; i++)
    {
        //SubMesh& child = subMesh.m_submeshes.emplace_back();
        ProcessNode(model, path, node->mChildren[i], scene, subMesh, matrix, materialOverride);
    }
}

bool IOManager::ImportSplitModels(const aiScene* scene, const std::filesystem::path& filename, const std::filesystem::path& folder, const ModelImportSettings& settings)
{
    struct Part
    {
        const aiNode* Node;
        Math::Matrix World;
    };
    std::vector<Part> parts;
    std::function<void(const aiNode*, const Math::Matrix&)> collect = [&](const aiNode* node, const Math::Matrix& parentWorld)
    {
        Math::Matrix matrix = *static_cast<const Math::Matrix*>((const void*)&node->mTransformation);
        matrix.Transpose();
        const Math::Matrix world = matrix * parentWorld;
        if (node->mNumMeshes > 0)
        {
            parts.push_back({ node, world });
        }
        for (UINT i = 0; i < node->mNumChildren; i++)
        {
            collect(node->mChildren[i], world);
        }
    };
    collect(scene->mRootNode, Math::Matrix());

    const std::string sourceName = filename.filename().string();
    const std::string modelExtension = GetResourceData<ResourceType::Model>().SpectralExtension;
    const std::filesystem::path sourceFolder = filename.parent_path();

    GameObject* root = ObjectManager::GetInstance()->CreateObject(sourceName);
    // Nodes that use the same meshes (instances in the file) share one model
    std::map<std::vector<unsigned int>, std::string> modelsByMeshes;
    std::set<std::string> usedNames;
    for (const Part& part : parts)
    {
        const std::vector<unsigned int> meshIndices(part.Node->mMeshes, part.Node->mMeshes + part.Node->mNumMeshes);
        const std::string nodeName = part.Node->mName.length > 0 ? part.Node->mName.C_Str() : "Mesh";

        auto found = modelsByMeshes.find(meshIndices);
        if (found == modelsByMeshes.end())
        {
            // Node names are UTF-8, file names here are narrow strings: other characters become '_'
            std::string asciiName = SanitizeFilename(nodeName);
            std::replace_if(asciiName.begin(), asciiName.end(), [](char c) { return static_cast<unsigned char>(c) >= 128; }, '_');
            std::string baseName = filename.stem().string() + "_" + asciiName;
            std::string modelName = baseName + modelExtension;
            for (int counter = 2; usedNames.count(modelName); counter++)
            {
                modelName = baseName + "_" + std::to_string(counter) + modelExtension;
            }
            usedNames.insert(modelName);

            std::shared_ptr<Model> model = std::make_shared<Model>();
            model->m_filename = modelName;
            model->SetPath(folder / modelName);
            // The node's transform goes on the object, so the model's pivot is the node's pivot in the file
            for (unsigned int meshIndex : meshIndices)
            {
                SubMesh& child = model->m_root.m_submeshes.emplace_back();
                ProcessMesh(model.get(), sourceFolder, scene->mMeshes[meshIndex], scene, child, settings.Material);
            }
            model->CalculateBoundingBox();
            ResourceManager::GetInstance()->AddResource<Model>(model);
            model->Save();
            found = modelsByMeshes.emplace(meshIndices, modelName).first;
        }

        GameObject* object = ObjectManager::GetInstance()->CreateObject(nodeName);
        auto meshComponent = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(object, Component::Type::Mesh));
        meshComponent->SetMesh(ResourceManager::GetInstance()->GetResource<Model>(found->second));
        object->AddComponent(meshComponent);
        object->SetParent(root);
        object->SetWorldMatrix(part.World);
    }
    Logger::Info("Imported {} as {} models in {} objects", sourceName, modelsByMeshes.size(), parts.size());
    return true;
}

bool IOManager::IsModelFile(const std::filesystem::path& filename)
{
    const std::string extension = filename.extension().string();
    if (extension.empty())
    {
        return false;
    }
    for (const auto& ext : GetResourceData<ResourceType::Model>().SupportedExtensions)
    {
        if (StringUtils::StringEqualsCaseInsensitive(extension, ext))
        {
            return true;
        }
    }
    return false;
}

IOManager::ModelFileInfo IOManager::InspectModelFile(const std::filesystem::path& filename)
{
    ModelFileInfo info;
    Assimp::Importer importer;
    const aiScene* scene = importer.ReadFile(filename.string(), 0);
    if (scene == nullptr)
    {
        return info;
    }
    info.Valid = true;
    info.Meshes = scene->mNumMeshes;
    info.Materials = scene->mNumMaterials;
    info.Animated = SceneHasBones(scene) || scene->HasAnimations();
    std::function<void(const aiNode*)> count = [&](const aiNode* node)
    {
        info.Objects += node->mNumMeshes > 0 ? 1 : 0;
        for (UINT i = 0; i < node->mNumChildren; i++)
        {
            count(node->mChildren[i]);
        }
    };
    count(scene->mRootNode);
    return info;
}
