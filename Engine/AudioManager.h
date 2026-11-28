#pragma once
#include <pch.h>
#include <phonon.h>
#include "AudioSource.h"
#include <shared_mutex>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <thread>
#include <mutex>
#include "Matrix.h"
class AudioManager
{
public:
	static AudioManager* GetInstance() {
		static AudioManager instance;
		return &instance;
	}
	AudioManager();

	void Deinitialize();

	// Number of samples every steam audio effect processes per call
	static constexpr int BlockSize = 256;
	int GetFrameSize() { return BlockSize; }
	int GetSampleRate() const { return m_sampleRate; }

	// World matrix of the listener (the camera), set from the main thread every frame
	void SetListener(const Math::Matrix& listenerWorldMatrix);

	IPLContext GetContext() { return m_context; }
	IPLAudioSettings GetAudioSettings() { return m_audioSettings; }
	IPLHRTF GetHRTF() { return m_hrtf; }
	IPLSimulator GetSimulator() { return m_simulator; }


private:
	void ProcessAudioThread(std::stop_token stopToken);
	// Mixes every playing source into BlockSize interleaved stereo frames
	void RenderBlock(float* output);
	void ApplyLimiter(float* output);
	static float SoftClip(float value);
	float m_limiterEnvelope = 0.0f;

	std::jthread m_audioThread;
	IPLContext m_context;
	IPLHRTF m_hrtf;
	int m_bufferFrameCount = 0;
	int m_sampleRate = 48000;
	int m_deviceChannels = 2;
	int m_deviceBitsPerSample = 32;
	bool m_deviceIsFloat = true;

	IPLAudioBuffer m_sourceBuffer{};
	IPLAudioBuffer m_attenuatedBuffer{};
	IPLAudioBuffer m_binauralBuffer{};

	std::mutex m_listenerMutex;
	Math::Matrix m_listener;

	std::unordered_map<std::string, std::shared_ptr<AudioSource>> m_audioSources;
	mutable std::shared_mutex m_audioSourceLoadingMutex;
	IPLAudioSettings m_audioSettings;

	IPLSimulator m_simulator;
	IPLScene m_scene;

	IAudioClient* m_audioClient;
	IAudioRenderClient* m_renderClient;
	BYTE* m_pData;
	HANDLE m_hEvent;
};

