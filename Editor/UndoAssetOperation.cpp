#include "UndoAssetOperation.h"
#include "AssetBrowser.h"
#include "Editor.h"

namespace fs = std::filesystem;

UndoAssetOperation::UndoAssetOperation(std::vector<Move> moves, fs::path trashFolder, std::vector<fs::path> createdFolders)
    : m_moves(std::move(moves))
    , m_trashFolder(std::move(trashFolder))
    , m_createdFolders(std::move(createdFolders))
{
}

UndoAssetOperation::~UndoAssetOperation()
{
    if (!m_undone && !m_trashFolder.empty())
    {
        std::error_code error;
        fs::remove_all(m_trashFolder, error);
    }
}

void UndoAssetOperation::AddCreatedFile(const fs::path& file)
{
    std::error_code error;
    m_createdFiles.emplace_back(file, fs::last_write_time(file, error));
}

void UndoAssetOperation::AddRename(const fs::path& from, const fs::path& to)
{
    m_renames.push_back({ from, to });
}

void UndoAssetOperation::Execute()
{
    m_undone = true;

    for (auto it = m_renames.rbegin(); it != m_renames.rend(); ++it)
    {
        Editor::GetInstance()->GetAssetBrowser()->RenameAsset(it->To, it->From.filename().string(), false);
    }

    for (const auto& [file, writeTime] : m_createdFiles)
    {
        // Never throw away work, a file that was edited after it was created is kept
        std::error_code error;
        if (!fs::exists(file, error))
        {
            continue; // already deleted or moved
        }
        if (fs::last_write_time(file, error) != writeTime)
        {
            Logger::Error("{} was edited since it was created, it was kept", file.filename().string());
            continue;
        }
        fs::remove(file, error);
    }

    // Move everything back in reverse order, later moves may depend on earlier ones
    for (auto it = m_moves.rbegin(); it != m_moves.rend(); ++it)
    {
        std::error_code error;
        if (fs::exists(it->From, error))
        {
            Logger::Error("Can not undo, {} already exists", it->From.string());
            continue;
        }
        AssetBrowser::MovePath(it->To, it->From);
    }

    for (const auto& folder : m_createdFolders)
    {
        // Only empty folders are removed, anything put in them since is kept
        std::error_code error;
        if (!fs::remove(folder, error) && fs::exists(folder))
        {
            Logger::Error("Folder {} is not empty, it was kept", folder.string());
        }
    }

    if (!m_trashFolder.empty())
    {
        std::error_code error;
        fs::remove_all(m_trashFolder, error);
    }

    Editor::GetInstance()->GetAssetBrowser()->RefreshFolder();
}
