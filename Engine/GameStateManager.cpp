#include "GameStateManager.h"
#include "GpuProfiler.h"
#include "Editor.h"
#include "ObjectManager.h"
#include "iPhysics.h"
#include "iRender.h"
#include "NavigationManager.h"
#include "CameraComponent.h"
#include "PerspectiveCamera.h"
#include "PhysXManager.h"
#include "Script.h"
#include "MathFunctions.h"
GameStateManager::GameStateManager()
    : m_gameState(GameState::Stopped)
    , m_restartPending(false)
{
}

void GameStateManager::Update(float deltaTime)
{
    UpdateGameState();

    auto objectManager = ObjectManager::GetInstance();
    auto navigationManager = NavigationManager::GetInstance();

    navigationManager->Update(deltaTime);


    switch (m_gameState)
    {
    case GameState::Starting:
        Script::ResetRuntimeState();
        PhysXManager::GetInstance()->ClearContacts();
        // Loads and checks the baked navmesh, never bakes (only the Navigation Bounds component's Bake button does)
        navigationManager->PrepareForPlay();
        objectManager->Start();
        break;
    case GameState::Resetting:
        // The editor camera uses the scene's fixed exposure again
        //Render::GetCamera()->AutoExposure.Enabled = false;
        objectManager->Reset();
        PhysXManager::GetInstance()->ReleaseRuntimeJoints();
        PhysXManager::GetInstance()->ClearContacts();
        Script::ResetRuntimeState();
        break;
    case GameState::Running:
    {
        // Scripts still run while paused (time scale 0) so they can show menus, with a frame time of 0
        const float gameDeltaTime = deltaTime * Script::GetTimeScale();
        {
            CpuScope("  Component updates");
            objectManager->Update(gameDeltaTime);
        }
        if (gameDeltaTime > 0.0f)
        {
            CpuScope("  Physics");
            Physics::Simulate(gameDeltaTime);
        }
        {
            CpuScope("  Late updates");
            objectManager->LateUpdate(gameDeltaTime);
        }
        // The game UI animates in real time, also while paused
        Script::UpdateRuntimeState(deltaTime);
        if (GameObject* cameraObject = objectManager->GetMainCameraGameObject())
        {
            Render::GetCamera()->GetWorldMatrix() = cameraObject->GetWorldMatrix();
            Render::GetCamera()->GetWorldMatrix().OrthoNormalize();

            if (auto camera = cameraObject->GetComponentOfType<CameraComponent>())
            {
                dynamic_cast<PerspectiveCamera*>(Render::GetCamera())->m_fov = Math::ConvertToRadians(camera->GetFov());
                Render::GetCamera()->AutoExposure = camera->GetAutoExposure();
            }
        }
        if (Script::ConsumeRestartRequest())
        {
            m_restartPending = true;
        }
        break;
    }
    case GameState::Stopped:
        break;
    }
}

GameState GameStateManager::GetGameState() const
{
    return m_gameState;
}

void GameStateManager::UpdateGameState()
{
#ifdef EDITOR
    bool isRunning = Editor::GetInstance()->IsStarted();
#else
    bool isRunning = true;
#endif


    switch (m_gameState)
    {
    case GameState::Starting:
        m_gameState = GameState::Running;
        break;
    case GameState::Resetting:
        // A restart requested by a script goes straight back to starting
        if (m_restartPending && isRunning)
        {
            m_gameState = GameState::Starting;
        }
        else
        {
            m_gameState = GameState::Stopped;
        }
        m_restartPending = false;
        break;
    case GameState::Running:
        if (!isRunning || m_restartPending)
            m_gameState = GameState::Resetting;
        break;
    case GameState::Stopped:
        if (isRunning)
            m_gameState = GameState::Starting;
        break;
    }

}
