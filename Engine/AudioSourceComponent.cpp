#include "AudioSourceComponent.h"
#include "Editor.h"
#include "GameObject.h"
#include "PropertyWindowFactory.h"
#include "AudioManager.h"
#include "ResourceManager.h"
#include "iRender.h"

AudioSourceComponent::AudioSourceComponent(GameObject* owner)
	: Component(owner)
	, m_isPlaying(false)
	, m_restartRequested(false)
	, m_playPosition(0.0)
	, m_audioSource(nullptr)
{
	CreateAudioResources();
}


AudioSourceComponent::AudioSourceComponent(GameObject* owner, AudioSourceComponent* audioSourceComponent)
	: Component(owner)
	, m_isPlaying(false)
	, m_restartRequested(false)
	, m_playPosition(0.0)
{
	SetAudioSource(audioSourceComponent->GetAudioSource());
	m_settings = audioSourceComponent->GetSettings();
	m_initialSettings = m_settings;
	CreateAudioResources();
}

AudioSourceComponent::~AudioSourceComponent()
{
	iplDirectEffectRelease(&dirEffectMono);
	iplBinauralEffectRelease(&biEffect);
}

void AudioSourceComponent::Update(float deltaTime)
{
	UpdatePlaybackPosition();
}

void AudioSourceComponent::UpdatePlaybackPosition()
{
	const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
	std::lock_guard lock(m_stateMutex);
	m_playbackPosition = position;
}

Math::Vector3 AudioSourceComponent::GetPlaybackPosition()
{
	std::lock_guard lock(m_stateMutex);
	return m_playbackPosition;
}

void AudioSourceComponent::SetSettings(const AudioSource::Settings& settings)
{
	std::lock_guard lock(m_stateMutex);
	m_settings = settings;
}

void AudioSourceComponent::SetAudioSource(std::shared_ptr<AudioSource> audioSource)
{
	m_audioSource = audioSource;
}

void AudioSourceComponent::CreateAudioResources()
{

	auto audioSettings = AudioManager::GetInstance()->GetAudioSettings();

	// Spatialized sounds are mixed down to mono, so only mono effects are needed
	{
		IPLDirectEffectSettings effectSettings{ 1 };
		iplDirectEffectCreate(AudioManager::GetInstance()->GetContext(), &audioSettings, &effectSettings, &dirEffectMono);
	}
	{
		IPLBinauralEffectSettings effectSettings{};
		effectSettings.hrtf = AudioManager::GetInstance()->GetHRTF();
		iplBinauralEffectCreate(AudioManager::GetInstance()->GetContext(), &audioSettings, &effectSettings, &biEffect);
	}
}

void AudioSourceComponent::Render()
{
}

void AudioSourceComponent::Start()
{
	m_initialSettings = m_settings;
	UpdatePlaybackPosition();
	m_playPosition = 0.0;
	m_restartRequested = true;
	m_isPlaying = m_settings.PlayOnStart && m_audioSource != nullptr;
}

void AudioSourceComponent::Reset()
{
	m_isPlaying = false;
	SetSettings(m_initialSettings);
}

void AudioSourceComponent::OnActiveChanged(bool active)
{
	if (!active)
	{
		StopAudio();
	}
}



Json::Object AudioSourceComponent::SaveComponent()
{
	Json::Object object;
	if (m_audioSource != nullptr)
	{
		object.emplace("AudioSource", m_audioSource->GetFilename());
	}
	else
	{
		object.emplace("AudioSource", "Null");
	}

	object.emplace("MinDistance", m_settings.MinDistance);
	object.emplace("MaxDistance", m_settings.MaxDistance);
	object.emplace("Rolloff", m_settings.Rolloff);
	object.emplace("Volume", m_settings.Volume);
	object.emplace("Pitch", m_settings.Pitch);
	object.emplace("Looping", m_settings.Looping);
	object.emplace("PlayOnStart", m_settings.PlayOnStart);
	object.emplace("Mono", m_settings.Mono);
	object.emplace("Localize", m_settings.Localize);
	return std::move(object);
}

void AudioSourceComponent::LoadComponent(const rapidjson::Value& object)
{
	std::string audioSourceName = object["AudioSource"].GetString();
	if (audioSourceName != "Null")
	{
		SetAudioSource(ResourceManager::GetInstance()->GetResource<AudioSource>(audioSourceName));
	}


	m_settings.MinDistance = object["MinDistance"].GetFloat();
	m_settings.MaxDistance = object["MaxDistance"].GetFloat();
	m_settings.Rolloff = object["Rolloff"].GetFloat();
	m_settings.Volume = object["Volume"].GetFloat();
	m_settings.Looping = object["Looping"].GetBool();
	m_settings.PlayOnStart = object["PlayOnStart"].GetBool();
	if (object.HasMember("Mono"))
	{
		m_settings.Mono = object["Mono"].GetBool();
	}	
	if (object.HasMember("Pitch") && object["Pitch"].IsNumber())
	{
		m_settings.Pitch = std::clamp(object["Pitch"].GetFloat(), 0.05f, 8.0f);
	}
	if (object.HasMember("Localize"))
	{
		m_settings.Localize = object["Localize"].GetBool();
	}
}

std::shared_ptr<AudioSource> AudioSourceComponent::GetAudioSource()
{
	return m_audioSource;
}

AudioSource::Settings AudioSourceComponent::GetSettings()
{
	std::lock_guard lock(m_stateMutex);
	return m_settings;
}

bool AudioSourceComponent::IsPlaying() const
{
	return m_isPlaying;
}

void AudioSourceComponent::PlayAudio()
{
	if (m_audioSource == nullptr)
	{
		return;
	}
	UpdatePlaybackPosition();
	m_isPlaying = false;
	m_playPosition = 0.0;
	m_restartRequested = true;
	m_isPlaying = true;
}

void AudioSourceComponent::StopAudio()
{
	m_isPlaying = false;
	m_playPosition = 0.0;
}

void AudioSourceComponent::SetVolume(float volume)
{
	std::lock_guard lock(m_stateMutex);
	m_settings.Volume = std::clamp(volume, 0.0f, 4.0f);
}

void AudioSourceComponent::SetPitch(float pitch)
{
	std::lock_guard lock(m_stateMutex);
	m_settings.Pitch = std::clamp(pitch, 0.05f, 8.0f);
}

float AudioSourceComponent::GetPitch()
{
	std::lock_guard lock(m_stateMutex);
	return m_settings.Pitch;
}

float AudioSourceComponent::GetVolume()
{
	std::lock_guard lock(m_stateMutex);
	return m_settings.Volume;
}

void AudioSourceComponent::SetLooping(bool looping)
{
	std::lock_guard lock(m_stateMutex);
	m_settings.Looping = looping;
}

void AudioSourceComponent::SetLocalize(bool localize)
{
	std::lock_guard lock(m_stateMutex);
	m_settings.Localize = localize;
}

void AudioSourceComponent::SetDistance(float minDistance, float maxDistance)
{
	std::lock_guard lock(m_stateMutex);
	m_settings.MinDistance = std::max(minDistance, 0.0f);
	m_settings.MaxDistance = std::max(maxDistance, m_settings.MinDistance + 0.01f);
}

#ifdef EDITOR
void AudioSourceComponent::DrawGizmos(bool selected)
{
	if (!selected || !m_settings.Localize)
	{
		return;
	}
	const Math::Vector3 position = m_owner->GetWorldMatrix().GetPosition();
	Render::DrawWireSphere(position, m_settings.MinDistance, Math::Vector4(0.95f, 0.65f, 0.3f, 1.0f));
	Render::DrawWireSphere(position, m_settings.MaxDistance, Math::Vector4(0.95f, 0.65f, 0.3f, 0.4f));
}

void AudioSourceComponent::ComponentEditor()
{
	ImGui::DragFloat("Volume",		&m_settings.Volume,0.01f,0.0f,1.0f);
	ImGui::DragFloat("Pitch",		&m_settings.Pitch, 0.01f, 0.05f, 8.0f);
	ImGui::SetItemTooltip("Playback rate: 2 = an octave up and twice as fast. Scripts change it with SetPitch (engine sounds)");
	ImGui::Checkbox("Mono",			&m_settings.Mono);
	ImGui::Checkbox("Loop",			&m_settings.Looping);
	ImGui::Checkbox("Play On Start",&m_settings.PlayOnStart);
	ImGui::Separator();
	ImGui::Checkbox("Localize",		&m_settings.Localize);
	ImGui::Indent(10.0f);
	ImGui::BeginDisabled(m_settings.Localize == false);
	ImGui::DragFloat("MaxDistance", &m_settings.MaxDistance,1.0f,0.0f,100000.0f);
	ImGui::DragFloat("MinDistance", &m_settings.MinDistance,1.0f,0.0f,100000.0f);
	ImGui::DragFloat("Rolloff",		&m_settings.Rolloff,0.01f,0.1f,2.0f);
	ImGui::EndDisabled();
	ImGui::Unindent(10.0f);
	ImGui::Separator();

	if (ImGui::Button("Select AudioSource##AudioSource"))
	{
		PropertyWindowFactory::SelectAudioSource(this);
	}
	ImGui::Text("Selected Audio Source:");
	if (m_audioSource != nullptr)
	{
		ImGui::Text(m_audioSource->GetFilename().c_str());
	}
	else
	{
		ImGui::Text("Null");
	}
}
#endif