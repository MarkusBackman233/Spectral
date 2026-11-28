#include "PrefabEditor.h"
#include "EffectEditor.h"
#include "EffectComponent.h"
#include "Effect.h"
#include <Windows.h>
#include "src/IMGUI/imgui.h"
#include "src/IMGUI/imgui_internal.h"
#include "Editor.h"
#include "EditorUtils.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "ComponentFactory.h"
#include "ResourceManager.h"
#include "IOManager.h"
#include "Prefab.h"
#include "MeshComponent.h"
#include "LightComponent.h"
#include "Light.h"
#include "Model.h"
#include "Json.h"
#include "UndoCreateGameObject.h"
#include "MathFunctions.h"
#include "iRender.h"
#include "iInput.h"
#include "PerspectiveCamera.h"
#include "RenderManager.h"
#include <fstream>
#include "Thumbnail.h"
#include "TimeManager.h"

namespace
{
	const char* PreviewLightName = "__PrefabPreviewLight";
	const char* WindowId = "###PrefabEditor";
	const ImVec4 AccentColor(0.45f, 0.75f, 1.0f, 1.0f);

	// Snapshot of the active world, the object set changes while we iterate
	std::vector<GameObject*> GetAllGameObjects()
	{
		std::vector<GameObject*> objects;
		for (const auto& object : ObjectManager::GetInstance()->GetGameObjects())
		{
			objects.push_back(object.get());
		}
		return objects;
	}

	void ExpandBounds(GameObject* gameObject, const Math::Vector3& center, float& radius)
	{
		float objectRadius = 0.25f;
		if (auto mesh = gameObject->GetComponentOfType<MeshComponent>())
		{
			if (auto model = mesh->GetMesh())
			{
				const Math::Vector3 halfExtents = (model->GetBoundingBoxMax() - model->GetBoundingBoxMin()) * 0.5f;
				const Math::Vector3 scale = gameObject->GetWorldMatrix().GetScale();
				objectRadius = (halfExtents * scale).Length();
			}
		}
		const float distance = (gameObject->GetWorldMatrix().GetPosition() - center).Length();
		radius = std::max(radius, distance + objectRadius);
		for (GameObject* child : gameObject->GetChildren())
		{
			ExpandBounds(child, center, radius);
		}
	}

	void ZeroTranslation(Json::Object& object, const char* key)
	{
		auto it = object.find(key);
		if (it == object.end())
		{
			return;
		}
		auto& matrix = it->second.AsArrayRef();
		if (matrix.size() == 16)
		{
			matrix[12] = Json(0.0f);
			matrix[13] = Json(0.0f);
			matrix[14] = Json(0.0f);
		}
	}

	// The object and everything below it, for references to objects that are about to be destroyed
	void CollectHierarchy(GameObject* gameObject, std::unordered_map<GameObject*, GameObject*>& replacements)
	{
		replacements[gameObject] = nullptr;
		for (GameObject* child : gameObject->GetChildren())
		{
			CollectHierarchy(child, replacements);
		}
	}
}

std::filesystem::path PrefabEditor::GetPrefabPath(const std::shared_ptr<Prefab>& prefab)
{
	std::filesystem::path path = prefab->GetPath();
	if (path.empty())
	{
		path = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Prefab>().Folder / prefab->GetFilename();
	}
	return path;
}

std::shared_ptr<Prefab> PrefabEditor::CreatePrefabFromObject(GameObject* gameObject)
{
	if (gameObject == nullptr)
	{
		return nullptr;
	}
	const auto& resourceData = IOManager::GetResourceData<ResourceType::Prefab>();
	const std::filesystem::path folder = IOManager::ProjectDirectory / resourceData.Folder;
	std::filesystem::create_directories(folder);

	// The file name is the root's name (scenes find prefabs by it), without characters a file name can't have
	std::string baseName = gameObject->GetName();
	for (char& c : baseName)
	{
		if (std::string("\\/:*?\"<>|").find(c) != std::string::npos)
		{
			c = '_';
		}
	}
	if (baseName.empty())
	{
		baseName = "Prefab";
	}
	std::string name = baseName;
	for (int i = 1; std::filesystem::exists(folder / (name + resourceData.SpectralExtension)); i++)
	{
		name = baseName + "_" + std::to_string(i);
	}
	const std::filesystem::path path = folder / (name + resourceData.SpectralExtension);

	Json json = IOManager::SaveGameObject(gameObject);
	Json::Object& object = json.AsObjectRef();
	object.erase("IsPrefab");
	// The new prefab's root has no parent: its world matrix (without the position) is also its local one
	object.erase("ParentBone");
	object.insert_or_assign("Name", Json(name));
	ZeroTranslation(object, "Matrix");
	auto matrix = object.find("Matrix");
	if (matrix != object.end())
	{
		const Json world = matrix->second;
		object.insert_or_assign("LocalMatrix", world);
	}
	Json::Serialize(json, path);

	auto prefab = ResourceManager::GetInstance()->GetResource<Prefab>(path);
	if (!prefab)
	{
		Logger::Error("Could not create prefab {}", path.string());
		return nullptr;
	}
	prefab->Reload(path);
	prefab->SetPath(path);
	Logger::Info("Created prefab {} from {}", path.filename().string(), gameObject->GetName());
	return prefab;
}

GameObject* PrefabEditor::Instantiate(std::shared_ptr<Prefab> prefab, const Math::Vector3& position)
{
	if (!prefab || !prefab->GetPrefabRoot())
	{
		return nullptr;
	}
	GameObject* prefabRoot = prefab->GetPrefabRoot();
	GameObject* instance = ObjectManager::GetInstance()->CreateObject(prefabRoot->GetName());
	Editor::GetInstance()->AddUndoAction(std::make_shared<UndoCreateGameObject>(instance));
	EditorUtils::DuplicateGameObject(instance, prefabRoot);
	// Linking the instance is what makes "Apply prefab changes" and saving the scene work for it
	instance->SetPrefab(prefab);
	Editor::GetInstance()->PlaceInCurrentGroup(instance);
	instance->SetPosition(position);
	return instance;
}

bool PrefabEditor::WritePrefab(std::shared_ptr<Prefab> prefab, GameObject* root, GameObject* instanceToKeep)
{
	// The root can be in another world (the prefab editor's), the instances are rebuilt in the active one
	if (!prefab || !root)
	{
		return false;
	}

	const std::filesystem::path path = GetPrefabPath(prefab);
	std::filesystem::create_directories(path.parent_path());

	// Scenes find the prefab of an instance by the name of its root, so the root keeps the file name
	const std::string prefabName = path.stem().string();
	if (root->GetName() != prefabName)
	{
		Logger::Info("Prefab root renamed back to {} to match its file", prefabName);
		root->SetName(prefabName);
	}

	Json json = IOManager::SaveGameObject(root);
	Json::Object& object = json.AsObjectRef();
	object.erase("IsPrefab");
	// The prefab is spawned relative to where it is placed, only rotation and scale of the root are kept
	ZeroTranslation(object, "Matrix");
	ZeroTranslation(object, "LocalMatrix");
	Json::Serialize(json, path);

	prefab->Reload(path);
	prefab->SetPath(path);
	if (!prefab->GetPrefabRoot())
	{
		Logger::Error("Could not reload prefab {}", path.string());
		return false;
	}

	// Rebuild every instance in the scene from the new prefab, keeping transform, parent, id and visibility
	struct InstanceData
	{
		GameObject* Object;
		GameObject* Parent;
		Math::Matrix World;
		size_t Id;
		bool Active;
		bool Enabled;
	};
	std::vector<InstanceData> instances;
	for (GameObject* gameObject : GetAllGameObjects())
	{
		if (gameObject->GetPrefab() == prefab && gameObject != instanceToKeep)
		{
			instances.push_back(InstanceData{ gameObject, gameObject->GetParent(), gameObject->GetWorldMatrix(), static_cast<size_t>(gameObject->GetId()), !gameObject->IsRemoved(), gameObject->IsEnabled() });
		}
	}

	// The editor's selection and hierarchy may point at the old objects, they follow the new instances
	std::unordered_map<GameObject*, GameObject*> replacements;
	for (const InstanceData& data : instances)
	{
		CollectHierarchy(data.Object, replacements);
	}
	for (const InstanceData& data : instances)
	{
		ObjectManager::GetInstance()->Destroy(data.Object);
	}

	for (const InstanceData& data : instances)
	{
		// Same id, so undo actions that refer to the instance still find it
		GameObject* instance = ObjectManager::GetInstance()->CreateObject(prefabName, false, data.Id);
		EditorUtils::DuplicateGameObject(instance, prefab->GetPrefabRoot());
		instance->SetPrefab(prefab);
		if (data.Parent && ObjectManager::GetInstance()->IsAlive(data.Parent))
		{
			instance->SetParent(data.Parent);
		}
		instance->SetWorldMatrix(data.World);
		instance->SetEnabled(data.Enabled);
		if (!data.Active)
		{
			instance->SetActive(false);
		}
		replacements[data.Object] = instance;
	}
	Editor::GetInstance()->ReplaceObjectReferences(replacements);

	if (instanceToKeep && instanceToKeep != root)
	{
		instanceToKeep->SetPrefab(prefab);
	}

	// The asset browser preview shows the new version too
	ThumbnailManager::RegenerateThumbnail(prefab.get());

	Logger::Info("Saved prefab {} and updated {} instance(s)", path.filename().string(), instances.size());
	return true;
}

GameObject* PrefabEditor::RebuildInstance(GameObject* instance, std::shared_ptr<Prefab> prefab)
{
	ObjectManager* objectManager = ObjectManager::GetInstance();
	if (!prefab || !prefab->GetPrefabRoot() || !objectManager->IsAlive(instance))
	{
		return nullptr;
	}
	GameObject* parent = instance->GetParent();
	const Math::Matrix world = instance->GetWorldMatrix();
	const size_t id = static_cast<size_t>(instance->GetId());
	const bool active = !instance->IsRemoved();
	const bool enabled = instance->IsEnabled();
	std::unordered_map<GameObject*, GameObject*> replacements;
	CollectHierarchy(instance, replacements);
	objectManager->Destroy(instance);

	GameObject* rebuilt = objectManager->CreateObject(prefab->GetPrefabRoot()->GetName(), false, id);
	EditorUtils::DuplicateGameObject(rebuilt, prefab->GetPrefabRoot());
	rebuilt->SetPrefab(prefab);
	if (parent && objectManager->IsAlive(parent))
	{
		rebuilt->SetParent(parent);
	}
	rebuilt->SetWorldMatrix(world);
	rebuilt->SetEnabled(enabled);
	if (!active)
	{
		rebuilt->SetActive(false);
	}
	replacements[instance] = rebuilt;
	Editor::GetInstance()->ReplaceObjectReferences(replacements);
	return rebuilt;
}


PrefabEditor::PrefabEditor() = default;
PrefabEditor::~PrefabEditor() = default;
PrefabEditor::Document::Document() = default;
PrefabEditor::Document::~Document() = default;

PrefabEditor::Scope::Scope(PrefabEditor& prefabEditor, Document& document, bool editorContext)
	: m_prefabEditor(prefabEditor)
{
	m_prefabEditor.BeginScope(document, editorContext);
}

PrefabEditor::Scope::~Scope()
{
	m_prefabEditor.EndScope();
}

void PrefabEditor::BeginScope(Document& document, bool editorContext)
{
	if (m_scopeDepth++ > 0)
	{
		Assert(m_scopeDocument == &document, "Prefab editor scopes of different prefabs can not nest");
		return;
	}
	m_scopeDocument = &document;
	m_scopeIsEditor = editorContext;
	RenderManager* renderManager = RenderManager::GetInstance();
	ObjectManager::SetActiveInstance(document.World.get());
	renderManager->SwapCamera(document.Camera);
	renderManager->GetLineRenderer()->SwapLineSet();
	if (m_scopeIsEditor)
	{
		Editor::GetInstance()->SwapContext(*document.Context);
		renderManager->SwapViewportRect(document.ViewportPosition, document.ViewportSize);
	}
}

void PrefabEditor::EndScope()
{
	if (--m_scopeDepth > 0)
	{
		return;
	}
	// Every swap undoes itself
	Document& document = *m_scopeDocument;
	RenderManager* renderManager = RenderManager::GetInstance();
	if (m_scopeIsEditor)
	{
		renderManager->SwapViewportRect(document.ViewportPosition, document.ViewportSize);
		Editor::GetInstance()->SwapContext(*document.Context);
	}
	renderManager->GetLineRenderer()->SwapLineSet();
	renderManager->SwapCamera(document.Camera);
	ObjectManager::SetActiveInstance(nullptr);
	m_scopeDocument = nullptr;
}

PrefabEditor::Document* PrefabEditor::FindDocument(const std::shared_ptr<Prefab>& prefab) const
{
	for (const auto& document : m_documents)
	{
		if (document->Asset == prefab)
		{
			return document.get();
		}
	}
	return nullptr;
}

bool PrefabEditor::IsRoot(const GameObject* gameObject) const
{
	for (const auto& document : m_documents)
	{
		if (gameObject != nullptr && gameObject == document->Root)
		{
			return true;
		}
	}
	return false;
}

PrefabEditor::Document* PrefabEditor::FindDocument(const std::shared_ptr<EffectAsset>& effect) const
{
	for (const auto& document : m_documents)
	{
		if (document->Effect && document->Effect == effect)
		{
			return document.get();
		}
	}
	return nullptr;
}

std::string PrefabEditor::DocumentName(const Document& document)
{
	return document.Effect ? document.Effect->GetFilename() : document.Asset ? document.Asset->GetFilename() : std::string();
}

EffectComponent* PrefabEditor::PreviewEffect(Document& document) const
{
	if (!document.Effect || !document.World || !document.World->IsAlive(document.Root))
	{
		return nullptr;
	}
	return document.Root->GetComponentOfType<EffectComponent>().get();
}

void PrefabEditor::Open(std::shared_ptr<EffectAsset> effect)
{
	if (!effect)
	{
		return;
	}
	m_focusWindow = true;
	if (Document* document = FindDocument(effect))
	{
		document->SelectTab = true;
		return;
	}
	OpenEffectDocument(effect);
}

void PrefabEditor::OpenEffectDocument(std::shared_ptr<EffectAsset> effect)
{
	auto owned = std::make_unique<Document>();
	Document& document = *owned;
	document.Effect = effect;
	document.EffectUI = std::make_unique<EffectEditor>(effect);
	document.World = std::make_unique<ObjectManager>();
	document.Camera = std::make_unique<PerspectiveCamera>(90.0f, 0.1f, 2000.0f, Math::Vector2(16.0f, 9.0f));
	document.Context = std::make_unique<EditContext>();
	document.Context->EditingPrefab = true;
	static int nextEffectGizmoId = 1000;
	document.Context->GizmoId = nextEffectGizmoId++;
	document.Context->CameraController.m_speed = 5.0f;
	document.Context->CameraController.m_useImGuiInput = true;
	document.SelectTab = true;
	m_documents.push_back(std::move(owned));
	{
		Scope scope(*this, document, true);
		document.PreviewLight = document.World->CreateObject(PreviewLightName);
		auto lightComponent = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(document.PreviewLight, Component::Type::Light));
		lightComponent->GetLight()->Type = Light::LightType::Directional;
		document.PreviewLight->AddComponent(lightComponent);
		document.PreviewLight->SetWorldMatrix(Math::Matrix::MakeRotationX(Math::ConvertToRadians(55.0f)) * Math::Matrix::MakeRotationY(Math::ConvertToRadians(30.0f)));

		// A floor to see the effect against (and land on)
		GameObject* ground = document.World->CreateObject("Ground");
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(ground, Component::Type::Mesh));
		ground->AddComponent(mesh);
		mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube", true));
		Math::Matrix groundMatrix = Math::Matrix::MakeScale(Math::Vector3(12.0f, 0.02f, 12.0f));
		// Its top 5 mm under y = 0: level with the editor grid the lines z-fought with it and broke into dots
		groundMatrix.SetPosition(Math::Vector3(0.0f, -0.015f, 0.0f));
		ground->SetWorldMatrix(groundMatrix);

		document.Root = document.World->CreateObject(effect->GetFilename());
		auto component = std::static_pointer_cast<EffectComponent>(ComponentFactory::CreateComponent(document.Root, Component::Type::Particle));
		document.Root->AddComponent(component);
		component->SetEffect(effect->GetFilename());
		Editor::GetInstance()->GetEditorCameraController()->LookAt(Math::Vector3(1.6f, 1.6f, -2.8f), Math::Vector3(0.0f, 0.9f, 0.0f));
		RenderManager::GetInstance()->GetCamera()->CreateViewAndPerspective();
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(document.Root);
	}
	document.SavedState = effect->ToJson().ToString();
}

std::shared_ptr<Prefab> PrefabEditor::GetEditedPrefab() const
{
	return m_scopeDocument && m_scopeIsEditor ? m_scopeDocument->Asset : nullptr;
}

void PrefabEditor::Open(std::shared_ptr<Prefab> prefab)
{
	if (!prefab || !prefab->GetPrefabRoot())
	{
		return;
	}
	m_focusWindow = true;
	if (Document* document = FindDocument(prefab))
	{
		document->SelectTab = true;
		return;
	}
	OpenDocument(prefab);
}

void PrefabEditor::OpenDocument(std::shared_ptr<Prefab> prefab)
{
	auto owned = std::make_unique<Document>();
	Document& document = *owned;
	document.Asset = prefab;
	document.World = std::make_unique<ObjectManager>();
	document.Camera = std::make_unique<PerspectiveCamera>(90.0f, 0.1f, 2000.0f, Math::Vector2(16.0f, 9.0f));
	document.Context = std::make_unique<EditContext>();
	document.Context->EditingPrefab = true;
	// Every prefab's gizmo has its own id, the scene's keeps ImGuizmo's default
	static int nextGizmoId = 1;
	document.Context->GizmoId = nextGizmoId++;
	document.Context->CameraController.m_speed = 5.0f;
	document.Context->CameraController.m_useImGuiInput = true;
	document.SelectTab = true;
	m_documents.push_back(std::move(owned));

	{
		Scope scope(*this, document, true);

		// A light so the prefab is visible without the scene's lights. It is the sun of this world, so it casts shadows
		document.PreviewLight = document.World->CreateObject(PreviewLightName);
		auto lightComponent = std::static_pointer_cast<LightComponent>(ComponentFactory::CreateComponent(document.PreviewLight, Component::Type::Light));
		lightComponent->GetLight()->Type = Light::LightType::Directional;
		document.PreviewLight->AddComponent(lightComponent);
		document.PreviewLight->SetWorldMatrix(Math::Matrix::MakeRotationX(Math::ConvertToRadians(55.0f)) * Math::Matrix::MakeRotationY(Math::ConvertToRadians(30.0f)));

		// Editable copy at the origin, it is not linked to the prefab, saving writes it back
		GameObject* prefabRoot = prefab->GetPrefabRoot();
		document.Root = document.World->CreateObject(prefabRoot->GetName());
		EditorUtils::DuplicateGameObject(document.Root, prefabRoot);
		document.Root->SetPrefab(nullptr);
		Math::Matrix rootMatrix = prefabRoot->GetWorldMatrix();
		rootMatrix.SetPosition(Math::Vector3(0.0f, 0.0f, 0.0f));
		document.Root->SetWorldMatrix(rootMatrix);

		FrameCamera(document);
		RenderManager::GetInstance()->GetCamera()->CreateViewAndPerspective();
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(document.Root);
	}

	document.SavedState = SerializeRoot(document);
}

void PrefabEditor::FrameCamera(Document& document)
{
	// In an editor scope of the document, the camera controller is its own
	const Math::Vector3 center = document.Root->GetWorldMatrix().GetPosition();
	float radius = 0.5f;
	ExpandBounds(document.Root, center, radius);

	// From the front, a little from the side and above
	const Math::Vector3 direction = Math::Vector3(0.6f, 0.45f, -1.0f).GetNormal();
	const float distance = std::max(radius * 2.2f, 1.5f);
	Editor::GetInstance()->GetEditorCameraController()->LookAt(center + direction * distance, center);
}

void PrefabEditor::CloseDocument(Document* document)
{
	if (document == nullptr || m_scopeDepth > 0)
	{
		return;
	}
	// Closing an effect tab without saving puts the file's version back (edits changed the shared asset)
	if (document->Effect && document->Effect->ToJson().ToString() != document->SavedState)
	{
		const std::filesystem::path path = document->Effect->GetPath();
		if (!path.empty() && std::filesystem::exists(path))
		{
			document->Effect->Load(path);
			document->Effect->SetSaved();
		}
	}
	{
		Scope scope(*this, *document, true);
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(nullptr);
		document->World->Deinitialize();
	}
	if (m_drawnDocument == document)
	{
		m_drawnDocument = nullptr;
	}
	if (m_discardDocument == document)
	{
		m_discardDocument = nullptr;
	}
	m_closeQueue.erase(std::remove(m_closeQueue.begin(), m_closeQueue.end(), document), m_closeQueue.end());
	// The undo actions and the selection refer to the objects that were just destroyed, they go with the document. Its
	// viewport image may already be in this frame's ImGui draw data, so the document itself goes at the next frame
	auto it = std::find_if(m_documents.begin(), m_documents.end(), [document](const std::unique_ptr<Document>& open) { return open.get() == document; });
	if (it != m_documents.end())
	{
		m_closedDocuments.push_back(std::move(*it));
		m_documents.erase(it);
	}
	if (m_documents.empty())
	{
		m_focused = false;
	}
}

void PrefabEditor::Close(const std::shared_ptr<Prefab>& prefab)
{
	CloseDocument(FindDocument(prefab));
}

void PrefabEditor::Reload(const std::shared_ptr<Prefab>& prefab)
{
	Document* document = FindDocument(prefab);
	if (document == nullptr || m_scopeDepth > 0)
	{
		return;
	}
	if (IsDirty(*document))
	{
		Logger::Warning("{} has unsaved changes in the prefab editor, its tab still shows them and saving it replaces the new version", prefab->GetFilename());
		return;
	}
	// A fresh copy at the same place in the tab bar
	const bool selected = m_drawnDocument == document;
	const size_t index = std::find_if(m_documents.begin(), m_documents.end(), [document](const std::unique_ptr<Document>& open) { return open.get() == document; }) - m_documents.begin();
	CloseDocument(document);
	OpenDocument(prefab);
	std::unique_ptr<Document> reopened = std::move(m_documents.back());
	m_documents.pop_back();
	reopened->SelectTab = selected;
	m_documents.insert(m_documents.begin() + std::min(index, m_documents.size()), std::move(reopened));
}

void PrefabEditor::ShowPlayingScene(bool show)
{
	m_showPlayingScene = show;
	m_selectSceneTab = show;
	m_raiseWindow = show;
	m_focusWindow = m_focusWindow || show;
}

void PrefabEditor::CloseAll()
{
	while (!m_documents.empty() && m_scopeDepth == 0)
	{
		CloseDocument(m_documents.back().get());
	}
}

void PrefabEditor::Shutdown()
{
	CloseAll();
	// No frame is drawn anymore, the closed prefabs' images aren't used
	m_closedDocuments.clear();
}

bool PrefabEditor::SaveDocument(Document* document)
{
	if (document == nullptr || m_scopeDepth > 0 || !document->World->IsAlive(document->Root))
	{
		return false;
	}
	if (document->Effect)
	{
		document->Effect->Save();
		document->SavedState = document->Effect->ToJson().ToString();
		document->EffectUI->Rebase();
		document->Dirty = false;
		return true;
	}
	// The running game's prefab instances would be rebuilt under it
	if (Editor::GetInstance()->IsStarted())
	{
		Logger::Warning("Stop playing to save {}", document->Asset->GetFilename());
		return false;
	}
	// The scene is the active world here, its instances are rebuilt
	if (!WritePrefab(document->Asset, document->Root, nullptr))
	{
		return false;
	}
	document->SavedState = SerializeRoot(*document);
	document->Dirty = false;
	return true;
}

bool PrefabEditor::Save(const std::shared_ptr<Prefab>& prefab)
{
	return SaveDocument(FindDocument(prefab));
}

std::string PrefabEditor::SerializeRoot(const Document& document) const
{
	if (!document.World || !document.World->IsAlive(document.Root))
	{
		return std::string();
	}
	Json json = IOManager::SaveGameObject(document.Root);
	// Moving the whole prefab around in the editor is not a change, it is saved at the origin
	ZeroTranslation(json.AsObjectRef(), "Matrix");
	ZeroTranslation(json.AsObjectRef(), "LocalMatrix");
	return json.ToString();
}

bool PrefabEditor::IsDirty(Document& document)
{
	// Serializing every frame is wasteful, a few times a second is plenty for the indicator
	document.DirtyCheckTimer -= TimeManager::GetDeltaTime();
	if (document.DirtyCheckTimer <= 0.0f)
	{
		document.DirtyCheckTimer = 0.25f;
		document.Dirty = (document.Effect ? document.Effect->ToJson().ToString() : SerializeRoot(document)) != document.SavedState;
	}
	return document.Dirty;
}

void PrefabEditor::RequestClose(Document* document)
{
	if (document && std::find(m_closeQueue.begin(), m_closeQueue.end(), document) == m_closeQueue.end())
	{
		document->DirtyCheckTimer = 0.0f;
		m_closeQueue.push_back(document);
	}
}

size_t PrefabEditor::CountSceneInstances(const std::shared_ptr<Prefab>& prefab) const
{
	size_t count = 0;
	for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
	{
		if (gameObject->GetPrefab() == prefab)
		{
			count++;
		}
	}
	return count;
}

void PrefabEditor::Update(float deltaTime)
{
	// Closed last frame, their images were drawn by then
	m_closedDocuments.clear();
	Editor* editor = Editor::GetInstance();

	// Closing: tabs without changes go right away, the first one with changes is asked about
	while (!m_closeQueue.empty() && m_discardDocument == nullptr)
	{
		Document* document = m_closeQueue.front();
		if (IsDirty(*document))
		{
			m_discardDocument = document;
			m_openDiscardPopup = true;
			break;
		}
		m_closeQueue.erase(m_closeQueue.begin());
		CloseDocument(document);
	}

	m_drawnDocument = nullptr;
	// Only while the game plays fullscreen, the editor's own panels show the scene otherwise
	if (!editor->IsGameFullscreen())
	{
		m_showPlayingScene = false;
	}
	const bool sceneTab = m_showPlayingScene;
	if (m_documents.empty() && !sceneTab)
	{
		m_focused = false;
		DrawDiscardPopup();
		return;
	}
	for (const auto& document : m_documents)
	{
		if (!document->World->IsAlive(document->Root))
		{
			Logger::Error("The root of {} was removed, closing it without saving", DocumentName(*document));
			CloseDocument(document.get());
			return;
		}
	}

	// The title of the OS window is the text before ###
	std::string title = "Spectral Editor";
	ImGui::SetNextWindowSize(ImVec2(1200.0f, 720.0f), ImGuiCond_FirstUseEver);
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
	// Always an OS window of its own, never docked or merged into the main window, even when it is moved over it. It
	// has the OS title bar, borders and a task bar button, and isn't owned by the main window, so either can be in front
	ImGuiWindowClass windowClass;
	windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
	windowClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoDecoration | ImGuiViewportFlags_NoTaskBarIcon;
	windowClass.ParentViewportId = 0;
	ImGui::SetNextWindowClass(&windowClass);
	if (m_focusWindow)
	{
		ImGui::SetNextWindowFocus();
		m_focusWindow = false;
	}
	// The editor's windows are see-through, this one is a window of its own
	ImGui::SetNextWindowBgAlpha(1.0f);

	std::vector<PendingAction> actions;
	bool open = true;
	m_focused = false;
	const ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking |
		ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
	if (ImGui::Begin((title + WindowId).c_str(), &open, windowFlags))
	{
		m_windowCenter = ImGui::GetWindowViewport()->GetCenter();
		m_focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
		// In front of the fullscreen game, which gives up the cursor while it isn't the foreground window. The OS window
		// is made after the first frame the window is drawn
		ImGuiViewport* viewport = ImGui::GetWindowViewport();
		if (m_raiseWindow && viewport != ImGui::GetMainViewport() && viewport->PlatformWindowCreated && viewport->PlatformHandleRaw)
		{
			SetForegroundWindow(static_cast<HWND>(viewport->PlatformHandleRaw));
			m_raiseWindow = false;
		}
		if (ImGui::BeginTabBar("##EditorTabs", ImGuiTabBarFlags_Reorderable | ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll))
		{
			if (sceneTab)
			{
				bool sceneTabOpen = true;
				const ImGuiTabItemFlags sceneFlags = ImGuiTabItemFlags_Leading | (m_selectSceneTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None);
				m_selectSceneTab = false;
				if (ImGui::BeginTabItem("\xef\x81\x8b  Scene (Playing)###ScenePlaying", &sceneTabOpen, sceneFlags)) // ICON_FA_PLAY
				{
					editor->m_hasKeyboardFocus = m_focused;
					DrawPlayingScene();
					if (editor->m_propertyWindow)
					{
						editor->m_propertyWindow->Update();
					}
					editor->CommitPendingEdits();
					ImGui::EndTabItem();
				}
				if (!sceneTabOpen)
				{
					m_showPlayingScene = false;
				}
			}
			for (const auto& owned : m_documents)
			{
				Document& document = *owned;
				const bool dirty = IsDirty(document);
				ImGuiTabItemFlags flags = dirty ? ImGuiTabItemFlags_UnsavedDocument : ImGuiTabItemFlags_None;
				if (document.SelectTab)
				{
					flags |= ImGuiTabItemFlags_SetSelected;
					document.SelectTab = false;
				}
				bool tabOpen = true;
				// ICON_FA_FIRE for effects, ICON_FA_CUBES for prefabs
				const std::string label = (document.Effect ? "\xef\x81\xad  " : "\xef\x86\xb3  ") + DocumentName(document) + "###" + std::to_string(reinterpret_cast<uintptr_t>(&document));
				const bool selected = ImGui::BeginTabItem(label.c_str(), &tabOpen, flags);
				if (selected)
				{
					Action action = Action::None;
					{
						Scope scope(*this, document, true);
						editor->m_hasKeyboardFocus = m_focused;
						action = DrawDocument(document, deltaTime);
						// "Add Component" and other property windows opened from the prefab's details work on its world too
						if (editor->m_propertyWindow)
						{
							editor->m_propertyWindow->Update();
						}
						editor->CommitPendingEdits();
					}
					m_drawnDocument = &document;
					if (action != Action::None)
					{
						actions.push_back(PendingAction{ &document, action });
					}
					ImGui::EndTabItem();
				}
				if (!tabOpen)
				{
					actions.push_back(PendingAction{ &document, Action::RequestClose });
				}
			}
			ImGui::EndTabBar();
		}
	}
	ImGui::End();
	if (!open)
	{
		m_showPlayingScene = false;
		// The window's close button closes every prefab, asking about each one with changes
		for (const auto& document : m_documents)
		{
			actions.push_back(PendingAction{ document.get(), Action::RequestClose });
		}
	}
	DrawDiscardPopup();

	// Saving rebuilds the scene's instances, closing destroys a prefab's world: both outside of it
	for (const PendingAction& action : actions)
	{
		switch (action.Type)
		{
		case Action::Save:
			SaveDocument(action.Target);
			break;
		case Action::SaveAndClose:
			if (SaveDocument(action.Target))
			{
				CloseDocument(action.Target);
			}
			break;
		case Action::Close:
			CloseDocument(action.Target);
			break;
		case Action::RequestClose:
			RequestClose(action.Target);
			break;
		default:
			break;
		}
	}
}

PrefabEditor::Action PrefabEditor::DrawDocument(Document& document, float deltaTime)
{
	Editor* editor = Editor::GetInstance();
	Action action = Action::None;
	if (document.Effect)
	{
		ImGui::PushID(&document);
		const bool save = document.EffectUI->Draw(PreviewEffect(document), [&]() { DrawViewport(document, deltaTime); }, m_focused);
		ImGui::PopID();
		return save ? Action::Save : Action::None;
	}
	const bool dirty = document.Dirty;
	const bool playing = editor->IsStarted();
	ImGui::PushID(&document);

	// ImGui's keys: the engine's input belongs to the game and only comes from the main window
	const ImGuiIO& io = ImGui::GetIO();
	const bool keys = m_focused && !io.WantTextInput;
	if (keys && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z))
	{
		editor->UndoLast();
	}
	if (keys && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
	{
		action = Action::Save;
	}
	if (keys && !io.KeyCtrl && !ImGui::IsMouseDown(ImGuiMouseButton_Right) && document.ViewportHovered && ImGui::IsKeyPressed(ImGuiKey_F, false))
	{
		editor->FocusSelection();
	}

	// Toolbar
	ImGui::BeginDisabled(!dirty || playing);
	if (ImGui::Button("\xef\x83\x87  Save")) // ICON_FA_FLOPPY_DISK
	{
		action = Action::Save;
	}
	ImGui::EndDisabled();
	ImGui::SetItemTooltip(playing ? "Stop playing to save, saving rebuilds the prefab's instances in the scene"
		: "Writes the prefab and updates every instance of it in the scene (Ctrl+S)");
	ImGui::SameLine();
	if (ImGui::Button("\xef\x81\xa7  Add")) // ICON_FA_PLUS
	{
		ImGui::OpenPopup("##PrefabAdd");
	}
	ImGui::SetItemTooltip("Adds an object to the prefab, in front of the camera");
	if (ImGui::BeginPopup("##PrefabAdd"))
	{
		editor->CreateObjectMenuItems(false);
		ImGui::EndPopup();
	}
	ImGui::SameLine();
	if (ImGui::Button("Frame"))
	{
		FrameCamera(document);
	}
	ImGui::SetItemTooltip("Shows the whole prefab (F frames the selection)");
	ImGui::SameLine();
	ImGui::TextDisabled("|");
	ImGui::SameLine();
	const size_t instances = CountSceneInstances(document.Asset);
	ImGui::TextColored(AccentColor, "%zu instance%s in the scene", instances, instances == 1 ? "" : "s");

	// Objects created at the top of the hierarchy (add menu, dropped models, unparent) become part of the prefab
	for (GameObject* gameObject : GetAllGameObjects())
	{
		if (gameObject != document.Root && gameObject != document.PreviewLight && gameObject->GetParent() == nullptr && !gameObject->IsRemoved())
		{
			gameObject->SetParent(document.Root);
		}
	}

	// Hierarchy | viewport | details, the borders can be dragged
	const ImGuiTableFlags tableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings;
	if (ImGui::BeginTable("##PrefabLayout", 3, tableFlags, ImGui::GetContentRegionAvail()))
	{
		ImGui::TableSetupColumn("Hierarchy", ImGuiTableColumnFlags_WidthFixed, 230.0f);
		ImGui::TableSetupColumn("Viewport", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthFixed, 360.0f);
		ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetContentRegionAvail().y);

		ImGui::TableSetColumnIndex(0);
		if (ImGui::BeginChild("##PrefabHierarchy"))
		{
			editor->HierarchyPanel();
		}
		ImGui::EndChild();

		ImGui::TableSetColumnIndex(1);
		DrawViewport(document, deltaTime);

		ImGui::TableSetColumnIndex(2);
		if (ImGui::BeginChild("##PrefabDetails"))
		{
			editor->ObjectPropertiesPanel();
		}
		ImGui::EndChild();
		ImGui::EndTable();
	}
	ImGui::PopID();
	return action;
}

void PrefabEditor::DrawViewport(Document& document, float deltaTime)
{
	Editor* editor = Editor::GetInstance();
	RenderManager* renderManager = RenderManager::GetInstance();
	document.ViewportVisible = false;
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove;
	if (ImGui::BeginChild("##PrefabViewport", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, flags))
	{
		const ImVec2 position = ImGui::GetCursorScreenPos();
		const ImVec2 size = ImGui::GetContentRegionAvail();
		if (size.x >= 1.0f && size.y >= 1.0f)
		{
			document.ViewportVisible = true;
			// The rectangle the gizmo, picking and the camera's aspect ratio use, and the image's resolution (RenderView)
			Math::Vector2 newPosition(position.x, position.y);
			Math::Vector2 newSize(size.x, size.y);
			renderManager->SwapViewportRect(newPosition, newSize);
			renderManager->GetCamera()->UpdateAspectRatio(Math::Vector2(size.x, size.y));

			// The right mouse button moves this view's camera when it was pressed over it
			if (ImGui::IsMouseClicked(ImGuiMouseButton_Right) && document.ViewportHovered)
			{
				document.CameraDrag = true;
			}
			if (!ImGui::IsMouseDown(ImGuiMouseButton_Right))
			{
				document.CameraDrag = false;
			}
			editor->m_editorCameraController.Update(deltaTime, document.CameraDrag);
			editor->m_objectSelector.HandleRaycastSelection();
			editor->DrawGrid(1.0f, 20);
			editor->DrawComponentGizmos();
			for (GameObject* selected : editor->m_objectSelector.GetSelectedGameObjects())
			{
				editor->DrawObjectOutline(selected, false);
			}
			editor->ViewportContents(document.View.SRV.Get(), true);
			document.ViewportHovered = editor->m_isViewportHovered;
		}
	}
	ImGui::EndChild();
	ImGui::PopStyleVar();
	if (!document.ViewportVisible)
	{
		document.ViewportHovered = false;
		editor->m_isViewportHovered = false;
	}
}

void PrefabEditor::DrawPlayingScene()
{
	Editor* editor = Editor::GetInstance();
	// The scene's own edit context: its selection and hierarchy state
	ImGui::PushID("ScenePlaying");
	ImGui::TextDisabled("Shift+F1 closes this tab, click the game to play again");
	const ImGuiTableFlags tableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings;
	if (ImGui::BeginTable("##SceneLayout", 2, tableFlags, ImGui::GetContentRegionAvail()))
	{
		ImGui::TableSetupColumn("Hierarchy", ImGuiTableColumnFlags_WidthStretch, 0.4f);
		ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthStretch, 0.6f);
		ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetContentRegionAvail().y);
		ImGui::TableSetColumnIndex(0);
		if (ImGui::BeginChild("##SceneHierarchy"))
		{
			editor->HierarchyPanel();
		}
		ImGui::EndChild();
		ImGui::TableSetColumnIndex(1);
		if (ImGui::BeginChild("##SceneDetails"))
		{
			editor->ObjectPropertiesPanel();
		}
		ImGui::EndChild();
		ImGui::EndTable();
	}
	ImGui::PopID();
}

void PrefabEditor::DrawDiscardPopup()
{
	if (m_discardDocument == nullptr)
	{
		// Its tab was closed some other way, the question goes with it
		if (ImGui::IsPopupOpen("Discard prefab changes?") && ImGui::BeginPopupModal("Discard prefab changes?"))
		{
			ImGui::CloseCurrentPopup();
			ImGui::EndPopup();
		}
		return;
	}
	Document* document = m_discardDocument;
	if (m_openDiscardPopup)
	{
		ImGui::OpenPopup("Discard prefab changes?");
		m_openDiscardPopup = false;
	}
	// Over the prefab editor's window
	ImGui::SetNextWindowPos(m_windowCenter, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
	bool answered = false;
	bool cancelled = false;
	if (ImGui::BeginPopupModal("Discard prefab changes?", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		const bool playing = Editor::GetInstance()->IsStarted();
		ImGui::Text("%s has unsaved changes.", DocumentName(*document).c_str());
		if (playing)
		{
			ImGui::TextDisabled("Stop playing to save it");
		}
		ImGui::Spacing();
		ImGui::BeginDisabled(playing);
		if (ImGui::Button("Save & Close", ImVec2(120.0f, 0.0f)))
		{
			answered = SaveDocument(document);
			cancelled = !answered;
		}
		ImGui::EndDisabled();
		ImGui::SameLine();
		if (ImGui::Button("Discard", ImVec2(120.0f, 0.0f)))
		{
			answered = true;
		}
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
		{
			cancelled = true;
		}
		if (answered || cancelled)
		{
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	else
	{
		// Closed some other way
		cancelled = true;
	}
	if (answered)
	{
		m_discardDocument = nullptr;
		CloseDocument(document);
	}
	else if (cancelled)
	{
		// The other tabs waiting to be closed stay open too
		m_discardDocument = nullptr;
		m_closeQueue.clear();
	}
}

bool PrefabEditor::LookAt(const Math::Vector3& position, const Math::Vector3& target)
{
	Document* document = m_drawnDocument ? m_drawnDocument : (m_documents.empty() ? nullptr : m_documents.back().get());
	if (document == nullptr)
	{
		return false;
	}
	Scope scope(*this, *document, true);
	Editor::GetInstance()->GetEditorCameraController()->LookAt(position, target);
	RenderManager::GetInstance()->GetCamera()->CreateViewAndPerspective();
	return true;
}

void PrefabEditor::RenderView()
{
	Document* document = m_drawnDocument;
	if (document == nullptr)
	{
		return;
	}
	Scope scope(*this, *document, false);
	if (!document->ViewportVisible)
	{
		// Lines drawn in a view that isn't shown would be drawn by the next prefab's view
		RenderManager::GetInstance()->GetLineRenderer()->Clear();
		return;
	}
	// The view's own rectangle (from DrawViewport): its resolution, and the screen size components and shaders see.
	// The non-editor scope leaves the scene's in place, which rendered the view at the scene viewport's size
	RenderManager* renderManager = RenderManager::GetInstance();
	renderManager->SwapViewportRect(document->ViewportPosition, document->ViewportSize);
	document->World->Render();
	renderManager->RenderView(document->View);
	renderManager->SwapViewportRect(document->ViewportPosition, document->ViewportSize);
}

void PrefabEditor::UpdateSelfTest()
{
	static const bool enabled = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-prefabtest") != IOManager::LaunchArguments.end();
	static int frame = 0;
	static int failures = 0;
	static std::string originalFile;
	static size_t sceneRoots = 0;
	static size_t sceneUndoSize = 0;
	static std::shared_ptr<Prefab> prefab;
	static std::shared_ptr<Prefab> secondPrefab;
	frame++;

	// "-openprefab <name>" opens a prefab in the editor at startup, it can be given more than once
	if (frame == 30)
	{
		const auto& arguments = IOManager::LaunchArguments;
		for (size_t i = 0; i + 1 < arguments.size(); i++)
		{
			if (arguments[i] == "-openprefab")
			{
				if (auto prefabToOpen = ResourceManager::GetInstance()->GetResource<Prefab>(arguments[i + 1] + ".prefab"))
				{
					Open(prefabToOpen);
				}
			}
		}
	}

	if (!enabled)
	{
		return;
	}

	auto check = [](bool condition, const std::string& description)
	{
		if (condition) Logger::Info("PREFABTEST PASS: {}", description);
		else { failures++; Logger::Error("PREFABTEST FAIL: {}", description); }
	};
	// The scene's root objects, whatever the prefab editor does
	auto activeRoots = []()
	{
		size_t count = 0;
		for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
		{
			if (gameObject->GetParent() == nullptr && !gameObject->IsRemoved()) count++;
		}
		return count;
	};
	auto countPrefabInstances = [](const std::shared_ptr<Prefab>& p)
	{
		size_t count = 0;
		for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
		{
			if (gameObject->GetPrefab() == p) count++;
		}
		return count;
	};
	auto sceneHasObject = [](const std::string& name)
	{
		for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
		{
			if (gameObject->GetName() == name) return true;
		}
		return false;
	};

	if (frame == 30)
	{
		prefab = ResourceManager::GetInstance()->GetResource<Prefab>("Guard.prefab");
		secondPrefab = ResourceManager::GetInstance()->GetResource<Prefab>("Debris.prefab");
		check(prefab && prefab->GetPrefabRoot() && secondPrefab && secondPrefab->GetPrefabRoot(), "Guard and Debris prefabs loaded");
		std::ifstream in(GetPrefabPath(prefab), std::ios::binary);
		originalFile.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());

		// a linked scene instance, it has to be rebuilt when the prefab is saved. Selected, so the selection has to
		// follow the rebuilt instance
		GameObject* instance = Instantiate(prefab, Math::Vector3(5.0f, 1.0f, 5.0f));
		check(instance && instance->IsPrefab(), "placed instance is linked to its prefab");
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(instance);
		sceneRoots = activeRoots();
		sceneUndoSize = Editor::GetInstance()->GetUndoStackSize();
		Open(secondPrefab);
		Open(prefab);
		Open(prefab);
		check(m_documents.size() == 2, "two prefabs open in two tabs, opening one again selects its tab");
		Document* document = FindDocument(prefab);
		check(document && FindDocument(secondPrefab) && document->World != FindDocument(secondPrefab)->World, "every prefab is edited in its own world");
		check(activeRoots() == sceneRoots, "the scene stays as it is while the prefab is edited");
		check(document && document->World->IsAlive(document->Root) && !ObjectManager::GetMainInstance()->IsAlive(document->Root), "the prefab is not in the scene");
		check(ObjectManager::GetInstance() == ObjectManager::GetMainInstance(), "the scene is the active world outside of the prefab editor");
		check(Editor::GetInstance()->GetObjectSelector()->SelectedGameObject() == instance, "the scene's selection is kept");
	}
	else if (frame == 36)
	{
		Document* document = FindDocument(prefab);
		check(m_drawnDocument == document, "the prefab opened last is the selected tab");
		check(document->View.SRV != nullptr, "the prefab's viewport was rendered");
		const ImGuiWindow* window = ImGui::FindWindowByName(WindowId);
		check(window && window->Viewport && window->Viewport != ImGui::GetMainViewport() && window->Viewport->PlatformHandle != nullptr,
			"the prefab editor is an OS window of its own");
		check(window && window->DockNode == nullptr, "the prefab editor is not docked");
		// edit: move a child and add a new object in the prefab's world, the editor adopts it into the prefab
		Scope scope(*this, *document, true);
		GameObject* visor = nullptr;
		for (GameObject* child : document->Root->GetChildren()) if (child->GetName() == "Visor") visor = child;
		check(visor != nullptr, "prefab children were copied");
		if (visor) visor->SetPosition(visor->GetWorldMatrix().GetPosition() + Math::Vector3(0.0f, 0.1f, 0.0f));

		// a part of the prefab saved as a prefab of its own, undo removes the file again
		Editor* editor = Editor::GetInstance();
		check(!editor->CanCreatePrefabFrom(document->Root), "the prefab's root can't be made into a prefab, it is one");
		if (visor)
		{
			const auto folder = IOManager::ProjectDirectory / IOManager::GetResourceData<ResourceType::Prefab>().Folder;
			std::string name = "Visor";
			for (int i = 1; std::filesystem::exists(folder / (name + ".prefab")); i++) name = "Visor_" + std::to_string(i);
			const auto file = folder / (name + ".prefab");
			const size_t visorChildren = visor->GetChildren().size();
			const size_t visorComponents = visor->GetComponents().size();
			const size_t undoBefore = editor->GetUndoStackSize();
			check(editor->CanCreatePrefabFrom(visor), "a part of the prefab can be made into a prefab");
			editor->CreatePrefabFrom(visor);
			auto created = ResourceManager::GetInstance()->GetResource<Prefab>(name + ".prefab");
			GameObject* createdRoot = created ? created->GetPrefabRoot() : nullptr;
			check(std::filesystem::exists(file), "the new prefab file was written (" + file.filename().string() + ")");
			check(createdRoot && createdRoot->GetName() == name, "the new prefab's root is named after its file");
			check(createdRoot && createdRoot->GetChildren().size() == visorChildren && createdRoot->GetComponents().size() == visorComponents,
				"the new prefab has the object's components and children");
			check(createdRoot && createdRoot->GetWorldMatrix().GetPosition().Length() < 0.0001f, "the new prefab is at its origin");
			check(visor->GetParent() == document->Root && !visor->IsPrefab(), "the object stays an ordinary part of its prefab");
			check(editor->GetUndoStackSize() == undoBefore + 1, "creating the prefab is an undo step of the prefab editor");
			editor->UndoLast();
			check(!std::filesystem::exists(file), "undo removes the new prefab file");
		}

		GameObject* added = ObjectManager::GetInstance()->CreateObject("PrefabTestCube");
		Editor::GetInstance()->AddUndoAction(std::make_shared<UndoCreateGameObject>(added));
		auto mesh = std::static_pointer_cast<MeshComponent>(ComponentFactory::CreateComponent(added, Component::Type::Mesh));
		mesh->SetMesh(ResourceManager::GetInstance()->GetResource<Model>("Default Cube"));
		added->AddComponent(mesh);
	}
	else if (frame == 38)
	{
		Document* document = FindDocument(prefab);
		bool adopted = false;
		for (GameObject* child : document->Root->GetChildren()) if (child->GetName() == "PrefabTestCube") adopted = true;
		check(adopted, "object created in the prefab editor became part of the prefab");
		check(!sceneHasObject("PrefabTestCube"), "the new object is not in the scene");
		check(Editor::GetInstance()->GetUndoStackSize() == sceneUndoSize, "the prefab editor has its own undo");
		document->DirtyCheckTimer = 0.0f;
		check(IsDirty(*document), "the prefab has unsaved changes");
		Document* second = FindDocument(secondPrefab);
		second->DirtyCheckTimer = 0.0f;
		check(!IsDirty(*second), "the other prefab has no changes");
		check(Save(prefab), "prefab saved");
		check(!IsDirty(*document), "nothing to save after saving");
		std::ifstream in(GetPrefabPath(prefab), std::ios::binary);
		std::string saved((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		check(saved.find("PrefabTestCube") != std::string::npos, "prefab file contains the new object");
		bool inTemplate = false;
		for (GameObject* child : prefab->GetPrefabRoot()->GetChildren()) if (child->GetName() == "PrefabTestCube") inTemplate = true;
		check(inTemplate, "prefab resource was reloaded");
		GameObject* rebuilt = nullptr;
		for (const auto& gameObject : ObjectManager::GetMainInstance()->GetGameObjects())
		{
			if (gameObject->GetPrefab() == prefab)
				for (GameObject* child : gameObject->GetChildren()) if (child->GetName() == "PrefabTestCube") rebuilt = gameObject.get();
		}
		check(rebuilt && countPrefabInstances(prefab) == 1, "scene instance was rebuilt from the saved prefab");
		check(Editor::GetInstance()->GetObjectSelector()->SelectedGameObject() == rebuilt, "the scene's selection follows the rebuilt instance");
		check(IsOpen(prefab), "the prefab stays open after saving");

		// undo in the prefab editor removes the added object there, not in the scene
		{
			Scope scope(*this, *document, true);
			Editor::GetInstance()->UndoLast();
		}
		bool stillThere = false;
		for (GameObject* child : document->Root->GetChildren()) if (child->GetName() == "PrefabTestCube") stillThere = true;
		check(!stillThere, "undo in the prefab editor works on the prefab");
		check(countPrefabInstances(prefab) == 1 && activeRoots() == sceneRoots, "undo in the prefab editor leaves the scene alone");

		// closing a tab with changes asks first, the other tab stays
		RequestClose(document);
	}
	else if (frame == 40)
	{
		check(m_discardDocument == FindDocument(prefab), "closing a prefab with unsaved changes asks first");
		CloseDocument(FindDocument(prefab));
		check(!IsOpen(prefab) && IsOpen(secondPrefab), "closing one tab keeps the other prefab open");
		CloseAll();
	}
	else if (frame == 44)
	{
		check(!IsOpen(), "prefab editor closed");
		check(activeRoots() == sceneRoots, "scene has the same objects (" + std::to_string(activeRoots()) + " root objects)");
		check(!sceneHasObject(PreviewLightName), "no preview light in the scene");

		// clean up: remove the test instance and restore the original prefab file
		for (GameObject* gameObject : GetAllGameObjects())
		{
			if (ObjectManager::GetInstance()->IsAlive(gameObject) && gameObject->GetPrefab() == prefab) ObjectManager::GetInstance()->Destroy(gameObject);
		}
		Editor::GetInstance()->GetObjectSelector()->SetSelectedGameObject(nullptr);
		{
			std::ofstream out(GetPrefabPath(prefab), std::ios::binary);
			out << originalFile;
		}
		prefab->Reload(GetPrefabPath(prefab));
		Logger::Info(failures == 0 ? "PREFABTEST RESULT: ALL PASSED" : "PREFABTEST RESULT: FAILED");
		PostMessage(Render::GetWindowHandle(), WM_CLOSE, 0, 0);
	}
}
