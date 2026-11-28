#ifdef EDITOR
#include "PropertyWindowFactory.h"
#include "MeshComponent.h"
#include "Editor.h"
#include "MeshPropertyWindow.h"
#include "TexturePropertyWindow.h"
#include "MaterialPropertyWindow.h"
#include "ComponentPropertyWindow.h"
#include "ScriptPropertyWindow.h"
#include "AudioSourcePropertyWindow.h"
#include "Texture.h"
#include "DefaultMaterial.h"
#include "ComponentFactory.h"
#include "GameObject.h"
#include "ScriptComponent.h"
#include "AudioSourceComponent.h"
#include "Model.h"
#include "UndoComponent.h"

void PropertyWindowFactory::SelectMesh(std::shared_ptr<Model>& selectMesh)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<MeshPropertyWindow>(
            [&selectMesh](std::shared_ptr<Model> mesh)
        {
            selectMesh = mesh;
        }
    ));
}

void PropertyWindowFactory::SelectTexture(std::shared_ptr<Texture>& selectTexture, const std::string& currentSelectedTextureName /* = "" */)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<TexturePropertyWindow>(
            [&selectTexture](std::shared_ptr<Texture> texture)
    {
        selectTexture = texture;
    },
    currentSelectedTextureName
    ));
}

void PropertyWindowFactory::SelectTexture(std::function<void(std::shared_ptr<Texture>)> onSelectedTexture, const std::string& currentSelectedTextureName /* = "" */)
{
    Editor::GetInstance()->SetPropertyWindow(std::make_shared<TexturePropertyWindow>(std::move(onSelectedTexture), currentSelectedTextureName));
}

void PropertyWindowFactory::SelectMaterial(std::shared_ptr<DefaultMaterial>& material)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<MaterialPropertyWindow>(
            [&material](std::shared_ptr<DefaultMaterial> selectedMaterial)
    {
        material = selectedMaterial;
    }
    ));
}

void PropertyWindowFactory::SelectComponent(GameObject* gameObject)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<ComponentPropertyWindow>(
            [gameObject](Component::Type type)
    {
        auto component = ComponentFactory::CreateComponent(gameObject, type);
        if (component)
        {
            gameObject->AddComponent(component);
            Editor::GetInstance()->AddUndoAction(UndoComponent::Added(gameObject, component.get()));
        }
    }
    ));
}

void PropertyWindowFactory::SelectAudioSource(AudioSourceComponent* audioSourceComponent)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<AudioSourcePropertyWindow>(
            [audioSourceComponent](std::shared_ptr<AudioSource> audioSource)
    {
        const std::string previousState = UndoComponent::SaveState(audioSourceComponent);
        audioSourceComponent->SetAudioSource(audioSource);
        Editor::GetInstance()->AddUndoAction(UndoComponent::Changed(audioSourceComponent->GetOwner(), audioSourceComponent, previousState));
    }
    ));
}

void PropertyWindowFactory::SelectScript(ScriptComponent* selectScriptComponent)
{
    Editor::GetInstance()->SetPropertyWindow(
        std::make_shared<ScriptPropertyWindow>(
            [selectScriptComponent](std::shared_ptr<Script> script)
    {
        const std::string previousState = UndoComponent::SaveState(selectScriptComponent);
        selectScriptComponent->SetScript(script);
        Editor::GetInstance()->AddUndoAction(UndoComponent::Changed(selectScriptComponent->GetOwner(), selectScriptComponent, previousState));
    }
        ));
}
#endif