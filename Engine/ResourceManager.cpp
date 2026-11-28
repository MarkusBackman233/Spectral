#include "ResourceManager.h"
#include "Effect.h"

ResourceManager::ResourceManager()
{
    m_resources.try_emplace(std::type_index(typeid(Texture)));
    m_resources.try_emplace(std::type_index(typeid(AudioSource)));
    m_resources.try_emplace(std::type_index(typeid(Model)));
    m_resources.try_emplace(std::type_index(typeid(DefaultMaterial)));
    m_resources.try_emplace(std::type_index(typeid(Script)));
    m_resources.try_emplace(std::type_index(typeid(Prefab)));
    m_resources.try_emplace(std::type_index(typeid(AnimationClip)));
    m_resources.try_emplace(std::type_index(typeid(Shader)));
    m_resources.try_emplace(std::type_index(typeid(EffectAsset)));
}

ResourceManager::ResourceData& ResourceManager::GetData(std::type_index type)
{
    std::lock_guard lock(m_resourcesMutex);
    return m_resources[type]; // Map nodes don't move, the reference stays valid after the lock
}

void ResourceManager::RebuildFileIndex()
{
    m_fileIndex.clear();
    m_fileIndexRoot = IOManager::ProjectDirectory;
    std::error_code error;
    for (std::filesystem::recursive_directory_iterator it(IOManager::ProjectDirectory, std::filesystem::directory_options::skip_permission_denied, error), end;
        !error && it != end; it.increment(error))
    {
        if (it->is_regular_file(error))
        {
            // The first one found wins, like the walk this replaces
            m_fileIndex.try_emplace(it->path().filename().string(), it->path());
        }
    }
}

std::filesystem::path ResourceManager::FindProjectFile(const std::string& filename)
{
    std::lock_guard lock(m_fileIndexMutex);
    std::error_code error;
    if (m_fileIndexRoot == IOManager::ProjectDirectory)
    {
        auto it = m_fileIndex.find(filename);
        if (it != m_fileIndex.end() && std::filesystem::is_regular_file(it->second, error))
        {
            return it->second;
        }
    }
    RebuildFileIndex();
    auto it = m_fileIndex.find(filename);
    return it != m_fileIndex.end() ? it->second : std::filesystem::path();
}

void ResourceManager::SaveResources()
{
    for (auto& resourceType : m_resources)
    {
        for (auto& resource : resourceType.second.StoredResources)
        {
            if (resource.second->IsUnsaved())
            {
                resource.second->Save();
                resource.second->SetSaved();
            }
        }
    }
}

void ResourceManager::OnPathMoved(const std::filesystem::path& from, const std::filesystem::path& to)
{
    const std::filesystem::path source = from.lexically_normal();
    for (auto& [type, resourceData] : m_resources)
    {
        std::unique_lock lock(resourceData.Mutex);
        for (auto& [name, resource] : resourceData.StoredResources)
        {
            const std::filesystem::path path = resource->GetPath();
            if (path.empty())
            {
                continue;
            }
            // Either the moved file itself or a file inside a moved folder
            const std::filesystem::path relative = path.lexically_normal().lexically_relative(source);
            if (relative.empty() || *relative.begin() == "..")
            {
                continue;
            }
            resource->SetPath(relative == "." ? to : to / relative);
        }
    }
}

bool ResourceManager::RenameResource(const std::string& oldFilename, const std::string& newFilename)
{
    bool renamed = false;
    for (auto& [type, resourceData] : m_resources)
    {
        std::unique_lock lock(resourceData.Mutex);
        auto it = resourceData.StoredResources.find(oldFilename);
        if (it == resourceData.StoredResources.end())
        {
            continue;
        }
        std::shared_ptr<Resource> resource = it->second;
        resourceData.StoredResources.erase(it);
        resource->m_filename = newFilename;
        resourceData.StoredResources[newFilename] = resource;
        renamed = true;
    }
    return renamed;
}
