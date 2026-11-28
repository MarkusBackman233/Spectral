#include "RenderManager.h"
#include "IOManager.h"
#include "TimeManager.h"
#include "ObjectManager.h"
#include "GameStateManager.h"
#include "InputManager.h"
#include "GpuProfiler.h"
#ifdef EDITOR
#include "Editor.h"
#include "GameBuilder.h"
#endif // EDITOR
#include "iRender.h"
#include <Windows.h>

#include <AudioManager.h>
#include <WindowsManager.h>


int main(int argc, char* args[])
{
    // Set before anything else, systems started during loading (e.g. the audio thread) read them
    for (int i = 1; i < argc; i++)
    {
        IOManager::LaunchArguments.emplace_back(args[i]);
    }

#ifdef EDITOR
    // A built game (File > Build Game): Game.json beside the exe names the project folder, started without arguments
    GameBuilder::LaunchSettings game;
    bool gameMode = false;
    if (argc == 1)
    {
        wchar_t exePath[MAX_PATH * 4];
        const DWORD length = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
        gameMode = GameBuilder::ReadLaunchSettings(std::filesystem::path(std::wstring(exePath, length)).parent_path(), game);
    }
    IOManager::GameMode = gameMode;
    bool projectLoaded = gameMode ? IOManager::LoadProject(game.ProjectFolder.string()) :
        argc > 1 ? IOManager::LoadProject(std::string(args[1])) : IOManager::LoadProject();
#else
    bool projectLoaded = argc > 1 ? IOManager::LoadProject(std::string(args[1])) : IOManager::LoadProject();
#endif

    if (projectLoaded == false)
    {
        return EXIT_SUCCESS;
    }

#ifdef EDITOR
    if (gameMode)
    {
        IOManager::ProjectName = game.Title;
        HWND window = Render::GetWindowHandle();
        if (game.Window == "Fullscreen")
        {
            // Borderless over the monitor the window is on
            MONITORINFO monitor{ sizeof(MONITORINFO) };
            GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTOPRIMARY), &monitor);
            SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
            SetWindowPos(window, HWND_TOP, monitor.rcMonitor.left, monitor.rcMonitor.top, monitor.rcMonitor.right - monitor.rcMonitor.left,
                monitor.rcMonitor.bottom - monitor.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }
        else if (game.Window == "Maximized")
        {
            ShowWindow(window, SW_MAXIMIZE);
        }
        else
        {
            Render::SetWindowSize(Math::Vector2i(game.Width, game.Height));
        }
        Editor::GetInstance()->StartGameMode(game.Title);
    }
    // "-play" starts the simulation directly, e.g. Spectral.exe "C:/MyProject" -play
    for (int i = 2; i < argc; i++)
    {
        if (std::string(args[i]) == "-play")
        {
            Editor::GetInstance()->StartSimulation();
        }
    }
#endif // EDITOR

    GameStateManager stateManager;
    TimeManager timeManager;

    WindowsManager::CreateWindowsLoop(
        [&]
    {
        timeManager.Update();
        InputManager::GetInstance()->Update();
        {
            CpuScope("Game update (scripts, physics)");
            stateManager.Update(timeManager.GetDeltaTime());
        }
        // The audio thread never reads game objects, the listener is handed over here
        AudioManager::GetInstance()->SetListener(RenderManager::GetInstance()->GetCamera()->GetWorldMatrix());
        {
            CpuScope("Components (culling, LODs, queueing)");
            ObjectManager::GetInstance()->Render();
        }
        {
            CpuScope("Render (submit)");
            RenderManager::GetInstance()->Render();
        }
#ifdef EDITOR
        {
            CpuScope("Editor update + UI");
            Editor::GetInstance()->Update(timeManager.GetDeltaTime());
            Editor::GetInstance()->Render();
        }
#endif
        {
            CpuScope("Present (waits for the GPU)");
            RenderManager::GetInstance()->Present();
        }
    });

    AudioManager::GetInstance()->Deinitialize();
#ifdef EDITOR
    // The prefab editor's world and components kept by the editor (play snapshot, undo) go with the scene's, not at
    // static destruction after the engine (physics) shut down
    Editor::GetInstance()->Shutdown();
#endif
    ObjectManager::GetInstance()->Deinitialize();
    return EXIT_SUCCESS;
}
