#pragma once
#include "Undo.h"
#include <filesystem>

// Undoes asset browser file operations. Deleted assets are moved into a trash folder outside the project,
// undo moves them back. The trash is removed for good when the undo action is dropped without being undone.
class UndoAssetOperation :
    public Undo
{
public:
    struct Move
    {
        std::filesystem::path From;
        std::filesystem::path To;
    };

    UndoAssetOperation(std::vector<Move> moves, std::filesystem::path trashFolder = {}, std::vector<std::filesystem::path> createdFolders = {});
    ~UndoAssetOperation() override;

    void Execute() override;

    // A new file, undo removes it unless it was edited since
    void AddCreatedFile(const std::filesystem::path& file);
    // A renamed file or folder, undo renames it back including the references that were updated
    void AddRename(const std::filesystem::path& from, const std::filesystem::path& to);

private:
    std::vector<Move> m_moves;
    std::filesystem::path m_trashFolder;
    std::vector<std::filesystem::path> m_createdFolders;
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> m_createdFiles;
    std::vector<Move> m_renames;
    bool m_undone = false;
};
