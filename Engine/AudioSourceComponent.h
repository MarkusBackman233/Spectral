#pragma once
#include "pch.h"
#include "Component.h"
#include "AudioSource.h"
#include <phonon.h>
#include <atomic>
#include <mutex>
#include "Vector3.h"


class AudioSourceComponent : public Component
{
public:
	AudioSourceComponent(GameObject* owner);
	AudioSourceComponent(GameObject* owner, AudioSourceComponent* audioComponent);
	~AudioSourceComponent();

	Component::Type GetComponentType() override { return Component::Type::AudioSource; };
	void Update(float deltaTime) override;
	void Render() override;
	void Start() override;
	void Reset() override;
	void OnActiveChanged(bool active) override;

	Json::Object SaveComponent() override;

	void LoadComponent(const rapidjson::Value& object) override;

#ifdef EDITOR
	void ComponentEditor() override;
	// Min and max hearing distance
	void DrawGizmos(bool selected) override;
#endif // EDITOR

	std::shared_ptr<AudioSource> GetAudioSource();
	AudioSource::Settings GetSettings();

	bool IsPlaying() const;

	// Used by the audio thread
	double GetPlayPosition() const { return m_playPosition; }
	void SetPlayPosition(double position) { m_playPosition = position; }
	void FinishPlaying() { m_isPlaying = false; }
	bool ConsumeRestart() { return m_restartRequested.exchange(false); }
	// Position of the source, copied from the owner on the main thread so the audio thread never touches the game object
	Math::Vector3 GetPlaybackPosition();

	void PlayAudio();
	void StopAudio();
	void SetVolume(float volume);
	void SetPitch(float pitch);
	float GetPitch();
	float GetVolume();
	void SetLooping(bool looping);
	void SetLocalize(bool localize);
	void SetDistance(float minDistance, float maxDistance);
	void SetSettings(const AudioSource::Settings& settings);

	void SetAudioSource(std::shared_ptr<AudioSource> audioSource);

	IPLDirectEffect dirEffectMono{};
	IPLBinauralEffect biEffect{};


private:
	void CreateAudioResources();
	void UpdatePlaybackPosition();

	// Shared with the audio thread
	std::atomic<bool> m_isPlaying;
	std::atomic<bool> m_restartRequested;
	std::atomic<double> m_playPosition;
	std::mutex m_stateMutex; // guards m_settings and m_playbackPosition
	Math::Vector3 m_playbackPosition;

	AudioSource::Settings m_settings;
	AudioSource::Settings m_initialSettings;
	std::shared_ptr<AudioSource> m_audioSource;



};

