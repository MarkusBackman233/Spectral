#include "ProfilerWindow.h"
#include "src/IMGUI/imgui.h"
#include "src/IMGUI/imgui_internal.h"
#include "GpuProfiler.h"
#include <algorithm>
#include <cstdio>

namespace
{
    constexpr float PublishInterval = 0.5f;
    // The CPU stage Main.cpp times around Present: how long the CPU waited for the GPU (or vsync)
    const char* const PresentStage = "Present (waits for the GPU)";

    ImU32 ShareColor(float share)
    {
        // Green for small, orange, red for what dominates the frame
        if (share > 0.35f)
        {
            return IM_COL32(230, 90, 70, 255);
        }
        if (share > 0.12f)
        {
            return IM_COL32(235, 170, 60, 255);
        }
        return IM_COL32(110, 190, 110, 255);
    }

    void FormatCount(char* buffer, size_t size, double value)
    {
        if (value >= 1.0e6)
        {
            snprintf(buffer, size, "%.2f M", value / 1.0e6);
        }
        else if (value >= 1.0e4)
        {
            snprintf(buffer, size, "%.1f k", value / 1.0e3);
        }
        else
        {
            snprintf(buffer, size, "%.0f", value);
        }
    }
}

void ProfilerWindow::Update(bool fullscreenPlaying)
{
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F3, false))
    {
        m_open = !m_open;
    }

    GpuProfiler& profiler = GpuProfiler::Get();
    if (m_open && !profiler.Enabled)
    {
        profiler.Enabled = true;
        m_enabledProfiler = true;
    }
    else if (!m_open && m_enabledProfiler)
    {
        profiler.Enabled = false;
        m_enabledProfiler = false;
    }
    if (!m_open)
    {
        m_hasData = false;
        m_historyCount = 0;
        return;
    }

    if (!m_paused)
    {
        Collect();
    }
    if (fullscreenPlaying)
    {
        DrawOverlay();
    }
    else
    {
        DrawPanel();
    }
}

void ProfilerWindow::Accumulate(std::vector<Row>& rows, const std::string& indentedName, float ms, long long triangles, long long draws)
{
    // The profiler indents nested scopes with two spaces per level
    size_t spaces = 0;
    while (spaces < indentedName.size() && indentedName[spaces] == ' ')
    {
        spaces++;
    }
    const std::string name = indentedName.substr(spaces);
    const int depth = static_cast<int>(spaces / 2);
    auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& row) { return row.Name == name && row.Depth == depth; });
    if (it == rows.end())
    {
        Row row;
        row.Name = name;
        row.Depth = depth;
        rows.push_back(row);
        it = rows.end() - 1;
    }
    it->Sum += ms;
    it->Peak = std::max(it->Peak, static_cast<double>(ms));
    it->Triangles += triangles;
    it->Draws += draws;
    it->Seen = true;
}

void ProfilerWindow::Collect()
{
    const GpuProfiler& profiler = GpuProfiler::Get();
    const float frameMs = ImGui::GetIO().DeltaTime * 1000.0f;
    // GPU work: the top level passes. The span from the frame's first to last timestamp also holds the time the GPU
    // sat idle waiting for vsync or for the CPU's commands
    float gpuMs = 0.0f;
    for (const GpuProfiler::Result& result : profiler.GetGpuResults())
    {
        if (!result.Name.empty() && result.Name[0] != ' ')
        {
            gpuMs += result.Milliseconds;
        }
    }
    m_spanSum += profiler.GetGpuFrameTime();

    m_frameHistory[m_historyNext] = frameMs;
    m_gpuHistory[m_historyNext] = gpuMs;
    m_historyNext = (m_historyNext + 1) % HistorySize;
    m_historyCount = std::min(m_historyCount + 1, HistorySize);

    m_windowFrames++;
    m_windowTime += ImGui::GetIO().DeltaTime;
    m_frameSum += frameMs;
    m_gpuSum += gpuMs;
    m_framePeak = std::max(m_framePeak, frameMs);
    const GpuProfiler::DrawStats& draws = profiler.GetDrawStats();
    m_drawSum += draws.Draws;
    m_instanceSum += static_cast<double>(draws.Instances);
    m_triangleSum += static_cast<double>(draws.Triangles);

    for (const GpuProfiler::Result& result : profiler.GetGpuResults())
    {
        Accumulate(m_gpuRows, result.Name, result.Milliseconds, result.Triangles, result.Draws);
    }
    for (const GpuProfiler::Result& result : profiler.GetCpuResults())
    {
        Accumulate(m_cpuRows, result.Name, result.Milliseconds, 0, 0);
        if (result.Name == PresentStage)
        {
            m_presentSum += result.Milliseconds;
        }
    }

    if (m_windowTime >= PublishInterval)
    {
        Publish();
    }
}

void ProfilerWindow::Publish()
{
    const double frames = std::max(m_windowFrames, 1);
    m_frame = static_cast<float>(m_frameSum / frames);
    m_frameMax = m_framePeak;
    m_gpu = static_cast<float>(m_gpuSum / frames);
    m_present = static_cast<float>(m_presentSum / frames);
    m_gpuSpan = static_cast<float>(m_spanSum / frames);
    m_draws = static_cast<float>(m_drawSum / frames);
    m_instances = static_cast<float>(m_instanceSum / frames);
    m_triangles = static_cast<float>(m_triangleSum / frames);

    for (std::vector<Row>* rows : { &m_gpuRows, &m_cpuRows })
    {
        // Scopes that didn't run in this window (a pass that was turned off) drop out
        rows->erase(std::remove_if(rows->begin(), rows->end(), [](const Row& row) { return !row.Seen; }), rows->end());
        for (Row& row : *rows)
        {
            row.Average = static_cast<float>(row.Sum / frames);
            row.Max = static_cast<float>(row.Peak);
            row.AverageTriangles = static_cast<float>(row.Triangles / frames);
            row.AverageDraws = static_cast<float>(row.Draws / frames);
            row.Sum = 0.0;
            row.Peak = 0.0;
            row.Triangles = 0;
            row.Draws = 0;
            row.Seen = false;
        }
    }

    m_windowTime = 0.0f;
    m_windowFrames = 0;
    m_frameSum = m_gpuSum = m_presentSum = m_spanSum = 0.0;
    m_framePeak = 0.0f;
    m_drawSum = m_instanceSum = m_triangleSum = 0.0;
    m_hasData = true;
}

void ProfilerWindow::DrawSummary()
{
    if (!m_hasData)
    {
        ImGui::TextDisabled("Measuring...");
        return;
    }
    const float fps = m_frame > 0.0f ? 1000.0f / m_frame : 0.0f;
    // CPU work: the frame minus the time spent waiting in Present
    const float cpu = std::max(m_frame - m_present, 0.0f);
    ImGui::Text("Frame %.2f ms (%.0f fps), worst %.1f ms", m_frame, fps, m_frameMax);
    ImGui::Text("GPU %.2f ms   CPU %.2f ms   waiting in Present %.2f ms", m_gpu, cpu, m_present);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("GPU: the passes' own time (%.2f ms from the frame's first to last GPU timestamp, idle gaps included)\n"
            "CPU: the frame minus the wait in Present", m_gpuSpan);
    }

    // What the frame waits for
    const char* verdict;
    ImU32 color;
    if (GpuProfiler::VSync && m_gpu < m_frame * 0.85f && cpu < m_frame * 0.85f)
    {
        verdict = "Limited by vsync (turn VSync off to see the real cost)";
        color = IM_COL32(150, 170, 230, 255);
    }
    else if (m_gpu >= cpu)
    {
        verdict = "GPU bound: the render passes below decide the frame time";
        color = IM_COL32(235, 170, 60, 255);
    }
    else
    {
        verdict = "CPU bound: the CPU stages below decide the frame time";
        color = IM_COL32(230, 110, 90, 255);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    ImGui::TextUnformatted(verdict);
    ImGui::PopStyleColor();

    char draws[32], instances[32], triangles[32];
    FormatCount(draws, sizeof(draws), m_draws);
    FormatCount(instances, sizeof(instances), m_instances);
    FormatCount(triangles, sizeof(triangles), m_triangles);
    ImGui::Text("Draws %s   instances %s   triangles %s", draws, instances, triangles);
}

void ProfilerWindow::DrawGraph(float height)
{
    const float width = std::max(ImGui::GetContentRegionAvail().x, 100.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##frameGraph", ImVec2(width, height));
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 end(origin.x + width, origin.y + height);
    drawList->AddRectFilled(origin, end, IM_COL32(20, 20, 24, 200));

    // The scale fits the slowest frame shown, at least one 60 fps frame
    float top = 1000.0f / 60.0f;
    for (int i = 0; i < m_historyCount; i++)
    {
        top = std::max(top, std::max(m_frameHistory[i], m_gpuHistory[i]));
    }
    top *= 1.1f;
    const auto toY = [&](float ms) { return end.y - std::min(ms / top, 1.0f) * height; };

    // 60 / 30 fps lines
    const float guides[] = { 1000.0f / 60.0f, 1000.0f / 30.0f };
    const char* guideNames[] = { "60 fps", "30 fps" };
    for (int i = 0; i < 2; i++)
    {
        if (guides[i] < top)
        {
            const float y = toY(guides[i]);
            drawList->AddLine(ImVec2(origin.x, y), ImVec2(end.x, y), IM_COL32(255, 255, 255, 40));
            drawList->AddText(ImVec2(origin.x + 4.0f, y - ImGui::GetTextLineHeight()), IM_COL32(255, 255, 255, 90), guideNames[i]);
        }
    }

    if (m_historyCount > 1)
    {
        const float step = width / static_cast<float>(HistorySize - 1);
        const int first = (m_historyNext - m_historyCount + HistorySize) % HistorySize;
        const float startX = end.x - step * static_cast<float>(m_historyCount - 1);
        for (int series = 0; series < 2; series++)
        {
            const float* values = series == 0 ? m_frameHistory : m_gpuHistory;
            const ImU32 color = series == 0 ? IM_COL32(230, 230, 230, 255) : IM_COL32(235, 170, 60, 255);
            ImVec2 previous;
            for (int i = 0; i < m_historyCount; i++)
            {
                const ImVec2 point(startX + step * static_cast<float>(i), toY(values[(first + i) % HistorySize]));
                if (i > 0)
                {
                    drawList->AddLine(previous, point, color, 1.0f);
                }
                previous = point;
            }
        }
    }
    drawList->AddRect(origin, end, IM_COL32(255, 255, 255, 50));
    char label[48];
    snprintf(label, sizeof(label), "%.1f ms", top);
    drawList->AddText(ImVec2(end.x - ImGui::CalcTextSize(label).x - 4.0f, origin.y + 2.0f), IM_COL32(255, 255, 255, 120), label);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("White: whole frame. Orange: GPU time");
    }
}

void ProfilerWindow::DrawRows(const char* id, std::vector<Row>& rows, float total, bool showDraws, int limit)
{
    const int columns = showDraws ? 5 : 3;
    if (!ImGui::BeginTable(id, columns, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp))
    {
        return;
    }
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.2f);
    ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 64.0f);
    ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    if (showDraws)
    {
        ImGui::TableSetupColumn("Draws", ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn("Triangles", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    }
    ImGui::TableHeadersRow();

    int shown = 0;
    for (const Row& row : rows)
    {
        if (limit > 0 && (row.Depth > 0 || shown >= limit))
        {
            continue;
        }
        shown++;
        const float share = total > 0.0f ? row.Average / total : 0.0f;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (row.Depth == 0)
        {
            ImGui::TextUnformatted(row.Name.c_str());
        }
        else
        {
            // Nested scopes are part of the row above
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + static_cast<float>(row.Depth) * 12.0f);
            ImGui::TextDisabled("%s", row.Name.c_str());
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s\naverage %.3f ms, slowest frame %.3f ms", row.Name.c_str(), row.Average, row.Max);
        }
        ImGui::TableNextColumn();
        ImGui::Text("%.2f", row.Average);
        ImGui::TableNextColumn();
        {
            // Bar of the row's share of the total
            const ImVec2 position = ImGui::GetCursorScreenPos();
            const float width = ImGui::GetContentRegionAvail().x;
            const float height = ImGui::GetTextLineHeight();
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            drawList->AddRectFilled(position, ImVec2(position.x + width, position.y + height), IM_COL32(255, 255, 255, 18));
            drawList->AddRectFilled(position, ImVec2(position.x + width * std::clamp(share, 0.0f, 1.0f), position.y + height),
                row.Depth == 0 ? ShareColor(share) : (ShareColor(share) & 0x00FFFFFF) | 0x90000000);
            char percent[16];
            snprintf(percent, sizeof(percent), "%.0f%%", share * 100.0f);
            drawList->AddText(ImVec2(position.x + 4.0f, position.y), IM_COL32(255, 255, 255, 230), percent);
            ImGui::Dummy(ImVec2(width, height));
        }
        if (showDraws)
        {
            char buffer[32];
            ImGui::TableNextColumn();
            if (row.AverageDraws > 0.0f)
            {
                FormatCount(buffer, sizeof(buffer), row.AverageDraws);
                ImGui::TextUnformatted(buffer);
            }
            ImGui::TableNextColumn();
            if (row.AverageTriangles > 0.0f)
            {
                FormatCount(buffer, sizeof(buffer), row.AverageTriangles);
                ImGui::TextUnformatted(buffer);
            }
        }
    }
    ImGui::EndTable();
}

void ProfilerWindow::DrawPanel()
{
    ImGui::SetNextWindowSize(ImVec2(520.0f, 640.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Profiler", &m_open))
    {
        ImGui::End();
        return;
    }
    if (ImGui::Checkbox("VSync", &GpuProfiler::VSync))
    {
        // Saved with the layout (GuiManager's imgui.ini handler)
        ImGui::MarkIniSettingsDirty();
    }
    ImGui::SetItemTooltip("On, the frame time is at least one screen refresh and hides the real cost");
    ImGui::SameLine();
    ImGui::Checkbox("Pause", &m_paused);
    ImGui::SameLine();
    ImGui::TextDisabled("(F3 toggles, averages over %.1f s)", PublishInterval);

    DrawSummary();
    DrawGraph(90.0f);

    if (m_hasData)
    {
        if (ImGui::CollapsingHeader("GPU passes", ImGuiTreeNodeFlags_DefaultOpen))
        {
            if (m_gpuRows.empty())
            {
                ImGui::TextDisabled("No GPU timings yet (the GPU's timestamps come back a few frames later)");
            }
            DrawRows("##gpu", m_gpuRows, m_gpu, true, 0);
        }
        if (ImGui::CollapsingHeader("CPU stages", ImGuiTreeNodeFlags_DefaultOpen))
        {
            DrawRows("##cpu", m_cpuRows, m_frame, false, 0);
            ImGui::TextDisabled("Present waits for the GPU (or vsync); the rest is CPU work. Indented stages are part of the one above");
        }
    }
    ImGui::End();
}

void ProfilerWindow::DrawOverlay()
{
    // Top right of the game window, click-through
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 10.0f, viewport->WorkPos.y + 10.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowViewport(viewport->ID);
    ImGui::SetNextWindowBgAlpha(0.7f);
    ImGui::SetNextWindowSize(ImVec2(380.0f, 0.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##ProfilerOverlay", nullptr, flags))
    {
        DrawSummary();
        DrawGraph(50.0f);
        if (m_hasData)
        {
            // The biggest top level passes
            std::vector<Row> top;
            for (const Row& row : m_gpuRows)
            {
                if (row.Depth == 0)
                {
                    top.push_back(row);
                }
            }
            std::stable_sort(top.begin(), top.end(), [](const Row& a, const Row& b) { return a.Average > b.Average; });
            DrawRows("##gpuOverlay", top, m_gpu, false, 6);
        }
        ImGui::TextDisabled("F3 hides this");
    }
    ImGui::End();
}
