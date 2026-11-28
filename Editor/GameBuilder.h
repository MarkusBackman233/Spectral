#pragma once
#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// File > Build Game: a folder that runs the project without the editor. Holds the engine's exe (renamed to the game's
// name), the DLLs it imports that aren't part of Windows (found by reading the import tables, so lua51.dll from PATH and
// the VC runtime come along), the engine's data next to the exe (shaders, shader cache, brdf.dds, fonts), the project in
// Data/ and Game.json. Main.cpp starts in game mode when it finds Game.json next to the exe and gets no arguments.
class GameBuilder
{
public:
	~GameBuilder();

	// Opens the dialog, it is drawn by Update
	void Open();
	void Update();
	// Editor script "buildgame <folder>": the dialog's defaults (Release engine when there is one, current scene, no
	// save) built into the folder on this thread. False with the reason logged
	bool BuildNow(const std::filesystem::path& output);

	// What Main.cpp reads from Game.json next to the exe
	struct LaunchSettings
	{
		std::filesystem::path ProjectFolder;
		std::string Title;
		std::string Window; // Fullscreen, Maximized or Windowed
		int Width = 1280;
		int Height = 720;
	};
	static bool ReadLaunchSettings(const std::filesystem::path& exeFolder, LaunchSettings& settings);

	static constexpr const char* LaunchFile = "Game.json";
	static constexpr const char* DataFolder = "Data";

private:
	struct Settings
	{
		std::filesystem::path Output;
		std::filesystem::path EngineExe;
		std::string Name;
		std::string StartScene;
		std::string Window = "Fullscreen";
		bool SaveFirst = true;
	};

	void StartBuild();
	void Build(Settings settings);
	void Log(const std::string& line);
	std::string Validate() const;

	bool m_open = false;
	bool m_openRequested = false;
	Settings m_settings;
	char m_outputBuffer[1024] = {};
	char m_nameBuffer[128] = {};
	bool m_useRelease = true;

	std::thread m_thread;
	std::atomic<bool> m_running = false;
	std::atomic<bool> m_succeeded = false;
	std::atomic<bool> m_finished = false;
	std::atomic<size_t> m_filesDone = 0;
	std::atomic<size_t> m_filesTotal = 0;
	std::mutex m_logMutex;
	std::vector<std::string> m_log;
};
