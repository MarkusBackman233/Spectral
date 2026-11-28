#pragma once
#include "src/IMGUI/imgui.h"
#include <algorithm>
#include <string>
#include <vector>
#include <filesystem>
#include <functional>
#include "IOManager.h"
#include "Thumbnail.h"
#include <memory>
#include <map>
struct ExampleSelectionWithDeletion : ImGuiSelectionBasicStorage
{
    // Find which item should be Focused after deletion.
    // Call _before_ item submission. Return an index in the before-deletion item list, your item loop should call SetKeyboardFocusHere() on it.
    // The subsequent ApplyDeletionPostLoop() code will use it to apply Selection.
    // - We cannot provide this logic in core Dear ImGui because we don't have access to selection data.
    // - We don't actually manipulate the ImVector<> here, only in ApplyDeletionPostLoop(), but using similar API for consistency and flexibility.
    // - Important: Deletion only works if the underlying ImGuiID for your items are stable: aka not depend on their index, but on e.g. item id/ptr.
    // FIXME-MULTISELECT: Doesn't take account of the possibility focus target will be moved during deletion. Need refocus or scroll offset.
    int ApplyDeletionPreLoop(ImGuiMultiSelectIO* ms_io, int items_count)
    {
        if (Size == 0)
            return -1;

        // If focused item is not selected...
        const int focused_idx = (int)ms_io->NavIdItem;  // Index of currently focused item
        if (ms_io->NavIdSelected == false)  // This is merely a shortcut, == Contains(adapter->IndexToStorage(items, focused_idx))
        {
            ms_io->RangeSrcReset = true;    // Request to recover RangeSrc from NavId next frame. Would be ok to reset even when NavIdSelected==true, but it would take an extra frame to recover RangeSrc when deleting a selected item.
            return focused_idx;             // Request to focus same item after deletion.
        }

        // If focused item is selected: land on first unselected item after focused item.
        for (int idx = focused_idx + 1; idx < items_count; idx++)
            if (!Contains(GetStorageIdFromIndex(idx)))
                return idx;

        // If focused item is selected: otherwise return last unselected item before focused item.
        for (int idx = std::min(focused_idx, items_count) - 1; idx >= 0; idx--)
            if (!Contains(GetStorageIdFromIndex(idx)))
                return idx;

        return -1;
    }

    // Rewrite item list (delete items) + update selection.
    // - Call after EndMultiSelect()
    // - We cannot provide this logic in core Dear ImGui because we don't have access to your items, nor to selection data.
    template<typename ITEM_TYPE>
    void ApplyDeletionPostLoop(ImGuiMultiSelectIO* ms_io, std::vector<ITEM_TYPE>& items, int item_curr_idx_to_select)
    {
        // Rewrite item list (delete items) + convert old selection index (before deletion) to new selection index (after selection).
        // If NavId was not part of selection, we will stay on same item.
        std::vector<ITEM_TYPE> new_items;
        if (static_cast<int>(items.size()) - Size < 0)
        {
            return;
        }

        new_items.reserve(items.size() - Size);
        int item_next_idx_to_select = -1;
        for (int idx = 0; idx < items.size(); idx++)
        {
            if (!Contains(GetStorageIdFromIndex(idx)))
            {
                new_items.push_back(items[idx]);


            }
            if (item_curr_idx_to_select == idx)
                item_next_idx_to_select = new_items.size() - 1;
        }
        items.swap(new_items);

        // Update selection
        Clear();
        if (item_next_idx_to_select != -1 && ms_io->NavIdSelected)
            SetItemSelected(GetStorageIdFromIndex(item_next_idx_to_select), true);
    }
};

class Thumbnail;

struct FileIcon
{
    const char* Glyph;
    ImU32 Color;
};

// Font Awesome glyph and color for a resource type, the glyphs must also be baked into GuiManager's icon font
FileIcon GetFileIcon(ResourceType type);
const char* GetResourceTypeName(ResourceType type);

class FileItem
{
public:
    FileItem(const std::filesystem::path& filename);

    std::string m_filename;
    std::filesystem::path m_path;
    unsigned int m_ID;
    ResourceType m_type;
    bool m_isFolder = false;

    std::shared_ptr<Resource> m_resource = nullptr;
    std::shared_ptr<Thumbnail> m_thumbnail = nullptr;

};


class AssetBrowser
{
public:
    AssetBrowser();
	void Update();

    void RefreshFolder();

    std::vector<FileItem*> GetSelectedItems();
    std::filesystem::path m_currentOpenFolder;

    // The asset browser has keyboard focus, scene shortcuts such as Delete should be ignored
    bool IsFocused() const { return m_focused; }

    // Moves a file or folder, also across drives, and points loaded resources at the new location
    static bool MovePath(const std::filesystem::path& from, const std::filesystem::path& to);

    // Renames a file or folder. Files are referenced by name, so loaded resources, thumbnails and the
    // references in scenes, prefabs and materials are renamed too. newName includes the extension.
    bool RenameAsset(const std::filesystem::path& path, const std::string& newName, bool recordUndo = true);
    // Empty when the file or folder can get the new name, otherwise why it can not
    std::string ValidateRename(const std::filesystem::path& path, const std::string& newName) const;

    // A new material using the shader in the folder, created at the start of the next frame and selected
    void CreateMaterialFromShader(const std::filesystem::path& folder, std::shared_ptr<class Shader> shader)
    {
        QueueOperation([this, folder, shader]() { CreateMaterial(folder, shader); });
    }

private:        // Options
    void AddItems(int count);
    void ClearItems();
    void UpdateLayoutSizes(float avail_width);
    void FileExplorer();
    void Assets();
    void OpenFolder(const std::filesystem::path& folder, bool recordHistory = true);
    void NavigateHistory(int direction);
    void HandleShortcuts();
    void ItemContextMenu();
    // inTree: the name field is drawn in the folder tree instead of the grid
    void BeginRename(const std::filesystem::path& path, bool inTree = false);
    // Inline name editor, returns true while renaming
    void DrawRenameField(float width);
    void DuplicateItems(const std::vector<std::filesystem::path>& paths);
    bool IsProtectedFolder(const std::filesystem::path& path) const;
    std::vector<std::filesystem::path> GetSelectedPaths();
    void FolderTree(const std::filesystem::path& path);
    // Cached listing for the folder tree, the tree is drawn every frame
    const std::vector<std::filesystem::path>& Subfolders(const std::filesystem::path& path);
    // With a shader, the material uses it (shader's context menu Create Material)
    void CreateMaterial(const std::filesystem::path& folder, std::shared_ptr<class Shader> shader = nullptr);
    // A new .hlsl file from Shader::TemplateSource, optionally opened in the code editor
    // terrain = a terrain shader (SpectralTerrain.hlsli) instead of a mesh shader
    void CreateShader(const std::filesystem::path& folder, const std::string& name, bool openInEditor, bool terrain = false);
    bool IsFolderClicked(const std::filesystem::path& folder);
    void Breadcrumbs();
    void DeleteConfirmation();
    // Name dialog for a new Lua script or HLSL shader (m_newFileIsShader)
    void NewScriptDialog();
    // Empty when the name can be used for a new script or shader (extension ".lua" / ".hlsl"), otherwise why it can not
    std::string ValidateScriptName(const std::string& name, const std::string& extension = ".lua");
    void CreateScript(const std::filesystem::path& folder, const std::string& name, bool openInEditor);

    // File operations are queued and run at the start of the next frame, they change the item list being drawn
    void QueueOperation(std::function<void()> operation) { m_pendingOperations.push_back(std::move(operation)); }
    void RequestDelete(std::vector<std::filesystem::path> paths);
    void DeletePaths(const std::vector<std::filesystem::path>& paths);
    void MoveItems(const std::vector<std::filesystem::path>& paths, const std::filesystem::path& folder);
    void CreateFolder(const std::filesystem::path& parent);
    // Makes the last item a drop target that moves dragged assets into the folder
    void AcceptAssetDrop(const std::filesystem::path& folder);
    void SetDragPayload(std::vector<FileItem> items);



    bool            ShowTypeOverlay = true;
    bool            AllowSorting = true;
    bool            AllowDragUnselected = true;
    bool            AllowBoxSelect = true;
    float           IconSize = 128.0f;
    int             IconSpacing = 10;
    int             IconHitSpacing = 4;         // Increase hit-spacing if you want to make it possible to clear or box-select from gaps. Some spacing is required to able to amend with Shift+box-select. Value is small in Explorer.
    bool            StretchSpacing = true;

    bool m_contextOnItem = false;

    std::vector<std::function<void()>> m_pendingOperations;
    std::vector<std::filesystem::path> m_pendingDelete;
    bool m_openDeletePopup = false;
    std::filesystem::path m_pressedFolder;

    // New script / shader dialog
    bool m_openNewScriptPopup = false;
    bool m_newFileIsShader = false;
    bool m_newShaderIsTerrain = false;
    char m_newScriptName[128] = {};
    bool m_openScriptAfterCreate = true;
    std::filesystem::path m_newScriptFolder;
    std::string m_validatedScriptName;
    std::string m_scriptNameError;
    // Selected once the folder is refreshed, e.g. a file that was just created
    std::vector<std::filesystem::path> m_selectAfterRefresh;

    // Inline rename
    std::filesystem::path m_renamePath;
    char m_renameBuffer[256] = {};
    bool m_renameFocus = false;
    bool m_renameInTree = false;
    std::string m_renameError;
    std::string m_renameValidated;

    // Search over the whole project
    char m_search[128] = {};
    bool m_focusSearch = false;

    // Back and forward navigation
    std::vector<std::filesystem::path> m_history;
    int m_historyIndex = -1;
    bool m_revealCurrentFolder = true;
    std::map<std::filesystem::path, std::vector<std::filesystem::path>> m_subfolderCache;

    // Picks up files added or removed outside the editor
    std::filesystem::file_time_type m_folderWriteTime;
    float m_refreshTimer = 0.0f;
    bool m_focused = false;


    // State
    std::vector<FileItem> Items;               // Our items
    std::vector<FileItem> SelectedItems;       // Items being dragged, the drag payload points into them
    ExampleSelectionWithDeletion Selection;     // Our selection (ImGuiSelectionBasicStorage + helper funcs to handle deletion)
    std::unordered_map<unsigned int, unsigned int> ImGuiIdToIndex;               // Our items
    ImGuiID         NextItemId = 0;             // Unique identifier when creating new items
    bool            DeleteSelectionRequested = false; // Deferred deletion request from a menu
    bool            RequestSort = false;        // Deferred sort request
    float           ZoomWheelAccum = 0.0f;      // Mouse wheel accumulator to handle smooth wheels better

    // Calculated sizes for layout, output of UpdateLayoutSizes(). Could be locals but our code is simpler this way.
    ImVec2          LayoutItemSize;
    ImVec2          LayoutItemStep;             // == LayoutItemSize + LayoutItemSpacing
    float           LayoutItemSpacing = 0.0f;
    float           LayoutSelectableSpacing = 0.0f;
    float           LayoutOuterPadding = 0.0f;
    int             LayoutColumnCount = 0;
    int             LayoutLineCount = 0;

};

