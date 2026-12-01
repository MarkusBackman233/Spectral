#include "AudioManager.h"
#include <vector>
#include <ostream>
#include <combaseapi.h>
#include <thread>
#include <ksmedia.h>
#include "iRender.h"
#include "AudioSourceComponent.h"
#include "ObjectManager.h"
#include "IOManager.h"
#include <fstream>



AudioManager::AudioManager() : m_context(nullptr)
{
    HRESULT hr = CoInitialize(nullptr);
    if (FAILED(hr)) {
        std::cerr << "CoInitialize failed: " << std::hex << hr << "\n";
    }

    IMMDeviceEnumerator* pEnumerator = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator), (void**)&pEnumerator);
    if (FAILED(hr)) {
        std::cerr << "CoCreateInstance failed: " << std::hex << hr << "\n";

    }

    IMMDevice* pDevice = nullptr;
    hr = pEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
    pEnumerator->Release();
    if (FAILED(hr)) {
        std::cerr << "GetDefaultAudioEndpoint failed: " << std::hex << hr << "\n";

    }

    hr = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&m_audioClient);
    pDevice->Release();
    if (FAILED(hr)) {
        std::cerr << "Activate failed: " << std::hex << hr << "\n";

    }

    WAVEFORMATEX* pwfx = nullptr;
    hr = m_audioClient->GetMixFormat(&pwfx);
    if (FAILED(hr)) {
        std::cerr << "GetMixFormat failed: " << std::hex << hr << "\n";

    }

    // The mixer renders stereo at the device rate and converts to whatever the device wants
    m_deviceChannels = pwfx->nChannels;
    m_sampleRate = static_cast<int>(pwfx->nSamplesPerSec);
    m_deviceBitsPerSample = pwfx->wBitsPerSample;
    m_deviceIsFloat = pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        auto extensible = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(pwfx);
        m_deviceIsFloat = IsEqualGUID(extensible->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
    }

    // Create an event for buffer-ready notifications
    m_hEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (m_hEvent == nullptr) {
        std::cerr << "CreateEvent failed: " << GetLastError() << "\n";

    }

    // Initialize with event-driven mode
    REFERENCE_TIME hnsBufferDuration = 500000; // 50 ms
    hr = m_audioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        hnsBufferDuration,
        0,
        pwfx,
        nullptr
    );
    if (FAILED(hr)) {
        std::cerr << "Initialize failed: " << std::hex << hr << "\n";

    }

    hr = m_audioClient->SetEventHandle(m_hEvent);
    if (FAILED(hr)) {
        std::cerr << "SetEventHandle failed: " << std::hex << hr << "\n";

    }

    hr = m_audioClient->GetService(__uuidof(IAudioRenderClient), (void**)&m_renderClient);
    if (FAILED(hr)) {
        std::cerr << "GetService failed: " << std::hex << hr << "\n";

    }

    UINT32 bufferFrameCount;
    hr = m_audioClient->GetBufferSize(&bufferFrameCount);
    if (FAILED(hr)) {
        std::cerr << "GetBufferSize failed: " << std::hex << hr << "\n";
    }
    m_bufferFrameCount = static_cast<int>(bufferFrameCount);

    // Pre-fill the buffer
    hr = m_renderClient->GetBuffer(bufferFrameCount, &m_pData);
    if (FAILED(hr)) {
        std::cerr << "GetBuffer failed: " << std::hex << hr << "\n";
    }
    memset(m_pData, 0, bufferFrameCount * pwfx->nBlockAlign);
    hr = m_renderClient->ReleaseBuffer(bufferFrameCount, 0);
    if (FAILED(hr)) {
        std::cerr << "ReleaseBuffer failed: " << std::hex << hr << "\n";
    }
    CoTaskMemFree(pwfx);

    static IPLContextSettings contextSettings{};
    contextSettings.version = STEAMAUDIO_VERSION;
    iplContextCreate(&contextSettings, &m_context);

    // Steam audio effects are stateful filters that must always process exactly frameSize samples,
    // so the mixer renders fixed size blocks and buffers them for the device
    m_audioSettings = IPLAudioSettings{ m_sampleRate, BlockSize };

    {
        IPLHRTFSettings hrtfSettings{};
        hrtfSettings.type = IPL_HRTFTYPE_DEFAULT;
        hrtfSettings.volume = 1.0f;
        iplHRTFCreate(m_context, &m_audioSettings, &hrtfSettings, &m_hrtf);
    }

    iplAudioBufferAllocate(m_context, 1, BlockSize, &m_sourceBuffer);
    iplAudioBufferAllocate(m_context, 1, BlockSize, &m_attenuatedBuffer);
    iplAudioBufferAllocate(m_context, 2, BlockSize, &m_binauralBuffer);

    hr = m_audioClient->Start();
    if (FAILED(hr)) {
        std::cerr << "Start failed: " << std::hex << hr << "\n";

    }

    m_audioThread = std::jthread([this](std::stop_token stopToken)
    {
        this->ProcessAudioThread(stopToken);
    });
}

void AudioManager::Deinitialize()
{
    m_audioThread.request_stop();
    if (m_audioThread.joinable())
    {
        m_audioThread.join();
    }

    m_audioClient->Stop();
    m_renderClient->Release();
    CloseHandle(m_hEvent);
    m_audioClient->Release();
    iplAudioBufferFree(m_context, &m_sourceBuffer);
    iplAudioBufferFree(m_context, &m_attenuatedBuffer);
    iplAudioBufferFree(m_context, &m_binauralBuffer);
    iplHRTFRelease(&m_hrtf);
    iplContextRelease(&m_context);
}

void AudioManager::SetListener(const Math::Matrix& listenerWorldMatrix)
{
    Math::Matrix listener = listenerWorldMatrix;
    listener.OrthoNormalize();
    std::lock_guard lock(m_listenerMutex);
    m_listener = listener;
}

void AudioManager::RenderBlock(float* output)
{
    std::fill(output, output + BlockSize * 2, 0.0f);

    Math::Matrix listener;
    {
        std::lock_guard lock(m_listenerMutex);
        listener = m_listener;
    }
    const Math::Matrix listenerInverse = listener.GetInverse();
    const Math::Vector3 listenerPosition = listener.GetPosition();

    float left[BlockSize];
    float right[BlockSize];

    auto audioSourceComponents = ObjectManager::GetInstance()->GetComponentsOfType(Component::Type::AudioSource);
    for (auto& audioCompWeak : audioSourceComponents)
    {
        auto audioComp = std::dynamic_pointer_cast<AudioSourceComponent>(audioCompWeak.lock());
        if (audioComp == nullptr || !audioComp->IsPlaying())
        {
            continue;
        }
        auto audioSource = audioComp->GetAudioSource();
        if (audioSource == nullptr)
        {
            continue;
        }
        auto& file = audioSource->GetAudioFile();
        const int channels = static_cast<int>(file.samples.size());
        const int numSamples = channels > 0 ? static_cast<int>(file.samples[0].size()) : 0;
        if (numSamples == 0)
        {
            audioComp->FinishPlaying();
            continue;
        }

        const AudioSource::Settings settings = audioComp->GetSettings();

        if (audioComp->ConsumeRestart())
        {
            // A new sound must not start with the filter tail of the previous one
            iplDirectEffectReset(audioComp->dirEffectMono);
            iplBinauralEffectReset(audioComp->biEffect);
        }

        // Read one block with linear resampling from the file rate to the device rate
        // Pitch scales the rate the file is read at (higher and faster)
        const double step = static_cast<double>(file.getSampleRate()) / static_cast<double>(m_sampleRate) * std::clamp(static_cast<double>(settings.Pitch), 0.05, 8.0);
        double position = audioComp->GetPlayPosition();
        bool finished = false;
        for (int i = 0; i < BlockSize; i++)
        {
            if (position >= numSamples)
            {
                if (settings.Looping)
                {
                    position = std::fmod(position, static_cast<double>(numSamples));
                }
                else
                {
                    finished = true;
                    left[i] = right[i] = 0.0f;
                    continue;
                }
            }
            const int index = static_cast<int>(position);
            const float fraction = static_cast<float>(position - index);
            int next = index + 1;
            if (next >= numSamples)
            {
                next = settings.Looping ? 0 : index;
            }
            auto sample = [&](int channel)
            {
                const auto& data = file.samples[channel];
                return data[index] + (data[next] - data[index]) * fraction;
            };
            left[i] = sample(0);
            right[i] = channels > 1 ? sample(1) : left[i];
            position += step;
        }
        audioComp->SetPlayPosition(position);
        if (finished)
        {
            audioComp->FinishPlaying();
        }

        const float volume = settings.Volume;

        if (settings.Localize)
        {
            // Spatial sounds are mono, stereo files are downmixed
            float* mono = m_sourceBuffer.data[0];
            for (int i = 0; i < BlockSize; i++)
            {
                mono[i] = (left[i] + right[i]) * 0.5f;
            }

            const Math::Vector3 sourcePosition = audioComp->GetPlaybackPosition();
            const Math::Vector3 toSource = sourcePosition - listenerPosition;
            const float distance = toSource.Length();

            IPLDirectEffectParams directParams{};
            directParams.flags = IPL_DIRECTEFFECTFLAGS_APPLYDISTANCEATTENUATION;
            if (distance <= settings.MinDistance)
            {
                directParams.distanceAttenuation = 1.0f;
            }
            else if (distance >= settings.MaxDistance)
            {
                directParams.distanceAttenuation = 0.0f;
            }
            else
            {
                const float normalized = (distance - settings.MinDistance) / (settings.MaxDistance - settings.MinDistance);
                directParams.distanceAttenuation = powf(1.0f - normalized, settings.Rolloff);
            }
            iplDirectEffectApply(audioComp->dirEffectMono, &directParams, &m_sourceBuffer, &m_attenuatedBuffer);

            // Direction from the listener to the source in listener space. The engine is left handed (+z forward),
            // steam audio is right handed (-z forward). A zero direction would produce NaNs that break the filter.
            IPLVector3 direction{ 0.0f, 0.0f, -1.0f };
            if (distance > 0.01f)
            {
                Math::Vector3 local = (toSource / distance).TransformNormal(listenerInverse);
                const float length = local.Length();
                if (length > 0.0001f && local.IsFinite())
                {
                    local /= length;
                    direction = IPLVector3{ local.x, local.y, -local.z };
                }
            }

            IPLBinauralEffectParams binauralParams{};
            binauralParams.direction = direction;
            binauralParams.interpolation = IPL_HRTFINTERPOLATION_BILINEAR;
            // Sounds right at the listener are not spatialized, that would sound harsh
            binauralParams.spatialBlend = std::clamp(distance / 1.5f, 0.0f, 1.0f);
            binauralParams.hrtf = m_hrtf;
            binauralParams.peakDelays = nullptr;
            iplBinauralEffectApply(audioComp->biEffect, &binauralParams, &m_attenuatedBuffer, &m_binauralBuffer);

            for (int i = 0; i < BlockSize; i++)
            {
                output[i * 2] += m_binauralBuffer.data[0][i] * volume;
                output[i * 2 + 1] += m_binauralBuffer.data[1][i] * volume;
            }
        }
        else
        {
            for (int i = 0; i < BlockSize; i++)
            {
                output[i * 2] += left[i] * volume;
                output[i * 2 + 1] += right[i] * volume;
            }
        }
    }

    ApplyLimiter(output);
}

void AudioManager::ApplyLimiter(float* output)
{
    // Many overlapping sounds easily sum above full scale, hard clipping that sounds harsh.
    // A peak limiter (fast attack, slow release) keeps the mix in range, a soft clip catches what is left.
    constexpr float masterGain = 0.8f;
    constexpr float threshold = 0.9f;
    const float attack = 1.0f - expf(-1.0f / (0.001f * m_sampleRate));
    const float release = 1.0f - expf(-1.0f / (0.25f * m_sampleRate));
    for (int i = 0; i < BlockSize; i++)
    {
        float& left = output[i * 2];
        float& right = output[i * 2 + 1];
        left *= masterGain;
        right *= masterGain;
        const float level = std::max(std::abs(left), std::abs(right));
        const float coefficient = level > m_limiterEnvelope ? attack : release;
        m_limiterEnvelope += (level - m_limiterEnvelope) * coefficient;
        const float gain = m_limiterEnvelope > threshold ? threshold / m_limiterEnvelope : 1.0f;
        left = SoftClip(left * gain);
        right = SoftClip(right * gain);
    }
}

float AudioManager::SoftClip(float value)
{
    // Linear below the knee, smoothly saturates towards 1.0 above it
    constexpr float knee = 0.8f;
    const float magnitude = std::abs(value);
    if (magnitude <= knee)
    {
        return value;
    }
    const float clipped = knee + (1.0f - knee) * std::tanh((magnitude - knee) / (1.0f - knee));
    return value < 0.0f ? -clipped : clipped;
}

void AudioManager::ProcessAudioThread(std::stop_token stopToken)
{
    HRESULT hr;
    std::vector<float> pending; // rendered stereo frames waiting for the device
    pending.reserve((m_bufferFrameCount + BlockSize) * 2);
    std::vector<float> block(BlockSize * 2);

    // "-audiocapture" records the final stereo mix to AudioCapture.wav next to the executable, useful for debugging
    const bool capture = std::find(IOManager::LaunchArguments.begin(), IOManager::LaunchArguments.end(), "-audiocapture") != IOManager::LaunchArguments.end();
    std::vector<float> captured;

    while (!stopToken.stop_requested()) {
        DWORD waitResult = WaitForSingleObject(m_hEvent, 2000);
        if (waitResult != WAIT_OBJECT_0) {
            continue; // device paused or no data needed, check the stop token again
        }

        UINT32 padding = 0;
        hr = m_audioClient->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            std::cerr << "GetCurrentPadding failed: " << std::hex << hr << "\n";
            break;
        }

        const int framesAvailable = m_bufferFrameCount - static_cast<int>(padding);
        if (framesAvailable <= 0)
            continue;

        while (static_cast<int>(pending.size() / 2) < framesAvailable)
        {
            RenderBlock(block.data());
            pending.insert(pending.end(), block.begin(), block.end());
        }

        hr = m_renderClient->GetBuffer(framesAvailable, &m_pData);
        if (FAILED(hr)) {
            std::cerr << "GetBuffer failed: " << std::hex << hr << "\n";
            break;
        }

        for (int frame = 0; frame < framesAvailable; frame++)
        {
            for (int channel = 0; channel < m_deviceChannels; channel++)
            {
                // Stereo goes to the front left/right speakers, the rest stay silent
                float value = channel < 2 ? pending[frame * 2 + channel] : 0.0f;
                const int index = frame * m_deviceChannels + channel;
                if (m_deviceIsFloat && m_deviceBitsPerSample == 32)
                {
                    reinterpret_cast<float*>(m_pData)[index] = value;
                }
                else if (m_deviceBitsPerSample == 16)
                {
                    reinterpret_cast<int16_t*>(m_pData)[index] = static_cast<int16_t>(value * 32767.0f);
                }
                else if (m_deviceBitsPerSample == 32)
                {
                    reinterpret_cast<int32_t*>(m_pData)[index] = static_cast<int32_t>(value * 2147483647.0f);
                }
            }
        }
        if (capture)
        {
            captured.insert(captured.end(), pending.begin(), pending.begin() + framesAvailable * 2);
        }
        pending.erase(pending.begin(), pending.begin() + framesAvailable * 2);

        hr = m_renderClient->ReleaseBuffer(framesAvailable, 0);
        if (FAILED(hr)) {
            std::cerr << "ReleaseBuffer failed: " << std::hex << hr << "\n";
            break;
        }
    }

    if (capture && !captured.empty())
    {
        std::ofstream file(IOManager::ExecutableDirectory / "AudioCapture.wav", std::ios::binary);
        auto write32 = [&](uint32_t v) { file.write(reinterpret_cast<const char*>(&v), 4); };
        auto write16 = [&](uint16_t v) { file.write(reinterpret_cast<const char*>(&v), 2); };
        const uint32_t dataSize = static_cast<uint32_t>(captured.size() * sizeof(float));
        file.write("RIFF", 4); write32(36 + dataSize); file.write("WAVE", 4);
        file.write("fmt ", 4); write32(16); write16(3); write16(2); // 32 bit float, stereo
        write32(static_cast<uint32_t>(m_sampleRate)); write32(static_cast<uint32_t>(m_sampleRate * 8)); write16(8); write16(32);
        file.write("data", 4); write32(dataSize);
        file.write(reinterpret_cast<const char*>(captured.data()), dataSize);
    }

    std::cout << "Audio stopped.\n";
}
