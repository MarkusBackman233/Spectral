#include "GpuProfiler.h"
#include <algorithm>

bool GpuProfiler::VSync = true;
GpuProfiler::DrawStats GpuProfiler::Current;

GpuProfiler& GpuProfiler::Get()
{
	static GpuProfiler profiler;
	return profiler;
}

void GpuProfiler::CountDraw(unsigned int instances, unsigned long long trianglesPerInstance)
{
	Current.Draws++;
	Current.Instances += instances;
	Current.Triangles += static_cast<long long>(trianglesPerInstance) * instances;
}

void GpuProfiler::AddCpuTime(const char* name, float milliseconds)
{
	for (Result& result : m_cpuFrame)
	{
		if (result.Name == name)
		{
			result.Milliseconds += milliseconds;
			return;
		}
	}
	m_cpuFrame.push_back({ name, milliseconds });
}

bool GpuProfiler::CreateQuery(ID3D11Device* device, D3D11_QUERY type, Microsoft::WRL::ComPtr<ID3D11Query>& query)
{
	if (query)
	{
		return true;
	}
	D3D11_QUERY_DESC desc{};
	desc.Query = type;
	return SUCCEEDED(device->CreateQuery(&desc, query.GetAddressOf()));
}

void GpuProfiler::BeginFrame(ID3D11DeviceContext* context)
{
	// The previous frame's CPU stages and draws are complete now
	m_cpuResults = m_cpuFrame;
	m_cpuFrame.clear();
	m_lastDraws = Current;
	Current = DrawStats{};
	if (!Enabled || m_inFrame)
	{
		return;
	}
	Frame& frame = m_frames[m_current];
	// Still waiting for this slot's queries (the GPU is more than FrameCount frames behind): skip timing this frame
	if (frame.Pending && !ReadBack(context, frame))
	{
		return;
	}
	Microsoft::WRL::ComPtr<ID3D11Device> device;
	context->GetDevice(device.GetAddressOf());
	if (!CreateQuery(device.Get(), D3D11_QUERY_TIMESTAMP_DISJOINT, frame.Disjoint) ||
		!CreateQuery(device.Get(), D3D11_QUERY_TIMESTAMP, frame.FrameStart) ||
		!CreateQuery(device.Get(), D3D11_QUERY_TIMESTAMP, frame.FrameEnd))
	{
		return;
	}
	frame.Used = 0;
	context->Begin(frame.Disjoint.Get());
	context->End(frame.FrameStart.Get());
	m_inFrame = true;
	m_depth = 0;
}

void GpuProfiler::Begin(ID3D11DeviceContext* context, const char* name)
{
	if (!m_inFrame)
	{
		return;
	}
	Frame& frame = m_frames[m_current];
	if (frame.Used >= static_cast<int>(frame.Pairs.size()))
	{
		frame.Pairs.emplace_back();
	}
	Pair& pair = frame.Pairs[frame.Used++];
	Microsoft::WRL::ComPtr<ID3D11Device> device;
	context->GetDevice(device.GetAddressOf());
	if (!CreateQuery(device.Get(), D3D11_QUERY_TIMESTAMP, pair.Start) || !CreateQuery(device.Get(), D3D11_QUERY_TIMESTAMP, pair.End))
	{
		frame.Used--;
		return;
	}
	pair.Name = name;
	pair.Depth = m_depth++;
	pair.Ended = false;
	// Counts at the start, End keeps the difference
	pair.Triangles = Current.Triangles;
	pair.Draws = Current.Draws;
	context->End(pair.Start.Get());
}

void GpuProfiler::End(ID3D11DeviceContext* context, const char* name)
{
	if (!m_inFrame)
	{
		return;
	}
	Frame& frame = m_frames[m_current];
	// The innermost open scope of that name
	for (int i = frame.Used - 1; i >= 0; i--)
	{
		Pair& pair = frame.Pairs[i];
		if (!pair.Ended && pair.Name == name)
		{
			context->End(pair.End.Get());
			pair.Ended = true;
			pair.Triangles = Current.Triangles - pair.Triangles;
			pair.Draws = Current.Draws - pair.Draws;
			m_depth = std::max(m_depth - 1, 0);
			return;
		}
	}
}

void GpuProfiler::EndFrame(ID3D11DeviceContext* context)
{
	if (!m_inFrame)
	{
		return;
	}
	Frame& frame = m_frames[m_current];
	context->End(frame.FrameEnd.Get());
	context->End(frame.Disjoint.Get());
	frame.Pending = true;
	m_inFrame = false;
	m_current = (m_current + 1) % FrameCount;

	// The oldest frame in flight, if it is done
	for (int i = 1; i < FrameCount; i++)
	{
		Frame& old = m_frames[(m_current + i) % FrameCount];
		if (old.Pending)
		{
			ReadBack(context, old);
			break;
		}
	}
}

bool GpuProfiler::ReadBack(ID3D11DeviceContext* context, Frame& frame)
{
	D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
	if (context->GetData(frame.Disjoint.Get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
	{
		return false;
	}
	frame.Pending = false;
	if (disjoint.Disjoint || disjoint.Frequency == 0)
	{
		return true;
	}
	const double toMs = 1000.0 / static_cast<double>(disjoint.Frequency);
	UINT64 frameStart = 0, frameEnd = 0;
	if (context->GetData(frame.FrameStart.Get(), &frameStart, sizeof(frameStart), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
		context->GetData(frame.FrameEnd.Get(), &frameEnd, sizeof(frameEnd), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
	{
		return true;
	}
	m_gpuFrameTime = static_cast<float>((frameEnd - frameStart) * toMs);
	m_gpuResults.clear();
	for (int i = 0; i < frame.Used; i++)
	{
		const Pair& pair = frame.Pairs[i];
		UINT64 start = 0, end = 0;
		if (!pair.Ended || context->GetData(pair.Start.Get(), &start, sizeof(start), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
			context->GetData(pair.End.Get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK || end < start)
		{
			continue;
		}
		// Nested scopes are indented, repeated names add up
		const std::string name = std::string(static_cast<size_t>(pair.Depth) * 2, ' ') + pair.Name;
		const float ms = static_cast<float>((end - start) * toMs);
		auto it = std::find_if(m_gpuResults.begin(), m_gpuResults.end(), [&name](const Result& r) { return r.Name == name; });
		if (it != m_gpuResults.end())
		{
			it->Milliseconds += ms;
			it->Triangles += pair.Triangles;
			it->Draws += pair.Draws;
		}
		else
		{
			m_gpuResults.push_back({ name, ms, pair.Triangles, pair.Draws });
		}
	}
	return true;
}
