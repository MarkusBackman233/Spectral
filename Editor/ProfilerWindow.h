#pragma once
#include <string>
#include <vector>

// View > Profiler (F3): where the frame time goes. GPU time per render pass (GpuProfiler's timestamp queries), CPU
// time per frame stage, draws / instances / triangles, a frame time graph and whether the frame waits for the GPU,
// the CPU or vsync. Numbers are averaged over half a second so they can be read; the graph shows every frame.
// While the game plays fullscreen it is a compact overlay in the corner instead of a panel.
class ProfilerWindow
{
public:
	void Update(bool fullscreenPlaying);
	bool IsOpen() const { return m_open; }
	void SetOpen(bool open) { m_open = open; }
	bool* OpenFlag() { return &m_open; }

private:
	struct Row
	{
		std::string Name; // Without the indentation
		int Depth = 0;
		double Sum = 0.0;
		double Peak = 0.0;
		long long Triangles = 0;
		long long Draws = 0;
		// Published averages
		float Average = 0.0f;
		float Max = 0.0f;
		float AverageTriangles = 0.0f;
		float AverageDraws = 0.0f;
		bool Seen = false;
	};

	void Collect();
	void Publish();
	void DrawPanel();
	void DrawOverlay();
	void DrawSummary();
	void DrawGraph(float height);
	void DrawRows(const char* id, std::vector<Row>& rows, float total, bool showDraws, int limit);
	static void Accumulate(std::vector<Row>& rows, const std::string& indentedName, float ms, long long triangles, long long draws);

	bool m_open = false;
	bool m_enabledProfiler = false; // GpuProfiler was turned on by this window (the stress test turns it on itself)
	bool m_paused = false;

	// Every frame, for the graph
	static constexpr int HistorySize = 300;
	float m_frameHistory[HistorySize] = {};
	float m_gpuHistory[HistorySize] = {};
	int m_historyNext = 0;
	int m_historyCount = 0;

	// Half second windows
	float m_windowTime = 0.0f;
	int m_windowFrames = 0;
	double m_frameSum = 0.0, m_gpuSum = 0.0, m_presentSum = 0.0, m_spanSum = 0.0;
	float m_framePeak = 0.0f;
	double m_drawSum = 0.0, m_instanceSum = 0.0, m_triangleSum = 0.0;
	std::vector<Row> m_gpuRows;
	std::vector<Row> m_cpuRows;

	float m_frame = 0.0f, m_frameMax = 0.0f, m_gpu = 0.0f, m_gpuSpan = 0.0f, m_present = 0.0f;
	float m_draws = 0.0f, m_instances = 0.0f, m_triangles = 0.0f;
	bool m_hasData = false;
};
