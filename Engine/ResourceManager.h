#pragma once
#include <pch.h>
#include "LoadableResource.h"
#include <typeindex>
#include <shared_mutex>
#include <mutex>
#include "SpectralAssert.h"
#include "Texture.h"
#include "AudioSource.h"
#include "Mesh.h"
#include "DefaultMaterial.h"
#include "Script.h"
#include "Model.h"
#include "IOManager.h"
#include "Prefab.h"
#include "AnimationClip.h"
#include "Shader.h"
class ResourceManager
{
public:
	static ResourceManager* GetInstance() {
		static ResourceManager instance;
		return &instance;
	}

    ResourceManager();

    void SaveResources();

    // Points loaded resources at their new location after a file or folder was moved on disk
    void OnPathMoved(const std::filesystem::path& from, const std::filesystem::path& to);
    // Resources are stored by file name, a renamed file keeps its loaded resource under the new name
    bool RenameResource(const std::string& oldFilename, const std::string& newFilename);


	template<typename T>
	std::shared_ptr<T> GetResource(const std::filesystem::path& file, bool failSilently = false)
	{
        static_assert(std::is_base_of<Resource, T>::value, "T must inherit from Resource");

        ResourceData& resourceData = GetData(std::type_index(typeid(T)));

        std::shared_ptr<T> resource(nullptr);
        std::string filename(file.filename().string().c_str());

        {
            std::shared_lock lock(resourceData.Mutex); // Shared lock for reading
            
            auto it = resourceData.StoredResources.find(filename);
            if (it != resourceData.StoredResources.end())
            {
                return std::dynamic_pointer_cast<T>(it->second);
            }
        }
        {
            resource = std::make_shared<T>();
            // Set the name before the resource becomes visible to other threads
            resource->m_filename = filename;
            std::unique_lock lock(resourceData.Mutex);
            auto [it, inserted] = resourceData.StoredResources.try_emplace(filename, resource);
            if (!inserted)
            {
                // Another thread got here first
                return std::dynamic_pointer_cast<T>(it->second);
            }
        }



        const std::filesystem::path foundPath = FindProjectFile(filename);

        if (foundPath.empty())
        {
            if (!failSilently)
            {
                Logger::Error("File not found: {}", filename);
            }
            std::unique_lock lock(resourceData.Mutex); // Exclusive lock for writing
            resourceData.StoredResources.erase(filename);
            return nullptr;
        }

        if (!resource->Load(foundPath))
        {
            std::unique_lock lock(resourceData.Mutex); // Exclusive lock for writing
            resourceData.StoredResources.erase(filename);
            return nullptr;
        }
        resource->m_filename = filename;
        return resource;
	}


    template<typename T>
    std::vector<std::shared_ptr<T>> GetResources()
    {
        static_assert(std::is_base_of<Resource, T>::value, "T must inherit from Resource");

        ResourceData& resourceData = GetData(std::type_index(typeid(T)));

        std::shared_lock lock(resourceData.Mutex); // Shared lock for reading

        std::vector<std::shared_ptr<T>> typedResources;
        for (const auto& [name, resource] : resourceData.StoredResources)
        {
            typedResources.push_back(std::dynamic_pointer_cast<T>(resource));
        }

        return typedResources;
    }

    template<typename T>
    void AddResource(std::shared_ptr<Resource> resource)
    {
        static_assert(std::is_base_of<Resource, T>::value, "T must inherit from Resource");
        Assert(!resource->GetFilename().empty(),"Filename cant be empty");

        ResourceData& resourceData = GetData(std::type_index(typeid(T)));

        std::unique_lock lock(resourceData.Mutex); // Shared lock for writing

        if (resourceData.StoredResources.find(resource->m_filename) != resourceData.StoredResources.end())
        {
            auto& data = resourceData.StoredResources.find(resource->m_filename)->second;


            if (auto actualType = std::dynamic_pointer_cast<T>(resource))
            {
                *std::dynamic_pointer_cast<T>(data) = *actualType;
            }
        }
        else
        {
            resourceData.StoredResources[resource->m_filename] = resource;
        }
    }

private:

	struct ResourceData
	{
		std::shared_mutex Mutex;
		std::unordered_map<std::string, std::shared_ptr<Resource>> StoredResources;
	};

	std::unordered_map<std::type_index, ResourceData> m_resources;
	// Project files load in parallel (IOManager::CollectProjectFiles): inserting a type the constructor didn't add
	// rehashed m_resources under another thread's lookup (a double free while opening StarterVFX)
	std::mutex m_resourcesMutex;
	ResourceData& GetData(std::type_index type);

	// Where a file name is in the project. Every load used to walk the whole project folder, which took most of the
	// half minute StarterVFX (58 effects, hundreds of files) needed to open. The index is rebuilt when a name isn't in
	// it or its file is gone, so new and moved files are still found
	std::filesystem::path FindProjectFile(const std::string& filename);
	void RebuildFileIndex();
	std::mutex m_fileIndexMutex;
	std::unordered_map<std::string, std::filesystem::path> m_fileIndex;
	std::filesystem::path m_fileIndexRoot;
};

