#pragma once
#include <memory>
#include <vector>
#include <filesystem>
#include <string>
#include <unordered_map>
#include "Matrix.h"
#include "RenderManager.h"
#include "src/IMGUI/imgui.h"

class Prefab;
class EffectAsset;
class EffectEditor;
class EffectComponent;
class GameObject;
class ObjectManager;
class PerspectiveCamera;
struct EditContext;

// The editor's second OS window, like Unreal's asset editors: one tab per open prefab or effect (.vfx, EffectEditor
// draws its contents over a preview world playing it), plus a "Scene (Playing)" tab
// with the running scene's hierarchy and inspector while the game plays fullscreen, opened with Shift+F1.
// Every prefab is edited as a copy in a world of its own (its own ObjectManager) with its own camera, viewport,
// hierarchy, details, selection and undo. Saving writes the prefab file and refreshes every instance in the scene.
class PrefabEditor
{
public:
	PrefabEditor();
	~PrefabEditor();

	// Opens the prefab in a new tab, or selects its tab when it is open already
	void Open(std::shared_ptr<Prefab> prefab);
	// Opens the effect in a new tab (its preview world plays it), or selects its tab
	void Open(std::shared_ptr<EffectAsset> effect);
	// Saves the prefab of the open tab, false when it is not open or can not be saved now (while playing)
	bool Save(const std::shared_ptr<Prefab>& prefab);
	// Closes the prefab's tab without asking
	void Close(const std::shared_ptr<Prefab>& prefab);
	// Closes every tab without asking
	void CloseAll();
	// The prefab's file was written somewhere else: an open tab without unsaved changes shows the new version
	void Reload(const std::shared_ptr<Prefab>& prefab);
	// The running scene's tab while the game plays fullscreen (Shift+F1), brings the window to the front
	void ShowPlayingScene(bool show);
	bool IsShowingPlayingScene() const { return m_showPlayingScene; }
	// CloseAll and frees everything right away, at shutdown when no frame is drawn anymore
	void Shutdown();

	bool IsOpen() const { return !m_documents.empty(); }
	bool IsOpen(const std::shared_ptr<Prefab>& prefab) const { return FindDocument(prefab) != nullptr; }
	// The root of one of the edited prefab copies
	bool IsRoot(const GameObject* gameObject) const;
	// The prefab whose world is being worked on (inside its window), nullptr otherwise
	std::shared_ptr<Prefab> GetEditedPrefab() const;

	// Draws the window and handles its keys, call every editor frame (before the scene's viewport)
	void Update(float deltaTime);
	// Renders the selected prefab tab's world into its viewport image, call after everything else drew this frame
	void RenderView();
	// The window had keyboard focus in the last frame
	bool HasFocus() const { return m_focused; }
	// Points the selected tab's camera (editor scripts: prefabcamera)
	bool LookAt(const Math::Vector3& position, const Math::Vector3& target);

	// Creates a linked instance of the prefab in the scene
	static GameObject* Instantiate(std::shared_ptr<Prefab> prefab, const Math::Vector3& position);

	// Writes the hierarchy to the prefab file, reloads the prefab and rebuilds every scene instance of it.
	// instanceToKeep is not rebuilt (the object the changes come from). Call it while the scene is the active world
	static bool WritePrefab(std::shared_ptr<Prefab> prefab, GameObject* root, GameObject* instanceToKeep);

	static std::filesystem::path GetPrefabPath(const std::shared_ptr<Prefab>& prefab);

	// Saves a copy of the object and its children as a new prefab file named after it (Name_1... when the name is taken,
	// existing prefabs are never replaced). Its rotation and scale are kept, the position isn't. The object isn't changed
	static std::shared_ptr<Prefab> CreatePrefabFromObject(GameObject* gameObject);

	// Replaces an object with a fresh linked copy of the prefab, keeping its transform, parent, id and visibility
	static GameObject* RebuildInstance(GameObject* instance, std::shared_ptr<Prefab> prefab);

	// Handles the "-openprefab <name>" launch argument and the automated check of the prefab editor ("-prefabtest"),
	// the check restores the prefab files afterwards.
	void UpdateSelfTest();

private:
	// One open prefab: its tab, world, camera, view and edit state
	struct Document
	{
		Document();
		~Document();

		std::shared_ptr<Prefab> Asset;
		// Effect tabs: the effect, its editor and the preview object playing it (Root)
		std::shared_ptr<EffectAsset> Effect;
		std::unique_ptr<EffectEditor> EffectUI;
		GameObject* Root = nullptr;
		GameObject* PreviewLight = nullptr;
		std::unique_ptr<ObjectManager> World;
		std::unique_ptr<PerspectiveCamera> Camera;
		std::unique_ptr<EditContext> Context;
		RenderManager::ViewTarget View;
		// The viewport rectangle on screen, swapped into the RenderManager in editor scopes
		Math::Vector2 ViewportPosition;
		Math::Vector2 ViewportSize;
		bool ViewportHovered = false;
		bool ViewportVisible = false;
		// The right mouse button was pressed in this viewport and moves its camera while held
		bool CameraDrag = false;
		bool SelectTab = false;

		// Change detection, the serialized prefab at open or the last save
		std::string SavedState;
		bool Dirty = false;
		float DirtyCheckTimer = 0.0f;
	};

	// While a scope is open the document's world, camera and lines are the current ones (ObjectManager::GetInstance,
	// Render::GetCamera, Render::DrawLine). An editor scope also swaps in the editor's selection, undo, hierarchy state
	// and viewport rectangle (Editor::SwapContext). Scopes of the same document nest
	class Scope
	{
	public:
		Scope(PrefabEditor& prefabEditor, Document& document, bool editorContext);
		~Scope();
	private:
		PrefabEditor& m_prefabEditor;
	};
	void BeginScope(Document& document, bool editorContext);
	void EndScope();

	enum class Action
	{
		None,
		Save,
		SaveAndClose,
		Close,
		RequestClose,
	};
	struct PendingAction
	{
		Document* Target;
		Action Type;
	};

	Document* FindDocument(const std::shared_ptr<Prefab>& prefab) const;
	Document* FindDocument(const std::shared_ptr<EffectAsset>& effect) const;
	void OpenEffectDocument(std::shared_ptr<EffectAsset> effect);
	static std::string DocumentName(const Document& document);
	EffectComponent* PreviewEffect(Document& document) const;
	void OpenDocument(std::shared_ptr<Prefab> prefab);
	void CloseDocument(Document* document);
	bool SaveDocument(Document* document);
	// Closes right away when there is nothing to save, otherwise asks first
	void RequestClose(Document* document);
	bool IsDirty(Document& document);

	// Inside an editor scope of the document. Actions that leave its world (save, close) are returned and run after it
	Action DrawDocument(Document& document, float deltaTime);
	void DrawViewport(Document& document, float deltaTime);
	// The running scene's hierarchy and inspector, in the scene's own edit context
	void DrawPlayingScene();
	void DrawDiscardPopup();
	void FrameCamera(Document& document);
	std::string SerializeRoot(const Document& document) const;
	size_t CountSceneInstances(const std::shared_ptr<Prefab>& prefab) const;

	std::vector<std::unique_ptr<Document>> m_documents;
	// Closed this frame, destroyed at the start of the next one (see CloseDocument)
	std::vector<std::unique_ptr<Document>> m_closedDocuments;
	// The selected prefab tab, drawn this frame and rendered by RenderView
	Document* m_drawnDocument = nullptr;

	Document* m_scopeDocument = nullptr;
	int m_scopeDepth = 0;
	bool m_scopeIsEditor = false;

	bool m_focused = false;
	bool m_focusWindow = false;
	// The scene tab was asked for (Shift+F1 while playing fullscreen), the OS window is brought to the front once it exists
	bool m_showPlayingScene = false;
	bool m_selectSceneTab = false;
	bool m_raiseWindow = false;
	// Middle of the window, the discard question opens there
	ImVec2 m_windowCenter = ImVec2(0.0f, 0.0f);

	// Tabs waiting to be closed: the first one with unsaved changes is asked about, the rest wait for the answer
	std::vector<Document*> m_closeQueue;
	Document* m_discardDocument = nullptr;
	bool m_openDiscardPopup = false;
};
