#ifdef EDITOR
#include "ProjectBrowserManager.h"
#include "Editor.h"
#include "iRender.h"
#include "src/IMGUI/imgui.h"
#include "src/IMGUI/imgui_internal.h"
#include <ShlObj.h>
#include <shellapi.h>
#include "IOManager.h"
#include "RenderManager.h"
#include "StringUtils.h"
#include "Json.h"
#include <optional>

namespace fs = std::filesystem;

namespace
{
    constexpr const char* FolderGlyph = "\xef\x81\xbb";      // ICON_FA_FOLDER
    constexpr const char* FolderOpenGlyph = "\xef\x81\xbc";  // ICON_FA_FOLDER_OPEN
    constexpr const char* PlusGlyph = "\xef\x81\xa7";        // ICON_FA_PLUS
    constexpr const char* XMarkGlyph = "\xef\x80\x8d";       // ICON_FA_XMARK
    constexpr const char* WarningGlyph = "\xef\x81\xb1";     // ICON_FA_TRIANGLE_EXCLAMATION
    constexpr const char* ProjectFile = "Project_Description.json";
    const ImVec4 ErrorColor(1.0f, 0.45f, 0.4f, 1.0f);
    constexpr ImU32 FolderColor = IM_COL32(235, 190, 90, 255); // same as the asset browser

    // ImGui text is UTF-8, path::string() uses the ANSI code page and throws on characters it can not convert
    std::string ToUtf8(const fs::path& path)
    {
        const std::wstring& wide = path.native();
        if (wide.empty())
        {
            return std::string();
        }
        const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
        std::string result(length, '\0');
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), result.data(), length, nullptr, nullptr);
        return result;
    }

    fs::path FromUtf8(const std::string& text)
    {
        if (text.empty())
        {
            return fs::path();
        }
        const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
        std::wstring wide(length, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wide.data(), length);
        return fs::path(wide);
    }

    // "C:\Game\" and "C:\Game" are the same project, a trailing separator would also leave filename() empty
    fs::path NormalizeFolder(fs::path path)
    {
        path = path.lexically_normal();
        while (!path.has_filename() && path.has_relative_path())
        {
            path = path.parent_path();
        }
        return path;
    }

    bool SamePath(const fs::path& a, const fs::path& b)
    {
        return _wcsicmp(NormalizeFolder(a).c_str(), NormalizeFolder(b).c_str()) == 0;
    }

    std::string Trim(const std::string& text)
    {
        const size_t first = text.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
        {
            return std::string();
        }
        const size_t last = text.find_last_not_of(" \t\r\n");
        return text.substr(first, last - first + 1);
    }

    fs::path DocumentsFolder()
    {
        fs::path result;
        PWSTR documents = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents)))
        {
            result = documents;
        }
        CoTaskMemFree(documents);
        return result;
    }

    // Big button with an icon, accent colored for the main action
    bool ActionButton(const char* glyph, const char* label, bool accent)
    {
        if (accent)
        {
            // The theme's accent, slider grabs are its strongest color
            const ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_SliderGrab);
            ImGui::PushStyleColor(ImGuiCol_Button, color);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(std::min(color.x * 1.2f, 1.0f), std::min(color.y * 1.2f, 1.0f), std::min(color.z * 1.2f, 1.0f), 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(color.x * 0.85f, color.y * 0.85f, color.z * 0.85f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14.0f, ImGui::GetStyle().FramePadding.y));
        const bool pressed = ImGui::Button((std::string(glyph) + "   " + label).c_str(), ImVec2(-FLT_MIN, 38.0f));
        ImGui::PopStyleVar(2);
        if (accent)
        {
            ImGui::PopStyleColor(4);
        }
        return pressed;
    }

    // Saving writes the scenes and the project description, new assets change the project folder.
    // A full scan would be too slow for big projects.
    std::optional<fs::file_time_type> LastEditTime(const fs::path& project)
    {
        std::optional<fs::file_time_type> newest;
        auto consider = [&newest](const fs::directory_entry& entry)
        {
            std::error_code error;
            const fs::file_time_type time = entry.last_write_time(error);
            if (!error && (!newest || time > *newest))
            {
                newest = time;
            }
        };
        std::error_code error;
        consider(fs::directory_entry(project, error));
        for (fs::directory_iterator it(project, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            consider(*it);
        }
        const fs::path scenes = project / IOManager::GetResourceData<ResourceType::Scene>().Folder;
        error.clear();
        for (fs::directory_iterator it(scenes, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error))
        {
            consider(*it);
        }
        return newest;
    }

    std::tm ToLocalTime(const fs::file_time_type& time)
    {
        const std::time_t seconds = std::chrono::system_clock::to_time_t(std::chrono::clock_cast<std::chrono::system_clock>(time));
        std::tm local{};
        localtime_s(&local, &seconds);
        return local;
    }

    // "Just now", "5 minutes ago", "Today 14:32", "Yesterday 09:10", "3 days ago", "12 Oct", "12 Oct 2024"
    std::string FormatLastEdit(const fs::file_time_type& time)
    {
        const auto now = fs::file_time_type::clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::minutes>(now - time).count();
        if (elapsed < 1)
        {
            return "Just now";
        }
        if (elapsed < 60)
        {
            return std::to_string(elapsed) + (elapsed == 1 ? " minute ago" : " minutes ago");
        }

        const std::tm edit = ToLocalTime(time);
        const std::tm today = ToLocalTime(now);
        // Calendar days between the dates, not 24 hour blocks
        std::tm editDay = edit;
        editDay.tm_hour = 12; editDay.tm_min = 0; editDay.tm_sec = 0;
        std::tm todayDay = today;
        todayDay.tm_hour = 12; todayDay.tm_min = 0; todayDay.tm_sec = 0;
        const long long days = static_cast<long long>(std::llround(std::difftime(std::mktime(&todayDay), std::mktime(&editDay)) / 86400.0));

        char buffer[64] = {};
        if (days <= 0)
        {
            std::strftime(buffer, sizeof(buffer), "Today %H:%M", &edit);
        }
        else if (days == 1)
        {
            std::strftime(buffer, sizeof(buffer), "Yesterday %H:%M", &edit);
        }
        else if (days < 7)
        {
            return std::to_string(days) + " days ago";
        }
        else if (edit.tm_year == today.tm_year)
        {
            std::strftime(buffer, sizeof(buffer), "%d %b", &edit);
        }
        else
        {
            std::strftime(buffer, sizeof(buffer), "%d %b %Y", &edit);
        }
        return buffer;
    }

    std::string FormatFullDate(const fs::file_time_type& time)
    {
        const std::tm edit = ToLocalTime(time);
        char buffer[64] = {};
        std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &edit);
        return buffer;
    }
}

ProjectBrowserManager::ProjectBrowserManager()
    : m_hasLoadedProject(false)
{
    Render::SetWindowIcon("icon.ico");
    Render::SetWindowTitle("Spectral | Project Browser");
    m_previousProjectsPath = IOManager::ExecutableDirectory / "PreviousProjects.txt";
    ReadPreviousProjects();

    if (!IsWindowVisible(Render::GetWindowHandle()))
    {
        Render::ShowWindow(true);
        Render::SetWindowSize(Math::Vector2i(860, 540));
    }

    MSG msg{};
    msg.message = WM_NULL;
    PeekMessage(&msg, NULL, 0U, 0U, PM_NOREMOVE);
    bool projectSelected = false;

    while (WM_QUIT != msg.message)
    {
        bool gotMessage = (PeekMessage(&msg, NULL, 0U, 0U, PM_REMOVE) != 0);
        if (gotMessage)
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        else
        {
            RenderManager::GetInstance()->Render();
            Editor::GetInstance()->PreRender();
            projectSelected = Update();
            Editor::GetInstance()->Render();
            RenderManager::GetInstance()->Present();
        }
        if (projectSelected)
        {
            break;
        }
    }

    if (msg.message == WM_QUIT)
    {
        m_hasLoadedProject = false;
        return;
    }

    Render::ShowWindow(false);
    Render::SetWindowTitle(std::string("Spectral | ") + IOManager::ProjectName);
    IOManager::CollectProjectFiles();
    // Falls back to a default scene when the last scene was deleted or renamed
    IOManager::LoadLastScene();

    m_hasLoadedProject = true;
    return;
}

bool ProjectBrowserManager::HasLoadedProject()
{
    return m_hasLoadedProject;
}

void ProjectBrowserManager::ReadPreviousProjects()
{
    m_previousProjects.clear();
    std::ifstream previousProjects(m_previousProjectsPath, std::ios::binary);
    std::string line;
    while (previousProjects && std::getline(previousProjects, line))
    {
        line = Trim(line);
        if (line.empty())
        {
            continue;
        }
        // UTF-8, older files used the ANSI code page
        fs::path path = NormalizeFolder(FromUtf8(line));
        std::error_code error;
        if (!fs::exists(path, error))
        {
            const fs::path ansiPath = NormalizeFolder(fs::path(line));
            if (fs::exists(ansiPath, error))
            {
                path = ansiPath;
            }
        }

        // The file lists the newest last, opening a project again adds it again
        for (auto it = m_previousProjects.begin(); it != m_previousProjects.end(); ++it)
        {
            if (SamePath(it->Path, path))
            {
                m_previousProjects.erase(it);
                break;
            }
        }
        const bool exists = DoesProjectFileExist(path);
        m_previousProjects.push_front(PreviousProject(path, exists ? ReadProjectNameFromIni(path) : ToUtf8(path.filename()), exists));
        if (exists)
        {
            m_previousProjects.front().LastEdit = LastEditTime(path);
        }
    }
}

void ProjectBrowserManager::WritePreviousProjects() const
{
    // Oldest first, like older versions that appended every opened project
    std::ofstream file(m_previousProjectsPath, std::ios::binary | std::ios::trunc);
    for (auto it = m_previousProjects.rbegin(); it != m_previousProjects.rend(); ++it)
    {
        file << ToUtf8(it->Path) << "\n";
    }
}

bool ProjectBrowserManager::Update()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport->Size.x <= 0.0f || viewport->Size.y <= 0.0f)
    {
        return false;
    }

    // ImGui positions are desktop coordinates in the editor (it has OS windows for some editor windows)
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(28.0f, 22.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const ImGuiWindowFlags windowFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNavFocus;
    const bool visible = ImGui::Begin("Project Browser", nullptr, windowFlags);
    ImGui::PopStyleVar(3);

    bool projectSelected = false;
    if (visible)
    {
        // Header
        ImGui::PushFont(nullptr, 30.0f);
        ImGui::TextUnformatted("Spectral");
        ImGui::PopFont();
        ImGui::TextDisabled("Open a recent project or create a new one");
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::Spacing();

        // Actions on the left, recent projects on the right
        const float sideWidth = std::clamp(ImGui::GetContentRegionAvail().x * 0.26f, 170.0f, 240.0f);
        if (ImGui::BeginChild("Actions", ImVec2(sideWidth, 0.0f)))
        {
            if (ActionButton(PlusGlyph, "New Project", true))
            {
                m_openNewProject = true;
            }
            ImGui::Spacing();
            if (ActionButton(FolderOpenGlyph, "Open Project...", false))
            {
                projectSelected |= LoadProject();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
            {
                ImGui::SetTooltip("Pick a folder that contains a %s", ProjectFile);
            }
        }
        ImGui::EndChild();

        ImGui::SameLine(0.0f, 20.0f);
        if (ImGui::BeginChild("Recent", ImVec2(0.0f, 0.0f)))
        {
            projectSelected |= RecentProjects();
        }
        ImGui::EndChild();

        projectSelected |= NewProjectDialog();
        MessagePopup();
    }
    // End is needed even when Begin returned false
    ImGui::End();

    return projectSelected;
}

bool ProjectBrowserManager::RecentProjects()
{
    ImGui::TextDisabled("RECENT PROJECTS");
    ImGui::Spacing();

    if (m_previousProjects.empty())
    {
        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("No recent projects yet. Create a new project, or open an existing project folder.");
        ImGui::PopTextWrapPos();
        return false;
    }

    // The list changes when a project is opened or removed, so act after drawing it
    std::optional<size_t> openIndex;
    std::optional<size_t> removeIndex;

    const ImGuiStyle& style = ImGui::GetStyle();
    const float lineHeight = ImGui::GetTextLineHeight();
    const float rowHeight = lineHeight * 2.0f + 18.0f;
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    for (size_t i = 0; i < m_previousProjects.size(); i++)
    {
        const PreviousProject& project = m_previousProjects[i];
        ImGui::PushID(static_cast<int>(i));

        const ImVec2 rowMin = ImGui::GetCursorScreenPos();
        const ImVec2 rowMax(rowMin.x + ImGui::GetContentRegionAvail().x, rowMin.y + rowHeight);
        const bool rowHovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(rowMin, rowMax);

        ImGui::SetNextItemAllowOverlap(); // the remove button sits on top
        if (ImGui::Selectable("##Project", false, ImGuiSelectableFlags_None, ImVec2(rowMax.x - rowMin.x, rowHeight)))
        {
            openIndex = i;
        }
        const ImVec2 nextRow = ImGui::GetCursorScreenPos();
        const bool rowItemHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal);

        if (ImGui::BeginPopupContextItem("ProjectMenu"))
        {
            if (ImGui::MenuItem("Open", nullptr, false, project.Exists))
            {
                openIndex = i;
            }
            if (ImGui::MenuItem("Show in Explorer", nullptr, false, project.Exists))
            {
                ShellExecuteW(nullptr, L"open", project.Path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            if (ImGui::MenuItem("Copy Path"))
            {
                ImGui::SetClipboardText(ToUtf8(project.Path).c_str());
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Remove from List"))
            {
                removeIndex = i;
            }
            ImGui::EndPopup();
        }

        // Folder icon, name and path
        const float iconSize = lineHeight * 1.7f;
        const ImU32 iconColor = project.Exists ? FolderColor : ImGui::GetColorU32(ImGuiCol_TextDisabled);
        const ImVec2 iconPos(rowMin.x + 12.0f, floorf(rowMin.y + (rowHeight - iconSize) * 0.5f));
        drawList->AddText(ImGui::GetFont(), iconSize, iconPos, iconColor, project.Exists ? FolderGlyph : WarningGlyph);

        const float textX = rowMin.x + 12.0f + iconSize * 1.4f;
        const float removeWidth = lineHeight + style.FramePadding.x * 2.0f;
        const float textMaxX = rowMax.x - (rowHovered ? removeWidth + 12.0f : 8.0f);
        const float textY = rowMin.y + 8.0f;
        const std::string name = project.Name.empty() ? ToUtf8(project.Path.filename()) : project.Name;
        const std::string path = ToUtf8(project.Path);
        const std::string detail = project.Exists ? path : "Not found: " + path;

        // Last edit on the right of the name line
        float nameMaxX = textMaxX;
        if (project.LastEdit)
        {
            const std::string lastEdit = FormatLastEdit(*project.LastEdit);
            const float width = ImGui::CalcTextSize(lastEdit.c_str()).x;
            if (textMaxX - width - textX > 80.0f)
            {
                drawList->AddText(ImVec2(textMaxX - width, textY), ImGui::GetColorU32(ImGuiCol_TextDisabled), lastEdit.c_str());
                nameMaxX = textMaxX - width - 16.0f;
            }
        }

        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(project.Exists ? ImGuiCol_Text : ImGuiCol_TextDisabled));
        ImGui::RenderTextEllipsis(drawList, ImVec2(textX, textY), ImVec2(nameMaxX, textY + lineHeight), nameMaxX, name.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
        ImGui::PushStyleColor(ImGuiCol_Text, project.Exists ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : ErrorColor);
        ImGui::RenderTextEllipsis(drawList, ImVec2(textX, textY + lineHeight + 2.0f), ImVec2(textMaxX, textY + lineHeight * 2.0f + 2.0f), textMaxX, detail.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();

        // Remove button while the row is hovered
        if (rowHovered)
        {
            ImGui::SetCursorScreenPos(ImVec2(rowMax.x - removeWidth - 8.0f, floorf(rowMin.y + (rowHeight - ImGui::GetFrameHeight()) * 0.5f)));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            if (ImGui::Button(XMarkGlyph, ImVec2(removeWidth, 0.0f)))
            {
                removeIndex = i;
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("Remove from the list (the files are kept)");
            }
            ImGui::SetCursorScreenPos(nextRow);
        }
        if (rowItemHovered)
        {
            if (project.LastEdit)
            {
                ImGui::SetTooltip("%s\nLast edited %s", path.c_str(), FormatFullDate(*project.LastEdit).c_str());
            }
            else
            {
                ImGui::SetTooltip("%s", path.c_str());
            }
        }

        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0.0f, 0.0f));

    if (removeIndex)
    {
        RemoveProjectFromOldProjects(m_previousProjects[*removeIndex].Path);
        return false;
    }
    if (openIndex)
    {
        const PreviousProject project = m_previousProjects[*openIndex];
        if (!DoesProjectFileExist(project.Path))
        {
            ShowMessage("Project not found", ToUtf8(project.Path) + " has no " + ProjectFile + ".\n\nThe folder may have been moved or deleted, or it is on a drive that is not connected.");
            return false;
        }
        // The name may have changed since the list was read
        SelectProject(project.Path, ReadProjectNameFromIni(project.Path));
        return true;
    }
    return false;
}

std::string ProjectBrowserManager::ValidateNewProject(const std::string& name, const fs::path& location) const
{
    if (name.empty())
    {
        return "Enter a project name";
    }
    if (name.front() == ' ' || name.back() == ' ' || name.back() == '.')
    {
        return "The name can not start or end with a space or end with a dot";
    }
    if (name.find_first_of("\\/:*?\"<>|") != std::string::npos)
    {
        return "The name can not contain \\ / : * ? \" < > |";
    }
    if (location.empty())
    {
        return "Choose a location";
    }
    if (!location.is_absolute())
    {
        return "The location has to be a full path, like C:\\Projects";
    }
    std::error_code error;
    const fs::path target = location / FromUtf8(name);
    if (fs::exists(target / ProjectFile, error))
    {
        return "There is already a project in this folder, open it instead";
    }
    if (fs::exists(target, error))
    {
        if (!fs::is_directory(target, error))
        {
            return "A file with this name already exists there";
        }
        if (!fs::is_empty(target, error))
        {
            return "The folder already exists and is not empty";
        }
    }
    return std::string();
}

bool ProjectBrowserManager::NewProjectDialog()
{
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (m_openNewProject)
    {
        m_openNewProject = false;
        m_createError.clear();

        // Next to the most recent project, otherwise in Documents
        fs::path location = DocumentsFolder();
        if (!m_previousProjects.empty() && m_previousProjects.front().Path.has_parent_path())
        {
            location = m_previousProjects.front().Path.parent_path();
        }
        strncpy_s(m_newProjectLocation, ToUtf8(location).c_str(), _TRUNCATE);

        std::string name = "New Project";
        for (int i = 2; i < 100 && !ValidateNewProject(name, location).empty(); i++)
        {
            name = "New Project " + std::to_string(i);
        }
        strncpy_s(m_newProjectName, name.c_str(), _TRUNCATE);
        ImGui::OpenPopup("New Project");
    }

    bool created = false;
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(540.0f, viewport->Size.x - 40.0f), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));
    const bool open = ImGui::BeginPopupModal("New Project", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar();
    if (open)
    {
        const float labelWidth = 80.0f;
        ImGui::AlignTextToFramePadding();
        ImGui::Text("Name");
        ImGui::SameLine(labelWidth);
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##Name", m_newProjectName, sizeof(m_newProjectName), ImGuiInputTextFlags_AutoSelectAll);

        ImGui::AlignTextToFramePadding();
        ImGui::Text("Location");
        ImGui::SameLine(labelWidth);
        const char* browseLabel = "Browse...";
        const float browseWidth = ImGui::CalcTextSize(browseLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SetNextItemWidth(-(browseWidth + ImGui::GetStyle().ItemSpacing.x));
        ImGui::InputText("##Location", m_newProjectLocation, sizeof(m_newProjectLocation));
        ImGui::SameLine();
        if (ImGui::Button(browseLabel))
        {
            const fs::path folder = SelectFromFileExplorer(FromUtf8(m_newProjectLocation));
            if (!folder.empty())
            {
                strncpy_s(m_newProjectLocation, ToUtf8(folder).c_str(), _TRUNCATE);
            }
        }

        const std::string name = m_newProjectName;
        const fs::path location = NormalizeFolder(FromUtf8(Trim(m_newProjectLocation)));
        const std::string error = ValidateNewProject(name, location);

        ImGui::Spacing();
        ImGui::PushTextWrapPos(0.0f);
        if (!error.empty())
        {
            ImGui::TextColored(ErrorColor, "%s", error.c_str());
        }
        else if (!m_createError.empty())
        {
            ImGui::TextColored(ErrorColor, "%s", m_createError.c_str());
        }
        else
        {
            ImGui::TextDisabled("Creates %s", ToUtf8(location / FromUtf8(name)).c_str());
        }
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Buttons on the right
        const float buttonWidth = 110.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttonWidth * 2.0f - ImGui::GetStyle().ItemSpacing.x);
        ImGui::BeginDisabled(!error.empty());
        const bool enter = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
        const bool create = ImGui::Button("Create", ImVec2(buttonWidth, 0.0f)) || (enter && error.empty());
        ImGui::EndDisabled();
        ImGui::SameLine();
        const bool cancel = ImGui::Button("Cancel", ImVec2(buttonWidth, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);

        if (create)
        {
            const fs::path path = location / FromUtf8(name);
            m_createError = CreateProject(path, name);
            if (m_createError.empty())
            {
                // A new project opens right away
                SelectProject(path, name);
                created = true;
                ImGui::CloseCurrentPopup();
            }
        }
        else if (cancel)
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return created;
}

void ProjectBrowserManager::ShowMessage(const std::string& title, const std::string& message)
{
    m_messageTitle = title;
    m_message = message;
    m_openMessage = true;
}

void ProjectBrowserManager::MessagePopup()
{
    // The title changes, the ### part keeps the popup's id
    const std::string id = m_messageTitle + "###ProjectBrowserMessage";
    if (m_openMessage)
    {
        m_openMessage = false;
        ImGui::OpenPopup(id.c_str());
    }

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(460.0f, viewport->Size.x - 40.0f), 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f, 16.0f));
    const bool open = ImGui::BeginPopupModal(id.c_str(), nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar();
    if (open)
    {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextUnformatted(m_message.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        const float buttonWidth = 110.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - buttonWidth);
        if (ImGui::Button("OK", ImVec2(buttonWidth, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
            ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void ProjectBrowserManager::RemoveProjectFromOldProjects(const fs::path& path)
{
    for (auto it = m_previousProjects.begin(); it != m_previousProjects.end(); ++it)
    {
        if (SamePath(it->Path, path))
        {
            m_previousProjects.erase(it);
            break;
        }
    }
    WritePreviousProjects();
}

std::string ProjectBrowserManager::CreateProject(const fs::path& path, const std::string& name)
{
    std::error_code ec;
    fs::create_directories(path, ec); // Creates all intermediate directories if needed
    if (ec)
    {
        Logger::Error("Failed to create project directory {}: {}", ToUtf8(path), ec.message());
        return "Could not create the folder: " + ec.message();
    }

    const fs::path filePath = path / ProjectFile;
    Json::Object project;
    project.emplace("Name", name);
    Json::Serialize(project, filePath);
    if (!DoesProjectFileExist(path))
    {
        Logger::Error("Failed to write {}", ToUtf8(filePath));
        return std::string("Could not write ") + ProjectFile;
    }
    return std::string();
}

void ProjectBrowserManager::SelectProject(const fs::path& path, const std::string& name)
{
    IOManager::ProjectDirectory = NormalizeFolder(path);
    IOManager::ProjectName = name;
    // Most recent first
    for (auto it = m_previousProjects.begin(); it != m_previousProjects.end(); ++it)
    {
        if (SamePath(it->Path, path))
        {
            m_previousProjects.erase(it);
            break;
        }
    }
    m_previousProjects.push_front(PreviousProject(IOManager::ProjectDirectory, name, true));
    WritePreviousProjects();
}

bool ProjectBrowserManager::LoadProject()
{
    fs::path startFolder;
    if (!m_previousProjects.empty())
    {
        startFolder = m_previousProjects.front().Path.parent_path();
    }
    const fs::path path = SelectFromFileExplorer(startFolder);
    if (path.empty())
    {
        return false; // cancelled
    }
    if (!DoesProjectFileExist(path))
    {
        ShowMessage("Not a Spectral project", ToUtf8(path) + " has no " + ProjectFile + ".\n\nPick the folder that contains it, or create a new project.");
        return false;
    }
    SelectProject(path, ReadProjectNameFromIni(path));
    return true;
}

bool ProjectBrowserManager::DoesProjectFileExist(const fs::path& path)
{
    if (path.empty())
    {
        return false;
    }
    std::error_code error;
    return fs::is_regular_file(path / ProjectFile, error);
}

std::string ProjectBrowserManager::ReadProjectNameFromIni(const fs::path& path)
{
    Json projectDescription = Json::ParseFile(path / ProjectFile);
    if (!projectDescription.HasError() && projectDescription.IsObject() && projectDescription.Has("Name") && projectDescription["Name"].IsString())
    {
        const std::string name = projectDescription["Name"].AsString();
        if (!name.empty())
        {
            return name;
        }
    }
    return ToUtf8(NormalizeFolder(path).filename());
}

fs::path ProjectBrowserManager::SelectFromFileExplorer(const fs::path& startFolder)
{
    // The Vista folder picker, SHBrowseForFolder only shows a small tree
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    fs::path selectedPath;
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
    {
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(L"Select a folder");
        std::error_code error;
        if (!startFolder.empty() && fs::is_directory(startFolder, error))
        {
            IShellItem* folder = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(startFolder.c_str(), nullptr, IID_PPV_ARGS(&folder))))
            {
                dialog->SetFolder(folder);
                folder->Release();
            }
        }
        if (SUCCEEDED(dialog->Show(Render::GetWindowHandle())))
        {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)))
            {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    selectedPath = NormalizeFolder(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dialog->Release();
    }
    else
    {
        Logger::Error("Could not open the folder picker");
    }
    if (SUCCEEDED(init))
    {
        CoUninitialize();
    }
    return selectedPath;
}
#endif
