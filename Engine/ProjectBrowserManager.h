#pragma once
#ifdef EDITOR
#include "pch.h"
#include <filesystem>
#include <optional>

// The window shown before the engine starts: pick a recent project, open a project folder or create a new one.
// The constructor runs its own message loop and returns once a project is loaded or the window was closed.
class ProjectBrowserManager
{
public:
	ProjectBrowserManager();

	bool HasLoadedProject();

private:

	struct PreviousProject
	{
		PreviousProject(const std::filesystem::path& path, const std::string& name, bool exists)
		{
			Path = path;
			Name = name;
			Exists = exists;
		}
		std::filesystem::path Path;
		std::string Name;
		// Kept in the list when the folder is gone, it may be on a drive that is not connected
		bool Exists = true;
		// Newest write time of the project description, the scenes and the project's top level, empty when unknown
		std::optional<std::filesystem::file_time_type> LastEdit;
	};
	// Returns true once a project was picked
	bool Update();
	bool RecentProjects();
	bool NewProjectDialog();
	void MessagePopup();

	// Empty when nothing was picked, startFolder is where the dialog opens
	std::filesystem::path SelectFromFileExplorer(const std::filesystem::path& startFolder = std::filesystem::path());

	// The recent projects file lists the oldest project first, the list here has the newest first
	void ReadPreviousProjects();
	void WritePreviousProjects() const;
	void RemoveProjectFromOldProjects(const std::filesystem::path& path);

	// Empty on success, otherwise why it failed
	std::string CreateProject(const std::filesystem::path& path, const std::string& name);
	// Sets the project to load and moves it to the top of the recent projects
	void SelectProject(const std::filesystem::path& path, const std::string& name);
	// Returns true when the picked folder is a project and was selected
	bool LoadProject();
	bool DoesProjectFileExist(const std::filesystem::path& path);
	// The name in Project_Description.json, the folder name when it has none
	std::string ReadProjectNameFromIni(const std::filesystem::path& path);
	// Empty when a project can be created there, otherwise why not
	std::string ValidateNewProject(const std::string& name, const std::filesystem::path& location) const;
	void ShowMessage(const std::string& title, const std::string& message);

	std::deque<PreviousProject> m_previousProjects;
	std::filesystem::path m_previousProjectsPath;
	bool m_hasLoadedProject;

	// New project dialog
	bool m_openNewProject = false;
	char m_newProjectName[128] = {};
	char m_newProjectLocation[512] = {};
	std::string m_createError;

	// Error popup
	bool m_openMessage = false;
	std::string m_messageTitle;
	std::string m_message;
};
#endif
