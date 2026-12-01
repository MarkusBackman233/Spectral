#pragma once
#ifdef EDITOR
#include "pch.h"
#include "src/IMGUI/ImGuizmo.h"
#include "Matrix.h"
#include "Undo.h"
#include "PropertyWindow.h"
#include "EditorCameraController.h"
#include "ObjectSelector.h"
#include "AssetBrowser.h"
#include "PrefabEditor.h"
#include "EditorScript.h"
#include "LevelBuilder.h"
#include "ProfilerWindow.h"
#include "GameBuilder.h"
#include <unordered_set>
class LevelProperties;
class GameObject;
class ObjectManager;
class Component;
class Texture;
class TerrainEditor;
class TerrainComponent;
class Prefab;
class DefaultMaterial;
struct EditContext;
// The scene's lighting settings when play started (Editor.cpp)
struct PlayLightingSnapshot;


class Editor
{
	friend class PrefabEditor;
	friend class EditorScript;
public:
	Editor();
	~Editor();
	static Editor* GetInstance() {
		static Editor instance;
		return &instance;
	}
	static int ColorPickerMask;
	 
	void PreRender(); 
	void Render();
	void Update(float deltaTime);

	// Model files wait for the import window (ModelImportWindow) unless askModelSettings is false,
	// then they use the last settings chosen in it (editor scripts: "importsplit", "importmaterial")
	void HandleDropFile(const std::vector<std::filesystem::path>& filenames, bool askModelSettings = true);
	void SetModelImportSplit(bool split) { m_importSplit = split; }
	void SetModelImportMaterial(const std::shared_ptr<DefaultMaterial>& material) { m_importMaterial = material; }

	void GameObjectListItem(GameObject* gameObject, const ImGuiTextFilter& filter);

	// translateOnly: a point handle (rope ends...), the gizmo only moves
	bool EditTransform(Math::Matrix& matrix, bool translateOnly = false);

	void SetLevelProperties(LevelProperties* levelProperties) { m_levelProperties = levelProperties; }

	bool IsStarted() const { return m_started; }
	// The game fills the main window while it plays, otherwise it plays in the viewport panel with the editor around it
	bool IsGameFullscreen() const { return m_started && m_gameFullscreen; }
	// A built game (GameBuilder, Main.cpp): plays fullscreen with nothing of the editor drawn, Escape and Shift+F1 are the
	// game's, no imgui.ini. Called before the first frame
	void StartGameMode(const std::string& title);
	bool IsGameMode() const { return m_gameMode; }
	void SetGameFullscreen(bool fullscreen)
	{
		m_gameFullscreen = fullscreen;
		if (m_started)
		{
			UpdateGameViewport();
		}
	}
	// Remembers an object of the scene changed by hand while playing, its components and name are put back when the
	// game stops (runtime changes are reset by the objects themselves)
	void MarkPlayEdit(GameObject* gameObject);
	// While playing: the object's hand made changes (component values, added and removed components, name) are kept when
	// the game stops instead of undone, as they are now. A part of a prefab instance keeps the changes of the whole
	// instance and writes them to the prefab file, so every instance gets them. Transforms are runtime state, not kept
	void KeepPlayEdits(GameObject* gameObject);
	// Every object changed by hand while playing
	void KeepAllPlayEdits();
	void ForgetKeptPlayEdits(GameObject* gameObject);
	enum class PlayEditState
	{
		None,       // not changed by hand while playing
		Changed,    // changed and undone when the game stops
		Kept,       // kept as it is now
	};
	// The state of the object, or of its whole prefab instance
	PlayEditState GetPlayEditState(GameObject* gameObject) const;
	size_t GetPlayEditCount() const { return m_playEditedObjects.size(); }

	void StopSimulation();
	void StartSimulation();
	// Frees the prefab editor's worlds and every component the editor keeps alive (play snapshot, undo), before the
	// engine shuts down
	void Shutdown();
	 
	ImVec2 GetDefaultTextureSize() const { return m_defaultImageSize; }

	void SetPropertyWindow(std::shared_ptr<PropertyWindow> propertyWindow);

	void AddUndoAction(std::shared_ptr<Undo> undo);
	// For widgets that change a value every frame while held (sliders, text fields). Only the first edit of key is kept,
	// it becomes an undo action when no widget is held anymore, so a whole drag is undone at once
	void RecordEdit(const void* key, const std::function<std::shared_ptr<Undo>()>& createUndo);
	void UndoLast();
	size_t GetUndoStackSize() const { return m_undoStack.size(); }
	void TruncateUndoStack(size_t size);
	// Undo never goes below this many actions, used while the terrain editor is open
	void SetUndoFloor(size_t floor) { m_undoFloor = floor; }
	size_t GetUndoFloor() const { return m_undoFloor; }

	PrefabEditor* GetPrefabEditor() { return &m_prefabEditor; }
	// True while the prefab editor's world is the one being edited (its window is drawn, its undo runs)
	bool IsEditingPrefab() const { return m_editingPrefab; }
	// Delete, Ctrl+D, Ctrl+Z... go to the scene or the prefab editor, whichever window has focus
	bool HasKeyboardFocus() const { return m_hasKeyboardFocus; }
	// The object gizmo of the current view is under the mouse or being dragged (from the last time it was drawn)
	bool IsGizmoHovered() const { return m_gizmoHovered; }
	bool IsGizmoInUse() const { return m_gizmoInUse; }
	// ImGuizmo::IsOver for the scene's gizmo (or the level builder's), taken at the start of the frame with this frame's
	// mouse: later in the frame the prefab editor's gizmo is the last one ImGuizmo saw
	bool IsSceneGizmoOver() const { return m_sceneGizmoOver; }
	// Objects that were destroyed and recreated (prefab instances rebuilt after the prefab was saved), the selection and
	// the hierarchy follow them. Destroyed objects without a replacement (nullptr) are dropped
	void ReplaceObjectReferences(const std::unordered_map<GameObject*, GameObject*>& replacements);
	// Prefab instances are read only in the scene, they are changed in the prefab editor so every instance stays the same
	bool IsPrefabLocked(GameObject* gameObject) const;
	// Only the root of a prefab instance can be moved, rotated and scaled in the scene
	bool IsTransformLocked(GameObject* gameObject) const;
	// An object inside a prefab (in the prefab editor, or a part of an instance in the scene) can be saved as a new
	// prefab of its own. The object stays a part of its prefab, the new one is a copy
	bool CanCreatePrefabFrom(GameObject* gameObject) const;
	void CreatePrefabFrom(GameObject* gameObject);
	void OpenPrefabEditor(std::shared_ptr<Prefab> prefab) { m_prefabEditor.Open(prefab); }

	bool IsViewportHovered() const { return m_isViewportHovered; }

	ObjectSelector* GetObjectSelector() { return &m_objectSelector; }
	EditorCameraController* GetEditorCameraController() { return &m_editorCameraController; }
	AssetBrowser* GetAssetBrowser() { return &m_assetBrowser; }

	void OpenTerrainEditor(TerrainComponent* terrainComponent);

	// Saves the open scene, or the prefab while the prefab editor is open
	void SaveScene();
	// Moves the editor camera so the selected objects fill the view (F)
	void FocusSelection();

	LevelBuilder* GetLevelBuilder() { return &m_levelBuilder; }
	void SetLevelBuilderActive(bool active) { m_levelBuilder.SetActive(active); }
	// The whole editor window is saved to path after the next frame is drawn
	void RequestScreenshot(const std::filesystem::path& path) { m_screenshotPath = path; }
	// Tools > Place Reflection Probes: replaces the probes placed last time (ReflectionProbePlacement) with new ones
	// under one parent object, one undo step
	void PlaceReflectionProbes();
	// Translation snap of the object gizmo while the level builder is open, 0 uses the editor's own snap setting
	void SetGizmoGridSnap(float gridSize) { m_gizmoGridSnap = gridSize; }

	void DeselectSelectedResource();

	// Double click action in the asset browser, scenes are opened at the start of the next frame
	void OpenAsset(const std::filesystem::path& path, ResourceType type, std::shared_ptr<Resource> resource);
	// Object whose viewport icon is under the screen position, from the icons drawn last frame
	GameObject* PickViewportIcon(const ImVec2& screenPosition);
	// Closest mesh, brush or terrain under the ray, ignores editor objects
	// materialIndex receives the material slot of the sub mesh that was hit
	bool RaycastScene(const Math::Vector3& origin, const Math::Vector3& direction, float& distance, GameObject*& hitObject, int* materialIndex = nullptr);

	template<typename T>
	bool GetDropResource(std::shared_ptr<T>& outResource)
	{
		static_assert(std::is_base_of<Resource, T>::value, "T must derive from Resource");

		if (ImGui::BeginDragDropTarget())
		{
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSETS_BROWSER_ITEMS"))
			{
				size_t size = payload->DataSize / sizeof(FileItem);
				FileItem* payload_items = (FileItem*)payload->Data;

				for (size_t i = 0; i < size; i++)
				{
					FileItem& item = payload_items[i];

					if (item.m_type != T::StaticType() || !item.m_resource)
						continue;
					outResource = std::static_pointer_cast<T>(item.m_resource);
					ImGui::EndDragDropTarget();
					return true;
				}
			}
			ImGui::EndDragDropTarget();
		}

		return false;
	}

	struct ViewportIcon
	{
		GameObject* Object;
		ImVec2 Position;
		float Radius;
		float Distance;
	};
	enum class HierarchyAction
	{
		None,
		Frame,
		Duplicate,
		Delete,
		Unparent,
		CreateChild,
		DropOn,
		DropOnRoot,
		CreateGroup,
		GroupSelection,
		Ungroup,
		ToggleEnabled,
	};

	// Groups (folders of the hierarchy, GameObject::IsGroup). The current group is where new objects go (Create menu,
	// dropped models and prefabs, new level builder brushes). Null when there is none, or in the prefab editor
	GameObject* GetCurrentGroup();
	void SetCurrentGroup(GameObject* group);
	// Puts a new top level object of the scene into the current group (does nothing without one)
	void PlaceInCurrentGroup(GameObject* object);

	void SwapContext(EditContext& context);

private:
	// Search field, rows and row actions of the hierarchy, drawn inside the "Game Objects" window or the prefab editor
	void HierarchyPanel();
	// Name, transform and components of the selected object
	void ObjectPropertiesPanel();
	// Lighting and post processing settings of the scene
	void SceneSettingsPanel();
	// The items of the Create menu, new objects go in front of the current camera
	void CreateObjectMenuItems(bool allowPrefabs);
	// Draws the view's image filling the current window, its object icons, asset drops and the selected object's gizmo
	void ViewportContents(ID3D11ShaderResourceView* image, bool enableObjectSelection);
	void PropertiesWindow();
	void AssetSelectionEdit();
	void AssetInspector();
	void OpenScene(const std::filesystem::path& scenePath);
	void DrawComponentGizmos();
	void DrawViewportIcons();
	// Prefabs and models are placed where the cursor hits the scene, materials are applied to the mesh under it
	void HandleViewportAssetDrop(const ImGuiPayload* payload);
	void TopMenu();
	void GameObjectsWindow();

	// Hierarchy
	bool HierarchyMatches(GameObject* gameObject, const ImGuiTextFilter& filter);
	// Drag and drop type of hierarchy rows
	const char* HierarchyPayload() const;
	// The running scene's objects can be changed but not created, deleted or rearranged
	bool IsStructureLocked() const;
	// Click on a row: Ctrl toggles, Shift selects the range from the last clicked row
	void HierarchyClick(GameObject* gameObject);
	// Parents every selected object to newParent (nullptr is the scene root), with undo
	void ReparentSelection(GameObject* newParent);
	// A new empty group under parent (nullptr: the scene root), or around the selection (fromSelection: the selected
	// objects move into it, it goes where they were). It is selected and becomes the current group. One undo step
	GameObject* CreateGroup(GameObject* parent, bool fromSelection);
	// Moves the group's children up to its parent and deletes it, one undo step
	void Ungroup(GameObject* group);
	// Turns objects on or off (and so everything below them), one undo step
	void SetEnabledWithUndo(const std::vector<GameObject*>& objects, bool enabled);
	// Id of the current group in the scene, 0 = none
	unsigned long long m_currentGroupId = 0;
	ImGuiTextFilter m_hierarchyFilter;
	// Actions picked while the rows are drawn run after them, they create, delete and move objects
	HierarchyAction m_hierarchyAction = HierarchyAction::None;
	GameObject* m_hierarchyActionTarget = nullptr;
	// Rows in drawing order, the last frame's are used for Shift+click ranges
	std::vector<GameObject*> m_hierarchyRows;
	std::vector<GameObject*> m_hierarchyRowsLast;
	GameObject* m_hierarchyAnchor = nullptr;
	// Clicking an object of a multi selection selects only it on release, so the whole selection can be dragged
	GameObject* m_hierarchyPendingClick = nullptr;
	// An object selected somewhere else (viewport, script) is revealed: its parents open and the list scrolls to it
	GameObject* m_hierarchyLastActive = nullptr;
	GameObject* m_hierarchyReveal = nullptr;
	// "-hierarchytest" checks selection, ordering, search and reparenting in the hierarchy and closes the editor
	void UpdateHierarchySelfTest();
	// "-terraintest": builds a terrain far from the level and checks the brushes, undo, collision, holes and files
	// (TerrainSelfTest.cpp)
	void UpdateTerrainSelfTest();
	// "-vegetationtest": tree presets, LODs, saved tree assets, a painted forest, weather (VegetationSelfTest.cpp)
	void UpdateVegetationSelfTest();
	void UpdateVehicleSelfTest(float deltaTime);
	void UpdateGrabSelfTest(float deltaTime);
	// "-ropetest": ropes hanging, tied to a box and between two points, a moved end, the reset (RopeSelfTest.cpp)
	void UpdateRopeSelfTest(float deltaTime);
	// "-ropedrivetest": in the opened scene, drives the first vehicle that has a rope under it (full throttle, turns,
	// braking) and logs the rope 10 times a second; never saves (RopeSelfTest.cpp)
	void UpdateRopeDriveTest(float deltaTime);
	// "-treecuttest": fells and cuts trees, checks the reset (TreeCutSelfTest.cpp)
	void UpdateTreeCutSelfTest(float deltaTime);
	// "-stresstest": a heavy scene, four camera views measured, stresstest_report.txt (StressTest.cpp)
	void UpdateStressTest();
	// "-playedittest" checks changing the scene while playing (fullscreen and windowed) and undoing it on stop
	void UpdatePlayEditSelfTest();
	// "-scriptpropertytest" checks Properties { ... } of scripts: reading the declaration, saved values, the running script
	void UpdateScriptPropertySelfTest();
	// "-luautiltest" runs checks of the Mathf / Util Lua library in a script
	void UpdateLuaUtilSelfTest();
	// "-armiktest" checks the two bone arm IK solver and the arm auto setup on a made up skeleton
	void UpdateArmIKSelfTest();
	// The whole editor window is written to this file after the next frame is drawn
	std::filesystem::path m_screenshotPath;
	void GameObjectComponentWindow();
	void TransformWindow();

	void DrawObjectOutline(GameObject* gameObject, bool isChildOfSelected);
	void DrawGrid(float scale = 4.0f, int gridSize = 40);
	void Viewport(bool enableObjectSelection = true);
	Math::Vector3 GetPositionInFontOfCamera(float distance);

	LevelProperties* m_levelProperties;
	EditorCameraController m_editorCameraController;

	ImVec2 m_defaultImageSize;

	ImGuizmo::OPERATION m_currentGizmoOperation;
	ImGuizmo::MODE m_currentGizmoMode;
	bool m_useSnap;
	bool m_started;
	bool m_windowsOpen;

	bool m_isViewportHovered;
	bool m_gizmoHovered = false;
	bool m_gizmoInUse = false;
	bool m_sceneGizmoOver = false;
	bool m_hasKeyboardFocus = true;
	bool m_editingPrefab = false;
	// ImGuizmo id of the view's gizmo, so dragging one view's gizmo doesn't move the other's
	int m_gizmoId = 0;
	// Play mode: fullscreen or in the viewport panel (the checkbox next to the play button)
	bool m_gameFullscreen = true;
	// The viewport panel's size the render targets were made for, cleared to make them again
	ImVec2 m_viewportTargetSize = ImVec2(0.0f, 0.0f);
	// Playing in the viewport panel: the game gets the input (and locks the cursor) while the panel has focus
	bool m_gameViewFocused = false;
	bool m_focusGameView = false;

	// The scene as it was when play started, for the objects changed by hand while playing
	struct PlaySnapshot
	{
		std::string Name;
		// The components with their saved state (empty when a component can't be rebuilt from it)
		std::vector<std::pair<std::shared_ptr<Component>, std::string>> Components;
	};
	std::unordered_map<unsigned long long, PlaySnapshot> m_playSnapshot;
	std::unordered_set<unsigned long long> m_playEditedObjects;
	std::unique_ptr<PlayLightingSnapshot> m_playLighting;
	// Objects whose play edits are kept (KeepPlayEdits), as they were when kept
	struct KeptPlayEdit
	{
		struct Entry
		{
			// Index in the play start snapshot, -1 for a component added while playing (or a part of a prefab instance)
			int SnapshotIndex;
			std::shared_ptr<Component> Object;
			int Type;
			std::string State;
		};
		std::string Name;
		std::vector<Entry> Components;
		// A part of a prefab instance goes to the prefab: the child index and name of each step from the instance's root
		std::shared_ptr<Prefab> PrefabAsset;
		std::vector<std::pair<size_t, std::string>> Path;
	};
	std::unordered_map<unsigned long long, KeptPlayEdit> m_playKept;
	// The ids of the edited objects kept together with the object: its whole prefab instance, or only itself
	std::vector<unsigned long long> GetPlayEditGroup(GameObject* gameObject) const;
	KeptPlayEdit CapturePlayEdit(GameObject* gameObject) const;
	bool IsKeptPlayEditCurrent(GameObject* gameObject, const KeptPlayEdit& kept) const;
	// After the play edits were undone: puts the kept state on the object, the undo actions are added to undo
	void ApplyKeptPlayEdit(GameObject* owner, const KeptPlayEdit& kept, std::vector<std::shared_ptr<Undo>>* undo);
	void ApplyKeptPlayEdits();
	// The "Playing" lines at the top of the inspector: what happens to the selected object's changes, keep buttons
	void PlayEditBar(GameObject* selected);
	void CreatePrefabButton(GameObject* selected);
	// The edit mode undo stack is put away while playing, play edits get their own
	std::deque<std::shared_ptr<Undo>> m_editUndoStack;
	// Set when the game stops, the edits are reverted at the start of the next frame, after the scene's reset
	bool m_playRevertPending = false;
	// The render targets follow the play mode: the whole window, or the viewport panel's size
	void UpdateGameViewport();
	void BeginPlayEdits();
	void RevertPlayEdits();

	int m_rightMenuSizeX;
	int m_leftMenuSizeX;
	int m_bottomMenuSizeY;

	ImGuiWindowFlags m_defaultWindowFlags;
	ImGuiViewport* m_mainViewport;

	ObjectSelector m_objectSelector;
	AssetBrowser m_assetBrowser;
	std::shared_ptr<PropertyWindow> m_propertyWindow;
	std::shared_ptr<TerrainEditor> m_terrainEditor;

	void CommitPendingEdits();

	std::deque<std::shared_ptr<Undo>> m_undoStack;
	size_t m_undoFloor = 0;
	std::vector<std::pair<const void*, std::shared_ptr<Undo>>> m_pendingEdits;
	size_t m_undoFloorBeforeTerrainEditor = 0;

	PrefabEditor m_prefabEditor;
	LevelBuilder m_levelBuilder;
	// "-editorscript <file>" input playback
	EditorScript m_script;
	float m_gizmoGridSnap = 0.0f;

	std::shared_ptr<Resource> m_selectedResource;
	std::filesystem::path m_selectedAssetPath;
	ResourceType m_selectedAssetType = ResourceType::Num;
	// Cached text preview of the selected script, reloaded when the file changes
	std::string m_selectedAssetText;
	std::filesystem::file_time_type m_selectedAssetTextTime;

	std::filesystem::path m_pendingScene;
	bool m_pendingNewScene = false;
	// Dropped model files waiting for the import window, the front one is shown
	std::deque<std::filesystem::path> m_pendingModelImports;
	// Inspected when a file reaches the front of the queue
	std::filesystem::path m_importInfoFile;
	bool m_importInfoValid = false;
	bool m_importInfoAnimated = false;
	uint32_t m_importInfoMeshes = 0;
	uint32_t m_importInfoObjects = 0;
	uint32_t m_importInfoMaterials = 0;
	// Kept between imports, the window starts with the last choice
	bool m_importSplit = false;
	std::shared_ptr<DefaultMaterial> m_importMaterial;
	void ModelImportWindow();
	void ImportModelFile(const std::filesystem::path& file);
	// Asks to save and clears the scene, false when the user cancelled or it can not change now
	bool PrepareSceneChange(const char* title);
	void NewScene();
	bool m_showImGuiDemo = false;
	ProfilerWindow m_profilerWindow;
	GameBuilder m_gameBuilder;
	bool m_gameMode = false;
	std::string m_windowTitleScene;

	std::vector<ViewportIcon> m_viewportIcons;
};

// Everything the editor's panels, viewport tools and undo work on. The scene's is in Editor's members, the prefab
// editor keeps its own and swaps it in (Editor::SwapContext) while it works, so the same hierarchy, inspector, gizmos
// and undo work on its world
struct EditContext
{
	ObjectSelector Selector;
	EditorCameraController CameraController;
	std::deque<std::shared_ptr<Undo>> UndoStack;
	size_t UndoFloor = 0;
	std::vector<std::pair<const void*, std::shared_ptr<Undo>>> PendingEdits;
	std::shared_ptr<PropertyWindow> OpenPropertyWindow;
	std::vector<Editor::ViewportIcon> ViewportIcons;
	bool ViewportHovered = false;
	bool GizmoHovered = false;
	bool GizmoInUse = false;
	bool HasKeyboardFocus = false;
	bool EditingPrefab = false;
	int GizmoId = 0;
	ImGuiTextFilter HierarchyFilter;
	Editor::HierarchyAction HierarchyActionPending = Editor::HierarchyAction::None;
	GameObject* HierarchyActionTarget = nullptr;
	std::vector<GameObject*> HierarchyRows;
	std::vector<GameObject*> HierarchyRowsLast;
	GameObject* HierarchyAnchor = nullptr;
	GameObject* HierarchyPendingClick = nullptr;
	GameObject* HierarchyLastActive = nullptr;
	GameObject* HierarchyReveal = nullptr;
};

#endif