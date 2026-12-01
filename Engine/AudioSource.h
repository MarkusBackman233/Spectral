#pragma once
#include "AudioFile.h"
#include "LoadableResource.h"


class AudioSource : public Resource
{
public:
	ResourceType GetResourceType() override { return ResourceType::Audio; }

	static ResourceType StaticType() { return ResourceType::Audio; }

	struct Settings
	{
		float MinDistance = 2.0f;
		float MaxDistance = 200.0f;
		float Rolloff = 1.0f;
		float Volume = 1.0f;
		float Pitch = 1.0f;		// playback rate: 2 = an octave up and twice as fast (engine sounds follow the RPM with it)
		bool Looping = false;
		bool PlayOnStart = false;
		bool Mono = true;
		bool Localize = true;

	};


	AudioFile<float>& GetAudioFile();

	bool Load(const std::filesystem::path& file) override;

private:

	AudioFile<float> m_audioFile;
};

