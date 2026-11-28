#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include <chrono>
#include <string>
#include <vector>

// Frame timing for optimization work: GPU time per pass (D3D11 timestamp queries, read back a few frames later so the
// CPU never waits), CPU time per frame stage, and draw calls / instances / triangles per frame. Off unless something
// turns it on (the stress test, -profile). Scopes may nest; a name used twice in a frame adds up.
//
//   GpuScope(context, "Shadows");          // until the end of the block
//   CpuScope("Scene components");
class GpuProfiler
{
public:
	static GpuProfiler& Get();

	bool Enabled = false;
	// Present without waiting for the screen's refresh (measuring needs frames that aren't capped at 60). The editor's
	// View > VSync, saved in imgui.ini
	static bool VSync;

	// Around everything the GPU does in a frame (RenderManager::Render .. Present)
	void BeginFrame(ID3D11DeviceContext* context);
	void EndFrame(ID3D11DeviceContext* context);
	void Begin(ID3D11DeviceContext* context, const char* name);
	void End(ID3D11DeviceContext* context, const char* name);

	struct Result
	{
		std::string Name;
		float Milliseconds = 0.0f;
		long long Triangles = 0; // Counted draws inside the scope (GPU scopes)
		int Draws = 0;
	};
	// The newest frame whose queries came back: GPU passes in the order they started, and its total GPU time
	const std::vector<Result>& GetGpuResults() const { return m_gpuResults; }
	float GetGpuFrameTime() const { return m_gpuFrameTime; }
	// CPU stages of the last completed frame
	const std::vector<Result>& GetCpuResults() const { return m_cpuResults; }
	void AddCpuTime(const char* name, float milliseconds);

	// Draws of the last completed frame
	struct DrawStats
	{
		int Draws = 0;
		long long Instances = 0;
		long long Triangles = 0;
	};
	static void CountDraw(unsigned int instances, unsigned long long trianglesPerInstance);
	const DrawStats& GetDrawStats() const { return m_lastDraws; }
	// Running counts, a pass can compare before / after
	static DrawStats Current;

	struct Scope
	{
		Scope(ID3D11DeviceContext* context, const char* name) : Context(context), Name(name) { GpuProfiler::Get().Begin(context, name); }
		~Scope() { GpuProfiler::Get().End(Context, Name); }
		ID3D11DeviceContext* Context;
		const char* Name;
	};
	struct CpuTimer
	{
		explicit CpuTimer(const char* name) : Name(name), Start(std::chrono::steady_clock::now()) {}
		~CpuTimer()
		{
			if (GpuProfiler::Get().Enabled)
			{
				GpuProfiler::Get().AddCpuTime(Name, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - Start).count());
			}
		}
		const char* Name;
		std::chrono::steady_clock::time_point Start;
	};

private:
	static constexpr int FrameCount = 5;
	struct Pair
	{
		const char* Name = nullptr;
		Microsoft::WRL::ComPtr<ID3D11Query> Start;
		Microsoft::WRL::ComPtr<ID3D11Query> End;
		int Depth = 0;
		bool Ended = false;
		long long Triangles = 0;
		int Draws = 0;
	};
	struct Frame
	{
		Microsoft::WRL::ComPtr<ID3D11Query> Disjoint;
		Microsoft::WRL::ComPtr<ID3D11Query> FrameStart;
		Microsoft::WRL::ComPtr<ID3D11Query> FrameEnd;
		std::vector<Pair> Pairs;
		int Used = 0;
		bool Pending = false;
	};
	bool ReadBack(ID3D11DeviceContext* context, Frame& frame);
	bool CreateQuery(ID3D11Device* device, D3D11_QUERY type, Microsoft::WRL::ComPtr<ID3D11Query>& query);

	Frame m_frames[FrameCount];
	int m_current = 0;
	bool m_inFrame = false;
	int m_depth = 0;
	std::vector<Result> m_gpuResults;
	float m_gpuFrameTime = 0.0f;
	std::vector<Result> m_cpuFrame;
	std::vector<Result> m_cpuResults;
	DrawStats m_lastDraws;
};

#define SPECTRAL_CONCAT_INNER(a, b) a##b
#define SPECTRAL_CONCAT(a, b) SPECTRAL_CONCAT_INNER(a, b)
#define GpuScope(context, name) GpuProfiler::Scope SPECTRAL_CONCAT(gpuScope, __LINE__)(context, name)
#define CpuScope(name) GpuProfiler::CpuTimer SPECTRAL_CONCAT(cpuScope, __LINE__)(name)
