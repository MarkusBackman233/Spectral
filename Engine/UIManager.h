#pragma once
#include "pch.h"
#include "Vector2.h"
#include "Vector3.h"
#include "Vector4.h"

class GameObject;
class GuiManager;
namespace sol { class state; }

// Game UI for quick prototyping from scripts: fades, popups, counters, waypoints, dialogs...
// Elements are created with as few arguments as possible, the manager takes care of layout,
// stacking and animation. Persistent elements return an id that is used to change or remove them.
class UIManager
{
public:
	using Id = uint32_t;

	enum class Crosshair : uint8_t
	{
		None,
		Dot,
		Cross,
		Circle,
	};

	static UIManager* GetInstance()
	{
		static UIManager instance;
		return &instance;
	}

	// Registers the UI table in a script state
	static void RegisterLuaBindings(sol::state& lua);

	void Reset();
	// Advances animations, handles dialog/menu input and queues the draw commands for this frame
	void Update(float deltaTime);

	// A menu is open and needs the mouse, the script cursor lock is suspended meanwhile
	bool WantsCursor() const;
	// A dialog or menu is open, gameplay scripts should ignore input
	bool IsBlocking() const;

	// ---- Screen effects
	// A null color keeps the current fade color
	void Fade(float alpha, float duration, const Math::Vector4* color);
	void FadeOutIn(float duration, float hold, const Math::Vector4& color);
	float GetFade() const { return m_fadeAlpha; }
	bool IsFading() const { return !m_fadeSteps.empty(); }
	void Flash(const Math::Vector4& color, float duration);
	void SetVignette(float strength, const Math::Vector4& color);
	void SetLetterbox(bool enabled) { m_letterboxEnabled = enabled; }
	void SetHudVisible(bool visible) { m_hudVisible = visible; }
	void SetCrosshair(Crosshair crosshair) { m_crosshair = crosshair; }
	void SetCompass(bool enabled) { m_compassEnabled = enabled; }
	void SetAccent(const Math::Vector4& color) { m_accent = color; }
	void Hitmarker(bool kill);
	void DamageFrom(const Math::Vector3& position);

	// ---- Messages, queued ones are shown one at a time
	void Title(const std::string& text, const std::string& subtitle, float duration);
	void Popup(const std::string& text, const Math::Vector4& color, float duration);
	void Notify(const std::string& text, const Math::Vector4& color, float duration);
	void Subtitle(const std::string& text, const std::string& speaker, float duration);
	Id Dialog(const std::string& text, const std::string& speaker);
	bool IsDialogOpen() const;
	Id Choice(const std::string& title, const std::vector<std::string>& options);
	// 0 while the choice is open, then the 1 based index of the picked option
	int GetChoice(Id id) const;
	void FloatingText(const std::string& text, const Math::Vector3& position, const Math::Vector4& color);

	// ---- Immediate elements, only shown the frame they are called
	void Prompt(const std::string& text, const std::string& key);
	void Progress(float value, const std::string& text);
	void Text(const std::string& text, const std::string& anchor, float scale, const Math::Vector4& color);

	// ---- Persistent HUD elements
	Id Counter(const std::string& label, double value);
	Id Bar(const std::string& label, double max, const Math::Vector4* color);
	Id Timer(double seconds, const std::string& label);
	Id Objective(const std::string& text);
	void CompleteObjective(Id id);
	Id Waypoint(GameObject* object, const Math::Vector3& position, const std::string& label, const Math::Vector4* color);
	Id WorldBar(GameObject* object, double max, float height);

	// ---- Changing elements by id
	void SetValue(Id id, double value);
	double AddValue(Id id, double delta);
	double GetValue(Id id) const;
	void SetMax(Id id, double max);
	void SetText(Id id, const std::string& text);
	void SetColor(Id id, const Math::Vector4& color);
	void Remove(Id id);
	bool Exists(Id id) const;
	void Clear();

	static bool ParseColor(const std::string& text, Math::Vector4& color);
	Math::Vector4 GetAccent() const { return m_accent; }

private:
	UIManager() = default;

	enum class Kind : uint8_t
	{
		Counter,
		Bar,
		Timer,
		Objective,
		Waypoint,
		WorldBar,
		Notify,
		Popup,
		Title,
		Subtitle,
		Dialog,
		Choice,
		FloatingText,
	};

	struct Element
	{
		Id ElementId = 0;
		Kind Type = Kind::Counter;
		std::string Text;
		std::string Label;
		std::vector<std::string> Options;
		double Value = 0.0;
		double Max = 0.0;
		float Shown = 0.0f;      // smoothed value
		float Trail = 0.0f;      // lagging value for bars
		Math::Vector4 Color;
		bool HasColor = false;
		GameObject* Object = nullptr;
		Math::Vector3 Position;
		float Height = 0.0f;
		float Age = 0.0f;
		float Life = 0.0f;       // <= 0 lives until removed
		float Appear = 0.0f;     // 0..1 in/out animation
		float Y = 0.0f;          // smoothed layout position
		float Pulse = 0.0f;      // flashes when the value changes
		float ChangeAge = 100.0f;
		float Typed = 0.0f;      // dialog typewriter
		int Selected = 0;
		bool Placed = false;
		bool Closing = false;
		bool Done = false;
		bool Countdown = false;
	};

	struct FadeStep
	{
		float Target;
		float Duration;
		float Delay;
	};

	struct ImmediateText
	{
		std::string Text;
		std::string Anchor;
		float Scale;
		Math::Vector4 Color;
	};

	struct Damage
	{
		Math::Vector3 From;
		float Age = 0.0f;
	};

	Element& Add(Kind kind);
	Element* Find(Id id);
	const Element* Find(Id id) const;
	bool IsQueued(Kind kind) const;
	bool IsFront(const Element& element) const;
	const Element* Front(Kind kind) const;

	void UpdateElements(float deltaTime);
	void UpdateInput();

	// Drawing, positions are relative to the game viewport
	void DrawWorld();
	void DrawCrosshair();
	void DrawCompass(float& y);
	void DrawObjectives(float& y);
	void DrawCounters(float& y);
	void DrawTimers(float& y);
	void DrawBars(float& y);
	void DrawNotifications(float& y);
	void DrawCenter(float& y);
	void DrawImmediateTexts(float topLeft, float topRight, float topCenter, float bottomLeft, float bottomRight, float bottomCenter, float center);
	void DrawScreenEffects();
	void DrawMessages();
	void DrawDialog(Element& element, float& bottom);
	void DrawChoice(Element& element);

	void DrawString(const std::string& text, float x, float y, float scale, const Math::Vector4& color);
	void DrawStringCentered(const std::string& text, float centerX, float y, float scale, const Math::Vector4& color);
	void DrawRect(float x, float y, float w, float h, const Math::Vector4& color, float rounding = 0.0f);
	void DrawRectOutline(float x, float y, float w, float h, const Math::Vector4& color, float thickness, float rounding = 0.0f);
	Math::Vector2 P(float x, float y) const { return Math::Vector2(m_origin.x + x, m_origin.y + y); }
	// Smoothly moves a stacked element towards its layout slot
	float Place(Element& element, float target);
	void Pick(Element& element, int option);
	Math::Vector2 Measure(const std::string& text, float scale) const;
	std::vector<std::string> Wrap(const std::string& text, float scale, float maxWidth) const;
	// Projects to viewport space, false when the point is behind the camera
	bool Project(const Math::Vector3& position, Math::Vector2& screen) const;
	Math::Vector3 GetTargetPosition(const Element& element) const;
	float HudAlpha() const { return m_hudAlpha; }

	std::vector<Element> m_elements;
	std::unordered_map<Id, int> m_choiceResults;
	Id m_nextId = 1;

	std::deque<FadeStep> m_fadeSteps;
	float m_fadeAlpha = 0.0f;
	float m_fadeFrom = 0.0f;
	float m_fadeTime = 0.0f;
	Math::Vector4 m_fadeColor = Math::Vector4(0.0f, 0.0f, 0.0f, 1.0f);

	Math::Vector4 m_flashColor;
	float m_flashTime = 0.0f;
	float m_flashDuration = 0.0f;

	float m_vignetteTarget = 0.0f;
	float m_vignette = 0.0f;
	Math::Vector4 m_vignetteColor = Math::Vector4(0.0f, 0.0f, 0.0f, 1.0f);

	bool m_letterboxEnabled = false;
	float m_letterbox = 0.0f;
	bool m_hudVisible = true;
	float m_hudAlpha = 1.0f;

	Crosshair m_crosshair = Crosshair::None;
	bool m_compassEnabled = false;
	float m_hitmarkerTime = 100.0f;
	bool m_hitmarkerKill = false;
	std::vector<Damage> m_damage;

	std::vector<std::pair<std::string, std::string>> m_prompts;
	float m_progress = -1.0f;
	std::string m_progressText;
	std::vector<ImmediateText> m_texts;

	Math::Vector4 m_accent = Math::Vector4(1.0f, 0.75f, 0.2f, 1.0f);

	// Frame state
	GuiManager* m_gui = nullptr;
	Math::Vector2 m_origin;
	Math::Vector2 m_size;
	float m_scale = 1.0f;
	float m_time = 0.0f;
	float m_deltaTime = 0.0f;
	Math::Vector2 m_lastMouse;
};
