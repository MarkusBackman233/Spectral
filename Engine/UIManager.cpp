#include "UIManager.h"
#include "Script.h"
#include "GuiManager.h"
#include "RenderManager.h"
#include "iRender.h"
#include "Camera.h"
#include "GameObject.h"
#include "ObjectManager.h"
#include "InputManager.h"
#include "StringUtils.h"
#include "src/IMGUI/imgui.h"
#include <cfloat>
#include <sstream>

namespace
{
    using Color = Math::Vector4;

    constexpr float Pi = 3.14159265f;

    const Color White(1.0f, 1.0f, 1.0f, 1.0f);
    const Color Black(0.0f, 0.0f, 0.0f, 1.0f);
    const Color Dim(0.72f, 0.75f, 0.8f, 1.0f);
    const Color Panel(0.04f, 0.05f, 0.07f, 0.72f);
    const Color Good(0.35f, 0.9f, 0.45f, 1.0f);
    const Color Bad(0.95f, 0.28f, 0.22f, 1.0f);

    // Vector4 arithmetic ignores w, colors are combined by hand
    Color Alpha(const Color& color, float alpha)
    {
        return Color(color.x, color.y, color.z, color.w * alpha);
    }

    Color Mix(const Color& a, const Color& b, float t)
    {
        return Color(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
    }

    float Clamp01(float value)
    {
        return std::clamp(value, 0.0f, 1.0f);
    }

    // Frame rate independent exponential smoothing
    float Approach(float current, float target, float speed, float deltaTime)
    {
        return current + (target - current) * (1.0f - std::exp(-speed * deltaTime));
    }

    float EaseOutCubic(float t)
    {
        const float inverse = 1.0f - Clamp01(t);
        return 1.0f - inverse * inverse * inverse;
    }

    float WrapDegrees(float degrees)
    {
        degrees = std::fmod(degrees + 180.0f, 360.0f);
        return degrees < 0.0f ? degrees + 180.0f : degrees - 180.0f;
    }

    std::string FormatNumber(double value)
    {
        char buffer[64];
        if (std::abs(value - std::round(value)) < 0.0001)
        {
            sprintf_s(buffer, "%lld", static_cast<long long>(std::round(value)));
        }
        else
        {
            sprintf_s(buffer, "%.1f", value);
        }
        return buffer;
    }

    std::string FormatTime(double seconds, bool countdown)
    {
        char buffer[32];
        if (countdown && seconds < 10.0)
        {
            sprintf_s(buffer, "%.1f", std::max(seconds, 0.0));
            return buffer;
        }
        const int total = static_cast<int>(countdown ? std::ceil(seconds) : std::floor(seconds));
        sprintf_s(buffer, "%d:%02d", total / 60, total % 60);
        return buffer;
    }

    bool IsObjectUsable(GameObject* object)
    {
        return ObjectManager::GetInstance()->IsAlive(object) && object->IsActive();
    }

    // Optional and loosely typed script arguments, everything after the first argument can usually be left out
    class LuaArgs
    {
    public:
        explicit LuaArgs(const sol::variadic_args& args) : m_args(args) {}

        sol::type Type(size_t index) const
        {
            return index < m_args.size() ? m_args[index].get_type() : sol::type::none;
        }

        double Number(size_t index, double fallback) const
        {
            return Type(index) == sol::type::number ? m_args[index].as<double>() : fallback;
        }

        std::string String(size_t index, const std::string& fallback = std::string()) const
        {
            switch (Type(index))
            {
            case sol::type::string: return m_args[index].as<std::string>();
            case sol::type::number: return FormatNumber(m_args[index].as<double>());
            default: return fallback;
            }
        }

        bool Bool(size_t index, bool fallback) const
        {
            switch (Type(index))
            {
            case sol::type::boolean: return m_args[index].as<bool>();
            case sol::type::number: return m_args[index].as<double>() != 0.0;
            default: return fallback;
            }
        }

        // Accepts a name ("red"), hex ("#ff8800"), a table {r, g, b, a} or a Vector3
        bool GetColor(size_t index, Color& color) const
        {
            const sol::type type = Type(index);
            if (type == sol::type::string)
            {
                return UIManager::ParseColor(m_args[index].as<std::string>(), color);
            }
            if (type == sol::type::table)
            {
                sol::table table = m_args[index].as<sol::table>();
                float values[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
                float largest = 0.0f;
                for (int i = 0; i < 4; i++)
                {
                    // Read as objects, converting a missing field straight to a number raises a lua error without sol safeties
                    sol::object value = table[i + 1];
                    if (value.get_type() != sol::type::number)
                    {
                        value = table[std::string(1, "rgba"[i])];
                    }
                    if (value.get_type() == sol::type::number)
                    {
                        values[i] = value.as<float>();
                        if (i < 3) largest = std::max(largest, values[i]);
                    }
                }
                // Allow 0-255 colors
                const float divisor = largest > 1.0f ? 255.0f : 1.0f;
                color = Color(values[0] / divisor, values[1] / divisor, values[2] / divisor, values[3] > 1.0f ? values[3] / 255.0f : values[3]);
                return true;
            }
            if (type == sol::type::userdata && m_args[index].is<Math::Vector3>())
            {
                const Math::Vector3 vector = m_args[index].as<Math::Vector3>();
                color = Color(vector.x, vector.y, vector.z, 1.0f);
                return true;
            }
            return false;
        }

        Color ColorOr(size_t index, const Color& fallback) const
        {
            Color color = fallback;
            return GetColor(index, color) ? color : fallback;
        }

        GameObject* Object(size_t index) const
        {
            if (Type(index) == sol::type::userdata && m_args[index].is<GameObject*>())
            {
                return m_args[index].as<GameObject*>();
            }
            return nullptr;
        }

        bool Vector(size_t index, Math::Vector3& vector) const
        {
            if (Type(index) == sol::type::userdata && m_args[index].is<Math::Vector3>())
            {
                vector = m_args[index].as<Math::Vector3>();
                return true;
            }
            return false;
        }

        UIManager::Id IdAt(size_t index) const
        {
            return static_cast<UIManager::Id>(Number(index, 0.0));
        }

    private:
        sol::variadic_args m_args;
    };
}

// ---------------------------------------------------------------- State

void UIManager::Reset()
{
    *this = UIManager();
}

UIManager::Element& UIManager::Add(Kind kind)
{
    Element element;
    element.ElementId = m_nextId++;
    element.Type = kind;
    element.Color = m_accent;
    m_elements.push_back(std::move(element));
    return m_elements.back();
}

UIManager::Element* UIManager::Find(Id id)
{
    for (auto& element : m_elements)
    {
        if (element.ElementId == id)
        {
            return &element;
        }
    }
    return nullptr;
}

const UIManager::Element* UIManager::Find(Id id) const
{
    return const_cast<UIManager*>(this)->Find(id);
}

bool UIManager::IsQueued(Kind kind) const
{
    return kind == Kind::Title || kind == Kind::Popup || kind == Kind::Subtitle || kind == Kind::Dialog || kind == Kind::Choice;
}

const UIManager::Element* UIManager::Front(Kind kind) const
{
    for (const auto& element : m_elements)
    {
        if (element.Type == kind)
        {
            return &element;
        }
    }
    return nullptr;
}

bool UIManager::IsFront(const Element& element) const
{
    return Front(element.Type) == &element;
}

bool UIManager::WantsCursor() const
{
    const Element* choice = Front(Kind::Choice);
    return choice != nullptr && !choice->Closing;
}

bool UIManager::IsBlocking() const
{
    return WantsCursor() || IsDialogOpen();
}

bool UIManager::IsDialogOpen() const
{
    const Element* dialog = Front(Kind::Dialog);
    return dialog != nullptr && !dialog->Closing;
}

bool UIManager::ParseColor(const std::string& text, Math::Vector4& color)
{
    const std::string name = StringUtils::StringToLower(text);
    if (!name.empty() && name[0] == '#' && (name.size() == 7 || name.size() == 9))
    {
        unsigned long value = 0;
        try
        {
            value = std::stoul(name.substr(1), nullptr, 16);
        }
        catch (const std::exception&)
        {
            Logger::Error("UI: invalid color {}", text);
            return false;
        }
        const bool hasAlpha = name.size() == 9;
        const unsigned long rgb = hasAlpha ? value >> 8 : value;
        color = Color(((rgb >> 16) & 0xff) / 255.0f, ((rgb >> 8) & 0xff) / 255.0f, (rgb & 0xff) / 255.0f, hasAlpha ? (value & 0xff) / 255.0f : 1.0f);
        return true;
    }

    static const std::unordered_map<std::string, Color> named =
    {
        { "white", White },
        { "black", Black },
        { "gray", Color(0.5f, 0.5f, 0.5f, 1.0f) },
        { "grey", Color(0.5f, 0.5f, 0.5f, 1.0f) },
        { "red", Bad },
        { "green", Good },
        { "blue", Color(0.3f, 0.55f, 1.0f, 1.0f) },
        { "cyan", Color(0.3f, 0.9f, 0.95f, 1.0f) },
        { "yellow", Color(1.0f, 0.9f, 0.25f, 1.0f) },
        { "orange", Color(1.0f, 0.55f, 0.15f, 1.0f) },
        { "gold", Color(1.0f, 0.75f, 0.2f, 1.0f) },
        { "purple", Color(0.65f, 0.4f, 1.0f, 1.0f) },
        { "pink", Color(1.0f, 0.45f, 0.75f, 1.0f) },
    };
    if (name == "accent")
    {
        color = GetInstance()->m_accent;
        return true;
    }
    auto it = named.find(name);
    if (it == named.end())
    {
        Logger::Error("UI: unknown color {}", text);
        return false;
    }
    color = it->second;
    return true;
}

// ---------------------------------------------------------------- Screen effects

void UIManager::Fade(float alpha, float duration, const Math::Vector4* color)
{
    if (color)
    {
        m_fadeColor = *color;
    }
    m_fadeSteps.clear();
    m_fadeFrom = m_fadeAlpha;
    m_fadeTime = 0.0f;
    m_fadeSteps.push_back(FadeStep{ Clamp01(alpha), std::max(duration, 0.0f), 0.0f });
}

void UIManager::FadeOutIn(float duration, float hold, const Math::Vector4& color)
{
    Fade(1.0f, duration, &color);
    m_fadeSteps.push_back(FadeStep{ 0.0f, std::max(duration, 0.0f), std::max(hold, 0.0f) });
}

void UIManager::Flash(const Math::Vector4& color, float duration)
{
    m_flashColor = color;
    m_flashDuration = std::max(duration, 0.01f);
    m_flashTime = 0.0f;
}

void UIManager::SetVignette(float strength, const Math::Vector4& color)
{
    m_vignetteTarget = Clamp01(strength);
    m_vignetteColor = color;
}

void UIManager::Hitmarker(bool kill)
{
    m_hitmarkerTime = 0.0f;
    m_hitmarkerKill = kill;
}

void UIManager::DamageFrom(const Math::Vector3& position)
{
    m_damage.push_back(Damage{ position, 0.0f });
}

// ---------------------------------------------------------------- Messages

void UIManager::Title(const std::string& text, const std::string& subtitle, float duration)
{
    Element& element = Add(Kind::Title);
    element.Text = text;
    element.Label = subtitle;
    element.Life = duration;
}

void UIManager::Popup(const std::string& text, const Math::Vector4& color, float duration)
{
    Element& element = Add(Kind::Popup);
    element.Text = text;
    element.Color = color;
    element.Life = duration;
}

void UIManager::Notify(const std::string& text, const Math::Vector4& color, float duration)
{
    // Keep the stack short, the oldest toasts make room
    int open = 0;
    for (auto it = m_elements.rbegin(); it != m_elements.rend(); ++it)
    {
        if (it->Type == Kind::Notify && !it->Closing && ++open >= 5)
        {
            it->Closing = true;
        }
    }
    Element& element = Add(Kind::Notify);
    element.Text = text;
    element.Color = color;
    element.Life = duration;
}

void UIManager::Subtitle(const std::string& text, const std::string& speaker, float duration)
{
    Element& element = Add(Kind::Subtitle);
    element.Text = text;
    element.Label = speaker;
    element.Life = duration > 0.0f ? duration : 1.5f + 0.055f * static_cast<float>(text.size());
}

UIManager::Id UIManager::Dialog(const std::string& text, const std::string& speaker)
{
    Element& element = Add(Kind::Dialog);
    element.Text = text;
    element.Label = speaker;
    return element.ElementId;
}

UIManager::Id UIManager::Choice(const std::string& title, const std::vector<std::string>& options)
{
    Element& element = Add(Kind::Choice);
    element.Text = title;
    element.Options = options.empty() ? std::vector<std::string>{ "OK" } : options;
    return element.ElementId;
}

int UIManager::GetChoice(Id id) const
{
    auto it = m_choiceResults.find(id);
    return it != m_choiceResults.end() ? it->second : 0;
}

void UIManager::FloatingText(const std::string& text, const Math::Vector3& position, const Math::Vector4& color)
{
    Element& element = Add(Kind::FloatingText);
    element.Text = text;
    element.Position = position;
    element.Color = color;
    element.Life = 1.2f;
    element.Appear = 1.0f;
}

void UIManager::Prompt(const std::string& text, const std::string& key)
{
    m_prompts.emplace_back(text, key);
}

void UIManager::Progress(float value, const std::string& text)
{
    m_progress = Clamp01(value);
    m_progressText = text;
}

void UIManager::Text(const std::string& text, const std::string& anchor, float scale, const Math::Vector4& color)
{
    m_texts.push_back(ImmediateText{ text, StringUtils::StringToLower(anchor), scale, color });
}

// ---------------------------------------------------------------- HUD elements

UIManager::Id UIManager::Counter(const std::string& label, double value)
{
    Element& element = Add(Kind::Counter);
    element.Label = label;
    element.Value = value;
    element.Shown = static_cast<float>(value);
    return element.ElementId;
}

UIManager::Id UIManager::Bar(const std::string& label, double max, const Math::Vector4* color)
{
    Element& element = Add(Kind::Bar);
    element.Label = label;
    element.Max = max > 0.0 ? max : 100.0;
    element.Value = element.Max;
    element.Shown = element.Trail = static_cast<float>(element.Max);
    element.HasColor = true;
    if (color)
    {
        element.Color = *color;
    }
    else
    {
        // Guess a fitting color from the label
        const std::string name = StringUtils::StringToLower(label);
        auto has = [&name](const char* word) { return name.find(word) != std::string::npos; };
        if (has("health") || has("hp") || has("life")) element.Color = Color(0.3f, 0.85f, 0.4f, 1.0f);
        else if (has("stamina") || has("energy") || has("sprint")) element.Color = Color(0.95f, 0.8f, 0.25f, 1.0f);
        else if (has("shield") || has("armor") || has("armour")) element.Color = Color(0.3f, 0.6f, 1.0f, 1.0f);
        else if (has("mana") || has("magic")) element.Color = Color(0.45f, 0.4f, 1.0f, 1.0f);
        else if (has("oxygen") || has("air")) element.Color = Color(0.4f, 0.85f, 0.95f, 1.0f);
        else element.Color = m_accent;
    }
    return element.ElementId;
}

UIManager::Id UIManager::Timer(double seconds, const std::string& label)
{
    Element& element = Add(Kind::Timer);
    element.Label = label;
    element.Value = std::max(seconds, 0.0);
    element.Countdown = seconds > 0.0;
    return element.ElementId;
}

UIManager::Id UIManager::Objective(const std::string& text)
{
    Element& element = Add(Kind::Objective);
    element.Text = text;
    return element.ElementId;
}

void UIManager::CompleteObjective(Id id)
{
    Element* element = Find(id);
    if (element && element->Type == Kind::Objective && !element->Done)
    {
        element->Done = true;
        element->Pulse = 1.0f;
        element->Life = element->Age + 2.5f;
    }
}

UIManager::Id UIManager::Waypoint(GameObject* object, const Math::Vector3& position, const std::string& label, const Math::Vector4* color)
{
    Element& element = Add(Kind::Waypoint);
    element.Object = object;
    element.Position = position;
    element.Height = object ? 0.8f : 0.0f;
    element.Label = label;
    element.HasColor = color != nullptr;
    if (color)
    {
        element.Color = *color;
    }
    return element.ElementId;
}

UIManager::Id UIManager::WorldBar(GameObject* object, double max, float height)
{
    Element& element = Add(Kind::WorldBar);
    element.Object = object;
    element.Height = height;
    element.Max = max > 0.0 ? max : 100.0;
    element.Value = element.Max;
    element.Shown = element.Trail = static_cast<float>(element.Max);
    return element.ElementId;
}

void UIManager::SetValue(Id id, double value)
{
    Element* element = Find(id);
    if (!element)
    {
        return;
    }
    if (element->Type == Kind::Bar || element->Type == Kind::WorldBar)
    {
        value = std::clamp(value, 0.0, element->Max);
    }
    if (value != element->Value)
    {
        element->Pulse = 1.0f;
        element->ChangeAge = 0.0f;
    }
    element->Value = value;
}

double UIManager::AddValue(Id id, double delta)
{
    SetValue(id, GetValue(id) + delta);
    return GetValue(id);
}

double UIManager::GetValue(Id id) const
{
    const Element* element = Find(id);
    return element ? element->Value : 0.0;
}

void UIManager::SetMax(Id id, double max)
{
    if (Element* element = Find(id))
    {
        element->Max = std::max(max, 0.0);
        if (element->Type == Kind::Bar || element->Type == Kind::WorldBar)
        {
            element->Value = std::min(element->Value, element->Max);
        }
    }
}

void UIManager::SetText(Id id, const std::string& text)
{
    if (Element* element = Find(id))
    {
        // Widgets show a label, objectives and messages show a text
        const bool usesLabel = element->Type == Kind::Counter || element->Type == Kind::Bar || element->Type == Kind::Timer || element->Type == Kind::Waypoint;
        (usesLabel ? element->Label : element->Text) = text;
        element->Pulse = 1.0f;
    }
}

void UIManager::SetColor(Id id, const Math::Vector4& color)
{
    if (Element* element = Find(id))
    {
        element->Color = color;
        element->HasColor = true;
    }
}

void UIManager::Remove(Id id)
{
    if (Element* element = Find(id))
    {
        element->Closing = true;
    }
}

bool UIManager::Exists(Id id) const
{
    const Element* element = Find(id);
    return element != nullptr && !element->Closing;
}

void UIManager::Clear()
{
    for (auto& element : m_elements)
    {
        element.Closing = true;
    }
    m_damage.clear();
}

// ---------------------------------------------------------------- Update

void UIManager::Update(float deltaTime)
{
    m_deltaTime = deltaTime;
    m_time += deltaTime;

    // Fades are a queue of steps so fade out, hold and fade in can be requested at once
    if (!m_fadeSteps.empty())
    {
        FadeStep& step = m_fadeSteps.front();
        if (step.Delay > 0.0f)
        {
            step.Delay -= deltaTime;
        }
        else
        {
            m_fadeTime += deltaTime;
            const float t = step.Duration > 0.0f ? Clamp01(m_fadeTime / step.Duration) : 1.0f;
            m_fadeAlpha = m_fadeFrom + (step.Target - m_fadeFrom) * t * t * (3.0f - 2.0f * t);
            if (t >= 1.0f)
            {
                m_fadeAlpha = m_fadeFrom = step.Target;
                m_fadeTime = 0.0f;
                m_fadeSteps.pop_front();
            }
        }
    }

    m_flashTime += deltaTime;
    m_hitmarkerTime += deltaTime;
    m_vignette = Approach(m_vignette, m_vignetteTarget, 6.0f, deltaTime);
    m_letterbox = Approach(m_letterbox, m_letterboxEnabled ? 1.0f : 0.0f, 5.0f, deltaTime);
    m_hudAlpha = Approach(m_hudAlpha, (m_hudVisible && !m_letterboxEnabled) ? 1.0f : 0.0f, 8.0f, deltaTime);
    for (auto& damage : m_damage)
    {
        damage.Age += deltaTime;
    }
    std::erase_if(m_damage, [](const Damage& damage) { return damage.Age > 1.4f; });

    UpdateInput();
    UpdateElements(deltaTime);

    m_gui = RenderManager::GetInstance()->GetGuiManager();
    // In the main window's pixels like every GUI command, ImGui positions can be desktop coordinates (editor OS windows)
    const ImVec2 windowPosition = ImGui::GetMainViewport()->Pos;
    m_origin = Render::GetViewportPosition() - Math::Vector2(windowPosition.x, windowPosition.y);
    m_size = Render::GetViewportSizef();
    if (m_size.x > 1.0f && m_size.y > 1.0f)
    {
        m_scale = std::clamp(m_size.y / 1080.0f, 0.7f, 2.0f);
        const float margin = 28.0f * m_scale;
        const float bar = m_size.y * 0.11f * EaseOutCubic(m_letterbox);
        float top = bar;
#ifdef EDITOR
        // The editor menu bar overlays a fullscreen game viewport
        if (m_origin.y < 1.0f)
        {
            top += ImGui::GetFrameHeight();
        }
#endif

        float topLeft = margin + top;
        float topRight = margin + top;
        float topCenter = margin * 0.6f + top;
        float bottomLeft = m_size.y - margin - bar;
        float bottomRight = m_size.y - margin - bar;
        float center = m_size.y * 0.5f + 56.0f * m_scale;

        DrawWorld();
        DrawCrosshair();
        DrawCompass(topCenter);
        DrawTimers(topCenter);
        DrawObjectives(topLeft);
        DrawCounters(topRight);
        DrawBars(bottomLeft);
        DrawNotifications(bottomRight);
        DrawCenter(center);
        DrawImmediateTexts(topLeft, topRight, topCenter, bottomLeft, bottomRight, m_size.y - margin * 4.0f - bar, center);
        DrawScreenEffects();
        DrawMessages();
    }

    m_prompts.clear();
    m_texts.clear();
    m_progress = -1.0f;
}

void UIManager::UpdateElements(float deltaTime)
{
    for (auto& element : m_elements)
    {
        // Queued messages wait until the ones before them are gone
        if (IsQueued(element.Type) && !IsFront(element))
        {
            continue;
        }

        element.Age += deltaTime;
        element.ChangeAge += deltaTime;
        element.Pulse = std::max(0.0f, element.Pulse - deltaTime * 2.5f);

        if (element.Object && !ObjectManager::GetInstance()->IsAlive(element.Object))
        {
            element.Object = nullptr;
            element.Closing = true;
            element.Appear = 0.0f;
        }
        if (element.Life > 0.0f && element.Age >= element.Life)
        {
            element.Closing = true;
        }

        const float rate = element.Type == Kind::Title ? 1.6f : 6.0f;
        element.Appear = Clamp01(element.Appear + (element.Closing ? -deltaTime : deltaTime) * rate);

        if (element.Type == Kind::Timer)
        {
            const double before = element.Value;
            element.Value = element.Countdown ? std::max(0.0, element.Value - deltaTime) : element.Value + deltaTime;
            if (element.Countdown && element.Value < 10.0 && std::ceil(before) != std::ceil(element.Value))
            {
                element.Pulse = 1.0f;
            }
        }
        if (element.Type == Kind::Dialog)
        {
            element.Typed += deltaTime * 45.0f;
        }
        if (element.Type == Kind::WorldBar)
        {
            // Y doubles as visibility, the bar shows while damaged or recently changed
            const bool visible = element.Value < element.Max || element.ChangeAge < 2.5f;
            element.Y = Approach(element.Y, visible ? 1.0f : 0.0f, 8.0f, deltaTime);
        }

        const float value = static_cast<float>(element.Value);
        element.Shown = std::abs(element.Shown - value) < 0.01f ? value : Approach(element.Shown, value, 12.0f, deltaTime);
        // The trail shows recent damage on bars, it waits a moment before catching up
        if (element.Shown >= element.Trail)
        {
            element.Trail = element.Shown;
        }
        else if (element.ChangeAge > 0.45f)
        {
            element.Trail = Approach(element.Trail, element.Shown, 5.0f, deltaTime);
        }
    }

    std::erase_if(m_elements, [](const Element& element) { return element.Closing && element.Appear <= 0.0f; });
}

void UIManager::Pick(Element& element, int option)
{
    m_choiceResults[element.ElementId] = option;
    element.Closing = true;
}

void UIManager::UpdateInput()
{
    InputManager* input = InputManager::GetInstance();
    const bool confirm = input->GetKeyPressed("enter") || input->GetKeyPressed("space") || input->GetKeyPressed("E");

    // Menus are modal, ignore input the first moments so the key that opened it does not answer it
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Choice || !IsFront(element))
        {
            continue;
        }
        if (element.Closing || element.Age < 0.2f)
        {
            return;
        }
        const int count = static_cast<int>(element.Options.size());
        if (input->GetKeyPressed("up") || input->GetKeyPressed("W"))
        {
            element.Selected = (element.Selected + count - 1) % count;
        }
        if (input->GetKeyPressed("down") || input->GetKeyPressed("S"))
        {
            element.Selected = (element.Selected + 1) % count;
        }
        for (int i = 0; i < std::min(count, 9); i++)
        {
            if (input->GetKeyPressed(std::string(1, static_cast<char>('1' + i))))
            {
                Pick(element, i + 1);
                return;
            }
        }
        if (confirm)
        {
            Pick(element, element.Selected + 1);
        }
        return;
    }

    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Dialog || !IsFront(element))
        {
            continue;
        }
        if (!element.Closing && element.Age > 0.2f && (confirm || input->GetKeyPressed("mouse1")))
        {
            // First press finishes the typewriter, the next one closes
            if (element.Typed < static_cast<float>(element.Text.size()))
            {
                element.Typed = static_cast<float>(element.Text.size());
            }
            else
            {
                element.Closing = true;
            }
        }
        return;
    }
}

// ---------------------------------------------------------------- Drawing helpers

void UIManager::DrawString(const std::string& text, float x, float y, float scale, const Math::Vector4& color)
{
    if (color.w > 0.003f && !text.empty())
    {
        m_gui->Text(text, P(x, y), color, scale * m_scale);
    }
}

void UIManager::DrawStringCentered(const std::string& text, float centerX, float y, float scale, const Math::Vector4& color)
{
    DrawString(text, centerX - Measure(text, scale).x * 0.5f, y, scale, color);
}

void UIManager::DrawRect(float x, float y, float w, float h, const Math::Vector4& color, float rounding)
{
    if (color.w > 0.003f)
    {
        m_gui->Rect(P(x, y), Math::Vector2(w, h), color, rounding * m_scale);
    }
}

void UIManager::DrawRectOutline(float x, float y, float w, float h, const Math::Vector4& color, float thickness, float rounding)
{
    if (color.w > 0.003f)
    {
        m_gui->RectOutline(P(x, y), Math::Vector2(w, h), color, thickness * m_scale, rounding * m_scale);
    }
}

Math::Vector2 UIManager::Measure(const std::string& text, float scale) const
{
    return m_gui->GetTextSize(text, scale * m_scale);
}

std::vector<std::string> UIManager::Wrap(const std::string& text, float scale, float maxWidth) const
{
    std::vector<std::string> lines;
    std::string paragraph;
    std::istringstream paragraphs(text);
    while (std::getline(paragraphs, paragraph))
    {
        std::istringstream words(paragraph);
        std::string word;
        std::string line;
        while (words >> word)
        {
            const std::string candidate = line.empty() ? word : line + " " + word;
            if (!line.empty() && Measure(candidate, scale).x > maxWidth)
            {
                lines.push_back(line);
                line = word;
            }
            else
            {
                line = candidate;
            }
        }
        lines.push_back(line);
    }
    return lines;
}

float UIManager::Place(Element& element, float target)
{
    if (!element.Placed)
    {
        element.Placed = true;
        element.Y = target;
    }
    else
    {
        element.Y = Approach(element.Y, target, 14.0f, m_deltaTime);
    }
    return element.Y;
}

bool UIManager::Project(const Math::Vector3& position, Math::Vector2& screen) const
{
    const Math::Matrix viewProjection = Render::GetViewMatrix() * Render::GetProjectionMatrix();
    const float in[4] = { position.x, position.y, position.z, 1.0f };
    float clip[4]{};
    for (int column = 0; column < 4; column++)
    {
        for (int row = 0; row < 4; row++)
        {
            clip[column] += in[row] * viewProjection.data[row][column];
        }
    }
    if (clip[3] <= 0.01f)
    {
        return false;
    }
    screen = Math::Vector2((clip[0] / clip[3] * 0.5f + 0.5f) * m_size.x, (0.5f - clip[1] / clip[3] * 0.5f) * m_size.y);
    return true;
}

Math::Vector3 UIManager::GetTargetPosition(const Element& element) const
{
    const Math::Vector3 base = element.Object ? Math::Vector3(element.Object->GetPosition()) : element.Position;
    return base + Math::Vector3(0.0f, element.Height, 0.0f);
}

// ---------------------------------------------------------------- Drawing

void UIManager::DrawWorld()
{
    const float s = m_scale;
    const Math::Matrix& camera = Render::GetCamera()->GetWorldMatrix();
    const Math::Vector3 cameraPosition = camera.GetPosition();

    for (auto& element : m_elements)
    {
        if (element.Object && !IsObjectUsable(element.Object))
        {
            continue;
        }
        const float alpha = HudAlpha() * element.Appear;
        if (alpha <= 0.003f)
        {
            continue;
        }

        switch (element.Type)
        {
        case Kind::Waypoint:
        {
            const Math::Vector3 position = GetTargetPosition(element);
            const float distance = (position - cameraPosition).Length();
            const Color color = element.HasColor ? element.Color : m_accent;
            char distanceText[32];
            sprintf_s(distanceText, "%dm", static_cast<int>(distance));

            const float edge = 48.0f * s;
            Math::Vector2 point;
            const bool onScreen = Project(position, point) && point.x > edge && point.x < m_size.x - edge && point.y > edge && point.y < m_size.y - edge;
            if (onScreen)
            {
                const float a = alpha * std::clamp((distance - 1.5f) / 4.0f, 0.3f, 1.0f);
                const float r = 8.0f * s;
                const float y = point.y + std::sin(m_time * 3.0f) * 2.0f * s;
                const float o = r + 2.0f * s;
                m_gui->Triangle(P(point.x, y - o), P(point.x + o, y), P(point.x - o, y), Alpha(Black, 0.6f * a));
                m_gui->Triangle(P(point.x - o, y), P(point.x + o, y), P(point.x, y + o), Alpha(Black, 0.6f * a));
                m_gui->Triangle(P(point.x, y - r), P(point.x + r, y), P(point.x - r, y), Alpha(color, a));
                m_gui->Triangle(P(point.x - r, y), P(point.x + r, y), P(point.x, y + r), Alpha(color, a));
                if (!element.Label.empty())
                {
                    DrawStringCentered(element.Label, point.x, y - r - 24.0f * s, 0.9f, Alpha(White, a));
                }
                DrawStringCentered(distanceText, point.x, y + r + 4.0f * s, 0.75f, Alpha(Dim, a));
            }
            else
            {
                // Off screen, point an arrow from the screen edge towards it
                const Math::Vector3 toTarget = position - cameraPosition;
                float dx = toTarget.Dot(-camera.GetLeft());
                float dy = -toTarget.Dot(camera.GetUp());
                const float length = std::sqrt(dx * dx + dy * dy);
                if (length < 0.0001f)
                {
                    dx = 0.0f;
                    dy = 1.0f;
                }
                else
                {
                    dx /= length;
                    dy /= length;
                }
                const float halfWidth = m_size.x * 0.5f - edge;
                const float halfHeight = m_size.y * 0.5f - edge;
                const float t = std::min(std::abs(dx) > 0.0001f ? halfWidth / std::abs(dx) : FLT_MAX, std::abs(dy) > 0.0001f ? halfHeight / std::abs(dy) : FLT_MAX);
                const float cx = m_size.x * 0.5f + dx * t;
                const float cy = m_size.y * 0.5f + dy * t;
                const float px = -dy;
                const float py = dx;
                m_gui->Triangle(P(cx + dx * 14.0f * s, cy + dy * 14.0f * s), P(cx - dx * 6.0f * s + px * 10.0f * s, cy - dy * 6.0f * s + py * 10.0f * s),
                    P(cx - dx * 6.0f * s - px * 10.0f * s, cy - dy * 6.0f * s - py * 10.0f * s), Alpha(color, alpha));
                const std::string text = element.Label.empty() ? std::string(distanceText) : element.Label + " " + distanceText;
                const Math::Vector2 size = Measure(text, 0.75f);
                const float tx = std::clamp(cx - dx * 30.0f * s, size.x * 0.5f + 4.0f * s, m_size.x - size.x * 0.5f - 4.0f * s);
                DrawStringCentered(text, tx, cy - dy * 30.0f * s - size.y * 0.5f, 0.75f, Alpha(White, alpha));
            }
            break;
        }
        case Kind::WorldBar:
        {
            const Math::Vector3 position = GetTargetPosition(element);
            const float distance = (position - cameraPosition).Length();
            const float a = alpha * element.Y * (1.0f - Clamp01((distance - 30.0f) / 10.0f));
            Math::Vector2 point;
            if (a <= 0.003f || !Project(position, point))
            {
                break;
            }
            const float w = 64.0f * s;
            const float h = 7.0f * s;
            const float x = point.x - w * 0.5f;
            const float fraction = element.Max > 0.0 ? Clamp01(element.Shown / static_cast<float>(element.Max)) : 0.0f;
            const float trail = element.Max > 0.0 ? Clamp01(element.Trail / static_cast<float>(element.Max)) : 0.0f;
            const Color color = element.HasColor ? element.Color : Mix(Bad, Good, fraction);
            DrawRect(x - 1.5f * s, point.y - 1.5f * s, w + 3.0f * s, h + 3.0f * s, Alpha(Black, 0.65f * a), 2.0f);
            DrawRect(x, point.y, w * trail, h, Alpha(White, 0.7f * a), 1.0f);
            DrawRect(x, point.y, w * fraction, h, Alpha(color, a), 1.0f);
            break;
        }
        case Kind::FloatingText:
        {
            const float t = Clamp01(element.Age / element.Life);
            Math::Vector2 point;
            if (Project(element.Position + Math::Vector3(0.0f, 1.2f * EaseOutCubic(t), 0.0f), point))
            {
                const Math::Vector2 size = Measure(element.Text, 1.25f);
                DrawString(element.Text, point.x - size.x * 0.5f, point.y - size.y * 0.5f, 1.25f, Alpha(element.Color, HudAlpha() * (1.0f - t * t * t)));
            }
            break;
        }
        default:
            break;
        }
    }
}

void UIManager::DrawCrosshair()
{
    const float s = m_scale;
    const float a = HudAlpha();
    const float cx = m_size.x * 0.5f;
    const float cy = m_size.y * 0.5f;
    const Color white = Alpha(White, 0.92f * a);
    const Color shadow = Alpha(Black, 0.5f * a);

    switch (m_crosshair)
    {
    case Crosshair::Dot:
        m_gui->Circle(P(cx, cy), 3.5f * s, shadow);
        m_gui->Circle(P(cx, cy), 2.5f * s, white);
        break;
    case Crosshair::Cross:
    {
        const float gap = 5.0f * s;
        const float length = 9.0f * s;
        const float directions[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
        for (const auto& d : directions)
        {
            m_gui->Line(P(cx + d[0] * (gap - 1.0f * s), cy + d[1] * (gap - 1.0f * s)), P(cx + d[0] * (gap + length + 1.0f * s), cy + d[1] * (gap + length + 1.0f * s)), shadow, 4.0f * s);
        }
        for (const auto& d : directions)
        {
            m_gui->Line(P(cx + d[0] * gap, cy + d[1] * gap), P(cx + d[0] * (gap + length), cy + d[1] * (gap + length)), white, 2.0f * s);
        }
        break;
    }
    case Crosshair::Circle:
        m_gui->Circle(P(cx, cy), 11.0f * s, shadow, 3.0f * s);
        m_gui->Circle(P(cx, cy), 11.0f * s, white, 1.5f * s);
        m_gui->Circle(P(cx, cy), 1.8f * s, white);
        break;
    case Crosshair::None:
        break;
    }

    const float hitLife = m_hitmarkerKill ? 0.45f : 0.25f;
    if (m_hitmarkerTime < hitLife)
    {
        const float t = m_hitmarkerTime / hitLife;
        const Color color = Alpha(m_hitmarkerKill ? Bad : White, (1.0f - t * t) * std::max(a, 0.5f));
        const float inner = 7.0f * s;
        const float outer = (m_hitmarkerKill ? 18.0f : 14.0f) * s + t * 3.0f * s;
        for (int i = 0; i < 4; i++)
        {
            const float dx = (i % 2 == 0) ? 0.7071f : -0.7071f;
            const float dy = (i < 2) ? 0.7071f : -0.7071f;
            m_gui->Line(P(cx + dx * inner, cy + dy * inner), P(cx + dx * outer, cy + dy * outer), Alpha(Black, color.w * 0.5f), 4.0f * s);
            m_gui->Line(P(cx + dx * inner, cy + dy * inner), P(cx + dx * outer, cy + dy * outer), color, 2.0f * s);
        }
    }

    if (!m_damage.empty())
    {
        // Arcs around the crosshair pointing towards where the damage came from
        const Math::Matrix& camera = Render::GetCamera()->GetWorldMatrix();
        const float radius = std::min(m_size.x, m_size.y) * 0.16f;
        for (const auto& damage : m_damage)
        {
            const Math::Vector3 direction = damage.From - camera.GetPosition();
            const float angle = -Pi * 0.5f + std::atan2(direction.Dot(-camera.GetLeft()), direction.Dot(camera.GetFront()));
            const float fade = 1.0f - damage.Age / 1.4f;
            m_gui->Arc(P(cx, cy), radius, angle - 0.4f, angle + 0.4f, Alpha(Bad, 0.55f * fade), 9.0f * s);
            m_gui->Arc(P(cx, cy), radius, angle - 0.25f, angle + 0.25f, Alpha(Color(1.0f, 0.5f, 0.4f, 1.0f), 0.9f * fade), 4.0f * s);
        }
    }
}

void UIManager::DrawCompass(float& y)
{
    const float a = HudAlpha();
    if (!m_compassEnabled || a <= 0.01f)
    {
        return;
    }
    const float s = m_scale;
    const float width = std::min(520.0f * s, m_size.x * 0.45f);
    const float height = 30.0f * s;
    const float cx = m_size.x * 0.5f;
    const float halfWidth = width * 0.5f;

    const Math::Matrix& camera = Render::GetCamera()->GetWorldMatrix();
    const Math::Vector3 front = camera.GetFront();
    const float heading = std::atan2(front.x, front.z) * 180.0f / Pi;

    m_gui->RectGradient(P(cx - halfWidth, y), Math::Vector2(halfWidth, height), Alpha(Panel, 0.0f), Alpha(Panel, a), true);
    m_gui->RectGradient(P(cx, y), Math::Vector2(halfWidth, height), Alpha(Panel, a), Alpha(Panel, 0.0f), true);

    static const char* directions[] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
    for (int degrees = 0; degrees < 360; degrees += 15)
    {
        const float delta = WrapDegrees(static_cast<float>(degrees) - heading);
        if (std::abs(delta) > 90.0f)
        {
            continue;
        }
        const float x = cx + delta / 90.0f * halfWidth;
        const float fade = a * (1.0f - std::pow(std::abs(delta) / 90.0f, 3.0f));
        if (degrees % 45 == 0)
        {
            const float scale = degrees % 90 == 0 ? 1.0f : 0.8f;
            const std::string label = directions[degrees / 45];
            DrawStringCentered(label, x, y + (height - Measure(label, scale).y) * 0.5f, scale, Alpha(degrees == 0 ? m_accent : White, fade));
        }
        else
        {
            DrawRect(x - 0.5f * s, y + height * 0.35f, 1.0f * s, height * 0.3f, Alpha(White, 0.5f * fade));
        }
    }

    // Waypoints sit on the compass, clamped to the edge when behind
    for (const auto& element : m_elements)
    {
        if (element.Type != Kind::Waypoint || (element.Object && !IsObjectUsable(element.Object)))
        {
            continue;
        }
        const Math::Vector3 toTarget = GetTargetPosition(element) - camera.GetPosition();
        const float delta = std::clamp(WrapDegrees(std::atan2(toTarget.x, toTarget.z) * 180.0f / Pi - heading), -90.0f, 90.0f);
        const float x = cx + delta / 90.0f * halfWidth;
        const float r = 5.0f * s;
        const float by = y + height - r - 2.0f * s;
        const Color color = Alpha(element.HasColor ? element.Color : m_accent, a * element.Appear);
        m_gui->Triangle(P(x, by - r), P(x + r, by), P(x - r, by), color);
        m_gui->Triangle(P(x - r, by), P(x + r, by), P(x, by + r), color);
    }

    m_gui->Triangle(P(cx - 5.0f * s, y + height + 1.0f * s), P(cx + 5.0f * s, y + height + 1.0f * s), P(cx, y + height - 5.0f * s), Alpha(m_accent, a));
    y += height + 10.0f * s;
}

void UIManager::DrawTimers(float& y)
{
    const float s = m_scale;
    const float cx = m_size.x * 0.5f;
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Timer)
        {
            continue;
        }
        const float a = HudAlpha() * element.Appear;
        Color color = White;
        if (element.Countdown && element.Value < 10.0)
        {
            color = element.Value <= 0.0 ? Alpha(Bad, 0.6f + 0.4f * std::sin(m_time * 8.0f)) : Mix(Mix(White, Bad, 0.6f), White, element.Pulse);
        }
        if (!element.Label.empty())
        {
            DrawStringCentered(element.Label, cx, y, 0.8f, Alpha(Dim, a));
            y += Measure(element.Label, 0.8f).y;
        }
        const std::string text = FormatTime(element.Value, element.Countdown);
        DrawStringCentered(text, cx, y, 2.25f, Alpha(color, a));
        y += (Measure(text, 2.25f).y + 6.0f * s) * (element.Closing ? element.Appear : 1.0f);
    }
}

void UIManager::DrawObjectives(float& y)
{
    const float s = m_scale;
    const float x = 28.0f * s;
    const float rowHeight = 34.0f * s;
    const float box = 14.0f * s;
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Objective)
        {
            continue;
        }
        const float a = HudAlpha() * element.Appear;
        const float slide = (1.0f - EaseOutCubic(element.Appear)) * -30.0f * s;
        std::string text = element.Text;
        if (element.Max > 0.0)
        {
            text += "  " + FormatNumber(std::min(element.Value, element.Max)) + "/" + FormatNumber(element.Max);
        }
        const Math::Vector2 size = Measure(text, 1.0f);
        const float width = 16.0f * s + box + 12.0f * s + size.x + 16.0f * s;
        const float ry = Place(element, y);
        const float rx = x + slide;
        const Color stateColor = element.Done ? Good : m_accent;

        DrawRect(rx, ry, width, rowHeight, Alpha(Panel, a), 4.0f);
        DrawRect(rx, ry, 3.0f * s, rowHeight, Alpha(stateColor, a));
        const float bx = rx + 16.0f * s;
        const float by = ry + (rowHeight - box) * 0.5f;
        if (element.Done)
        {
            DrawRect(bx, by, box, box, Alpha(Good, a), 3.0f);
            m_gui->Line(P(bx + 3.0f * s, by + 7.0f * s), P(bx + 6.0f * s, by + 10.5f * s), Alpha(White, a), 2.0f * s);
            m_gui->Line(P(bx + 6.0f * s, by + 10.5f * s), P(bx + 11.0f * s, by + 3.5f * s), Alpha(White, a), 2.0f * s);
            DrawRectOutline(rx, ry, width, rowHeight, Alpha(Good, element.Pulse * a), 2.0f, 4.0f);
        }
        else
        {
            DrawRectOutline(bx, by, box, box, Alpha(White, 0.8f * a), 1.5f, 3.0f);
            DrawRectOutline(rx, ry, width, rowHeight, Alpha(m_accent, element.Pulse * a), 2.0f, 4.0f);
        }
        DrawString(text, bx + box + 12.0f * s, ry + (rowHeight - size.y) * 0.5f, 1.0f, Alpha(element.Done ? Mix(Good, White, 0.35f) : White, a));
        y += (rowHeight + 6.0f * s) * (element.Closing ? element.Appear : 1.0f);
    }
}

void UIManager::DrawCounters(float& y)
{
    const float s = m_scale;
    const float right = m_size.x - 28.0f * s;
    const float rowHeight = 40.0f * s;
    const float pad = 14.0f * s;
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Counter)
        {
            continue;
        }
        const float a = HudAlpha() * element.Appear;
        const float slide = (1.0f - EaseOutCubic(element.Appear)) * 30.0f * s;
        // Integer counters roll through whole numbers
        const bool whole = std::abs(element.Value - std::round(element.Value)) < 0.0001;
        std::string value = FormatNumber(whole ? std::round(element.Shown) : element.Shown);
        if (element.Max > 0.0)
        {
            value += " / " + FormatNumber(element.Max);
        }
        const Math::Vector2 labelSize = Measure(element.Label, 0.85f);
        const Math::Vector2 valueSize = Measure(value, 1.5f);
        const float width = pad + labelSize.x + (element.Label.empty() ? 0.0f : 12.0f * s) + valueSize.x + pad;
        const float ry = Place(element, y);
        const float rx = right - width + slide;
        const Color color = element.HasColor ? element.Color : m_accent;

        DrawRect(rx, ry, width, rowHeight, Alpha(Panel, a), 5.0f);
        DrawRect(rx, ry, width, rowHeight, Alpha(color, 0.3f * element.Pulse * a), 5.0f);
        DrawString(element.Label, rx + pad, ry + (rowHeight - labelSize.y) * 0.5f, 0.85f, Alpha(Dim, a));
        DrawString(value, rx + width - pad - valueSize.x, ry + (rowHeight - valueSize.y) * 0.5f, 1.5f, Alpha(Mix(White, color, element.Pulse), a));
        y += (rowHeight + 6.0f * s) * (element.Closing ? element.Appear : 1.0f);
    }
}

void UIManager::DrawBars(float& y)
{
    const float s = m_scale;
    const float x = 28.0f * s;
    const float width = 280.0f * s;
    const float barHeight = 10.0f * s;
    const float rowHeight = 42.0f * s;
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Bar)
        {
            continue;
        }
        const float a = HudAlpha() * element.Appear;
        const float ry = Place(element, y - rowHeight);
        const float max = static_cast<float>(std::max(element.Max, 0.0001));
        const float fraction = Clamp01(element.Shown / max);
        const float trail = Clamp01(element.Trail / max);
        Color color = element.Color;
        if (fraction < 0.25f && fraction > 0.0f)
        {
            color = Mix(color, White, 0.3f * (0.5f + 0.5f * std::sin(m_time * 10.0f)));
        }

        const std::string value = FormatNumber(std::round(element.Shown)) + " / " + FormatNumber(element.Max);
        DrawString(element.Label, x, ry, 1.3f, Alpha(Dim, a));
        DrawString(value, x + width - Measure(value, 1.3f).x, ry, 1.3f, Alpha(White, a));
        const float by = ry + rowHeight - barHeight - 8.0f * s;
        DrawRect(x - 2.0f * s, by - 2.0f * s, width + 4.0f * s, barHeight + 4.0f * s, Alpha(Panel, a), 3.0f);
        DrawRect(x, by, width * trail, barHeight, Alpha(White, 0.55f * a), 2.0f);
        DrawRect(x, by, width * fraction, barHeight, Alpha(color, a), 2.0f);
        DrawRect(x, by, width * fraction, barHeight * 0.4f, Alpha(White, 0.15f * a), 2.0f);
        y -= rowHeight * (element.Closing ? element.Appear : 1.0f);
    }
}

void UIManager::DrawNotifications(float& y)
{
    const float s = m_scale;
    const float right = m_size.x - 28.0f * s;
    const float rowHeight = 36.0f * s;
    const float pad = 14.0f * s;
    // Newest at the bottom, older ones are pushed up
    for (auto it = m_elements.rbegin(); it != m_elements.rend(); ++it)
    {
        Element& element = *it;
        if (element.Type != Kind::Notify)
        {
            continue;
        }
        const float a = element.Appear;
        const float slide = (1.0f - EaseOutCubic(element.Appear)) * 80.0f * s;
        const Math::Vector2 size = Measure(element.Text, 1.0f);
        const float width = size.x + pad * 2.0f + 4.0f * s;
        const float ry = Place(element, y - rowHeight);
        const float rx = right - width + slide;
        DrawRect(rx, ry, width, rowHeight, Alpha(Panel, a), 4.0f);
        DrawRect(rx + width - 4.0f * s, ry, 4.0f * s, rowHeight, Alpha(element.Color, a));
        DrawString(element.Text, rx + pad, ry + (rowHeight - size.y) * 0.5f, 1.0f, Alpha(White, a));
        y -= (rowHeight + 6.0f * s) * (element.Closing ? element.Appear : 1.0f);
    }
}

void UIManager::DrawCenter(float& y)
{
    const float s = m_scale;
    const float a = HudAlpha();
    const float cx = m_size.x * 0.5f;

    if (m_progress >= 0.0f)
    {
        const float radius = 26.0f * s;
        m_gui->Circle(P(cx, m_size.y * 0.5f), radius, Alpha(Black, 0.45f * a), 5.0f * s);
        if (m_progress > 0.0f)
        {
            m_gui->Arc(P(cx, m_size.y * 0.5f), radius, -Pi * 0.5f, -Pi * 0.5f + 2.0f * Pi * m_progress, Alpha(m_accent, a), 5.0f * s);
        }
        if (!m_progressText.empty())
        {
            DrawStringCentered(m_progressText, cx, y, 1.0f, Alpha(White, a));
            y += Measure(m_progressText, 1.0f).y + 8.0f * s;
        }
    }

    for (const auto& [text, key] : m_prompts)
    {
        const float height = 28.0f * s;
        const Math::Vector2 textSize = Measure(text, 1.0f);
        if (key.empty())
        {
            DrawRect(cx - textSize.x * 0.5f - 10.0f * s, y, textSize.x + 20.0f * s, height, Alpha(Panel, a), 5.0f);
            DrawStringCentered(text, cx, y + (height - textSize.y) * 0.5f, 1.0f, Alpha(White, a));
        }
        else
        {
            const Math::Vector2 keySize = Measure(key, 1.0f);
            const float keyWidth = std::max(height, keySize.x + 14.0f * s);
            const float total = keyWidth + 10.0f * s + textSize.x;
            const float x = cx - total * 0.5f;
            DrawRect(x, y, keyWidth, height, Alpha(Color(0.95f, 0.95f, 0.95f, 0.92f), a), 5.0f);
            m_gui->Text(key, P(x + (keyWidth - keySize.x) * 0.5f, y + (height - keySize.y) * 0.5f), Alpha(Color(0.08f, 0.08f, 0.1f, 1.0f), a), m_scale);
            DrawString(text, x + keyWidth + 10.0f * s, y + (height - textSize.y) * 0.5f, 1.0f, Alpha(White, a));
        }
        y += height + 8.0f * s;
    }
}

void UIManager::DrawImmediateTexts(float topLeft, float topRight, float topCenter, float bottomLeft, float bottomRight, float bottomCenter, float center)
{
    const float s = m_scale;
    const float margin = 28.0f * s;
    float middleLeft = m_size.y * 0.4f;
    float middleRight = m_size.y * 0.4f;
    for (const auto& text : m_texts)
    {
        const Math::Vector2 size = Measure(text.Text, text.Scale);
        const bool left = text.Anchor.find("left") != std::string::npos;
        const bool right = text.Anchor.find("right") != std::string::npos;
        const bool top = text.Anchor.find("top") != std::string::npos;
        const bool bottom = text.Anchor.find("bottom") != std::string::npos;
        const float x = left ? margin : right ? m_size.x - margin - size.x : (m_size.x - size.x) * 0.5f;

        float& cursor = top ? (left ? topLeft : right ? topRight : topCenter)
            : bottom ? (left ? bottomLeft : right ? bottomRight : bottomCenter)
            : (left ? middleLeft : right ? middleRight : center);
        if (bottom)
        {
            cursor -= size.y + 4.0f * s;
            DrawString(text.Text, x, cursor, text.Scale, text.Color);
        }
        else
        {
            DrawString(text.Text, x, cursor, text.Scale, text.Color);
            cursor += size.y + 4.0f * s;
        }
    }
}

void UIManager::DrawScreenEffects()
{
    const float w = m_size.x;
    const float h = m_size.y;

    if (m_vignette > 0.003f)
    {
        const Color edge = Alpha(m_vignetteColor, m_vignette);
        const Color clear = Alpha(m_vignetteColor, 0.0f);
        const float ew = w * 0.25f;
        const float eh = h * 0.25f;
        m_gui->RectGradient(P(0.0f, 0.0f), Math::Vector2(ew, h), edge, clear, true);
        m_gui->RectGradient(P(w - ew, 0.0f), Math::Vector2(ew, h), clear, edge, true);
        m_gui->RectGradient(P(0.0f, 0.0f), Math::Vector2(w, eh), edge, clear, false);
        m_gui->RectGradient(P(0.0f, h - eh), Math::Vector2(w, eh), clear, edge, false);
    }

    if (m_flashTime < m_flashDuration)
    {
        const float t = 1.0f - m_flashTime / m_flashDuration;
        DrawRect(0.0f, 0.0f, w, h, Alpha(m_flashColor, t * t));
    }

    if (m_fadeAlpha > 0.001f)
    {
        DrawRect(0.0f, 0.0f, w, h, Alpha(m_fadeColor, m_fadeAlpha));
    }

    if (m_letterbox > 0.001f)
    {
        const float bar = h * 0.11f * EaseOutCubic(m_letterbox);
        DrawRect(0.0f, 0.0f, w, bar, Black);
        DrawRect(0.0f, h - bar, w, bar, Black);
    }
}

void UIManager::DrawMessages()
{
    const float s = m_scale;
    const float cx = m_size.x * 0.5f;
    const float bar = m_size.y * 0.11f * EaseOutCubic(m_letterbox);

    for (auto& element : m_elements)
    {
        if (!IsQueued(element.Type) || !IsFront(element))
        {
            continue;
        }
        const float a = EaseOutCubic(element.Appear);
        switch (element.Type)
        {
        case Kind::Title:
        {
            const float y = m_size.y * 0.38f;
            const Math::Vector2 size = Measure(element.Text, 4.0f);
            DrawStringCentered(element.Text, cx, y, 4.0f, Alpha(White, a));
            const float lineWidth = (size.x * 0.7f + 40.0f * s) * a;
            DrawRect(cx - lineWidth * 0.5f, y + size.y + 4.0f * s, lineWidth, 2.0f * s, Alpha(m_accent, a));
            DrawStringCentered(element.Label, cx, y + size.y + 16.0f * s, 1.5f, Alpha(Dim, a));
            break;
        }
        case Kind::Popup:
        {
            const float y = m_size.y * 0.24f + bar - (1.0f - a) * 12.0f * s;
            const Math::Vector2 size = Measure(element.Text, 2.25f);
            const float bandWidth = (size.x + 220.0f * s) * (0.6f + 0.4f * a);
            const float bandHeight = size.y + 28.0f * s;
            const float top = y - 14.0f * s;
            m_gui->RectGradient(P(cx - bandWidth * 0.5f, top), Math::Vector2(bandWidth * 0.5f, bandHeight), Alpha(Panel, 0.0f), Alpha(Panel, a), true);
            m_gui->RectGradient(P(cx, top), Math::Vector2(bandWidth * 0.5f, bandHeight), Alpha(Panel, a), Alpha(Panel, 0.0f), true);
            const float lineWidth = (size.x + 60.0f * s) * a;
            DrawRect(cx - lineWidth * 0.5f, top, lineWidth, 2.0f * s, Alpha(element.Color, a));
            DrawRect(cx - lineWidth * 0.5f, top + bandHeight - 2.0f * s, lineWidth, 2.0f * s, Alpha(element.Color, a));
            DrawStringCentered(element.Text, cx, y, 2.25f, Alpha(Mix(White, element.Color, 0.35f), a));
            break;
        }
        default:
            break;
        }
    }

    // Dialog box at the bottom with subtitles above it
    float bottom = m_size.y - 28.0f * s - bar * 0.3f;
    for (auto& element : m_elements)
    {
        if (element.Type == Kind::Dialog && IsFront(element))
        {
            DrawDialog(element, bottom);
        }
    }
    for (auto& element : m_elements)
    {
        if (element.Type != Kind::Subtitle || !IsFront(element))
        {
            continue;
        }
        const float a = EaseOutCubic(element.Appear);
        const float scale = 1.25f;
        std::vector<std::string> lines = Wrap(element.Text, scale, std::min(m_size.x * 0.7f, 1000.0f * s));
        if (!element.Label.empty())
        {
            lines.insert(lines.begin(), element.Label);
        }
        const float lineHeight = Measure("Ag", scale).y + 6.0f * s;
        float y = bottom - lineHeight * lines.size() - 24.0f * s;
        for (size_t i = 0; i < lines.size(); i++)
        {
            const bool speaker = i == 0 && !element.Label.empty();
            const Math::Vector2 size = Measure(lines[i], speaker ? 1.0f : scale);
            DrawRect(cx - size.x * 0.5f - 8.0f * s, y - 2.0f * s, size.x + 16.0f * s, lineHeight - 2.0f * s, Alpha(Black, 0.5f * a), 3.0f);
            DrawStringCentered(lines[i], cx, y + (lineHeight - 4.0f * s - size.y) * 0.5f, speaker ? 1.0f : scale, Alpha(speaker ? m_accent : White, a));
            y += lineHeight;
        }
    }

    for (auto& element : m_elements)
    {
        if (element.Type == Kind::Choice && IsFront(element))
        {
            DrawChoice(element);
        }
    }
}

void UIManager::DrawDialog(Element& element, float& bottom)
{
    const float s = m_scale;
    const float a = EaseOutCubic(element.Appear);
    const float pad = 22.0f * s;
    const float scale = 1.25f;
    const float width = std::min(m_size.x - 56.0f * s, 900.0f * s);
    const std::vector<std::string> lines = Wrap(element.Text, scale, width - pad * 2.0f);
    const float lineHeight = Measure("Ag", scale).y + 4.0f * s;
    const float height = std::max(110.0f * s, pad * 2.0f + lineHeight * lines.size());
    const float x = (m_size.x - width) * 0.5f;
    const float y = bottom - height + (1.0f - a) * 20.0f * s;

    DrawRect(x, y, width, height, Alpha(Color(0.03f, 0.04f, 0.06f, 0.9f), a), 8.0f);
    DrawRectOutline(x, y, width, height, Alpha(m_accent, 0.45f * a), 1.5f, 8.0f);

    if (!element.Label.empty())
    {
        const Math::Vector2 size = Measure(element.Label, 1.0f);
        DrawRect(x + pad, y - size.y * 0.5f - 6.0f * s, size.x + 20.0f * s, size.y + 12.0f * s, Alpha(m_accent, a), 4.0f);
        m_gui->Text(element.Label, P(x + pad + 10.0f * s, y - size.y * 0.5f), Alpha(Color(0.05f, 0.05f, 0.06f, 1.0f), a), m_scale);
    }

    // Typewriter reveal across the wrapped lines
    size_t remaining = static_cast<size_t>(element.Typed);
    float ty = y + pad;
    for (const auto& line : lines)
    {
        size_t count = std::min(remaining, line.size());
        while (count < line.size() && (static_cast<unsigned char>(line[count]) & 0xC0) == 0x80)
        {
            count++; // never split a utf-8 character
        }
        DrawString(line.substr(0, count), x + pad, ty, scale, Alpha(White, a));
        remaining = remaining > line.size() ? remaining - line.size() - 1 : 0;
        ty += lineHeight;
    }

    if (element.Typed >= static_cast<float>(element.Text.size()))
    {
        const float bob = std::sin(m_time * 6.0f) * 2.0f * s;
        const float tx = x + width - pad;
        const float tyArrow = y + height - pad * 0.8f + bob;
        m_gui->Triangle(P(tx - 7.0f * s, tyArrow - 4.0f * s), P(tx + 7.0f * s, tyArrow - 4.0f * s), P(tx, tyArrow + 4.0f * s), Alpha(m_accent, a));
    }
    bottom = y - 30.0f * s;
}

void UIManager::DrawChoice(Element& element)
{
    const float s = m_scale;
    const float a = EaseOutCubic(element.Appear);
    const float pad = 24.0f * s;
    const float rowHeight = 42.0f * s;
    const float rowGap = 6.0f * s;
    const float titleScale = 1.5f;
    const float optionScale = 1.1f;

    DrawRect(0.0f, 0.0f, m_size.x, m_size.y, Alpha(Black, 0.55f * a));

    float contentWidth = Measure(element.Text, titleScale).x;
    for (const auto& option : element.Options)
    {
        contentWidth = std::max(contentWidth, Measure(option, optionScale).x + 50.0f * s);
    }
    const float titleHeight = element.Text.empty() ? 0.0f : Measure(element.Text, titleScale).y + 16.0f * s;
    const float count = static_cast<float>(element.Options.size());
    const float width = std::max(360.0f * s, contentWidth + pad * 2.0f + 20.0f * s);
    const float height = pad * 2.0f + titleHeight + count * rowHeight + (count - 1.0f) * rowGap;
    const float x = (m_size.x - width) * 0.5f;
    const float y = (m_size.y - height) * 0.5f + (1.0f - a) * 20.0f * s;

    DrawRect(x, y, width, height, Alpha(Color(0.05f, 0.06f, 0.08f, 0.96f), a), 10.0f);
    DrawRect(x + 10.0f * s, y, width - 20.0f * s, 3.0f * s, Alpha(m_accent, a));
    DrawStringCentered(element.Text, m_size.x * 0.5f, y + pad, titleScale, Alpha(White, a));

    const ImGuiIO& io = ImGui::GetIO();
    const bool mouseValid = ImGui::IsMousePosValid(&io.MousePos);
    const ImVec2 windowPosition = ImGui::GetMainViewport()->Pos;
    const Math::Vector2 mouse(io.MousePos.x - windowPosition.x - m_origin.x, io.MousePos.y - windowPosition.y - m_origin.y);
    const bool mouseMoved = mouseValid && (std::abs(mouse.x - m_lastMouse.x) + std::abs(mouse.y - m_lastMouse.y)) > 0.5f;
    const bool clicked = InputManager::GetInstance()->GetKeyPressed("mouse1");

    float ry = y + pad + titleHeight;
    const float rx = x + pad * 0.6f;
    const float rw = width - pad * 1.2f;
    for (int i = 0; i < static_cast<int>(element.Options.size()); i++)
    {
        const bool hovered = mouseValid && mouse.x >= rx && mouse.x <= rx + rw && mouse.y >= ry && mouse.y <= ry + rowHeight;
        if (hovered && mouseMoved && !element.Closing)
        {
            element.Selected = i;
        }
        const bool selected = i == element.Selected;
        DrawRect(rx, ry, rw, rowHeight, selected ? Alpha(m_accent, 0.22f * a) : Alpha(White, 0.04f * a), 6.0f);
        if (selected)
        {
            DrawRect(rx, ry + 6.0f * s, 4.0f * s, rowHeight - 12.0f * s, Alpha(m_accent, a), 2.0f);
        }
        const std::string number = std::to_string(i + 1);
        const float textY = ry + (rowHeight - Measure(number, optionScale).y) * 0.5f;
        DrawString(number, rx + 16.0f * s, textY, optionScale, Alpha(selected ? m_accent : Dim, a));
        DrawString(element.Options[i], rx + 46.0f * s, textY, optionScale, Alpha(White, a));

        if (hovered && clicked && !element.Closing && element.Age > 0.2f)
        {
            Pick(element, i + 1);
        }
        ry += rowHeight + rowGap;
    }
    if (mouseValid)
    {
        m_lastMouse = mouse;
    }
}

// ---------------------------------------------------------------- Lua

void UIManager::RegisterLuaBindings(sol::state& lua)
{
    sol::table ui = lua.create_named_table("UI");
    auto manager = []() { return UIManager::GetInstance(); };

    // ---- Screen effects
    ui.set_function("FadeOut", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        const Color color = args.ColorOr(1, Black);
        manager()->Fade(1.0f, static_cast<float>(args.Number(0, 1.0)), &color);
    });
    ui.set_function("FadeIn", [manager](sol::variadic_args va) { manager()->Fade(0.0f, static_cast<float>(LuaArgs(va).Number(0, 1.0)), nullptr); });
    ui.set_function("FadeTo", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        Color color;
        const bool hasColor = args.GetColor(2, color);
        manager()->Fade(static_cast<float>(args.Number(0, 1.0)), static_cast<float>(args.Number(1, 1.0)), hasColor ? &color : nullptr);
    });
    ui.set_function("FadeOutIn", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->FadeOutIn(static_cast<float>(args.Number(0, 0.6)), static_cast<float>(args.Number(1, 0.3)), args.ColorOr(2, Black));
    });
    ui.set_function("GetFade", [manager]() { return manager()->GetFade(); });
    ui.set_function("IsFading", [manager]() { return manager()->IsFading(); });
    ui.set_function("Flash", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Flash(args.ColorOr(0, Color(1.0f, 1.0f, 1.0f, 0.8f)), static_cast<float>(args.Number(1, 0.3)));
    });
    ui.set_function("DamageFlash", [manager](sol::variadic_args va)
    {
        manager()->Flash(Color(0.8f, 0.05f, 0.02f, static_cast<float>(std::clamp(LuaArgs(va).Number(0, 0.35), 0.0, 1.0))), 0.35f);
    });
    ui.set_function("Vignette", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->SetVignette(static_cast<float>(args.Number(0, 0.5)), args.ColorOr(1, Black));
    });
    ui.set_function("Letterbox", [manager](sol::variadic_args va) { manager()->SetLetterbox(LuaArgs(va).Bool(0, true)); });
    ui.set_function("Hud", [manager](sol::variadic_args va) { manager()->SetHudVisible(LuaArgs(va).Bool(0, true)); });
    ui.set_function("Crosshair", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        const std::string style = StringUtils::StringToLower(args.String(0, args.Bool(0, true) ? "cross" : "none"));
        manager()->SetCrosshair(style == "dot" ? Crosshair::Dot : style == "circle" ? Crosshair::Circle : style == "cross" ? Crosshair::Cross : Crosshair::None);
    });
    ui.set_function("Hitmarker", [manager](sol::variadic_args va) { manager()->Hitmarker(LuaArgs(va).Bool(0, false)); });
    ui.set_function("DamageFrom", [manager](const Math::Vector3& position) { manager()->DamageFrom(position); });
    ui.set_function("Compass", [manager](sol::variadic_args va) { manager()->SetCompass(LuaArgs(va).Bool(0, true)); });
    ui.set_function("SetAccent", [manager](sol::variadic_args va) { manager()->SetAccent(LuaArgs(va).ColorOr(0, manager()->GetAccent())); });

    // ---- Messages
    ui.set_function("Title", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Title(args.String(0), args.String(1), static_cast<float>(args.Number(2, 3.5)));
    });
    ui.set_function("Popup", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Popup(args.String(0), args.ColorOr(1, manager()->GetAccent()), static_cast<float>(args.Number(2, 2.5)));
    });
    ui.set_function("Notify", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Notify(args.String(0), args.ColorOr(1, manager()->GetAccent()), static_cast<float>(args.Number(2, 4.0)));
    });
    ui.set_function("Subtitle", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Subtitle(args.String(0), args.String(1), static_cast<float>(args.Number(2, 0.0)));
    });
    ui.set_function("Dialog", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        return manager()->Dialog(args.String(0), args.String(1));
    });
    ui.set_function("IsDialogOpen", [manager]() { return manager()->IsDialogOpen(); });
    ui.set_function("IsBlocking", [manager]() { return manager()->IsBlocking(); });
    // Choice("Title", "A", "B") or Choice("Title", {"A", "B"})
    ui.set_function("Choice", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        std::vector<std::string> options;
        if (args.Type(1) == sol::type::table)
        {
            sol::table table = va[1].as<sol::table>();
            for (size_t i = 1; i <= table.size(); i++)
            {
                options.push_back(table[i].get_or(std::string()));
            }
        }
        else
        {
            for (size_t i = 1; i < va.size(); i++)
            {
                options.push_back(args.String(i));
            }
        }
        return manager()->Choice(args.String(0), options);
    });
    ui.set_function("GetChoice", [manager](sol::variadic_args va) { return manager()->GetChoice(LuaArgs(va).IdAt(0)); });
    ui.set_function("FloatingText", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        Math::Vector3 position;
        if (!args.Vector(1, position))
        {
            GameObject* object = args.Object(1);
            if (!object || !ObjectManager::GetInstance()->IsAlive(object))
            {
                Logger::Error("UI.FloatingText needs a Vector3 or GameObject position");
                return;
            }
            position = object->GetPosition();
        }
        manager()->FloatingText(args.String(0), position, args.ColorOr(2, White));
    });

    // ---- Immediate, call every frame
    ui.set_function("Prompt", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Prompt(args.String(0), args.String(1));
    });
    ui.set_function("Progress", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Progress(static_cast<float>(args.Number(0, 0.0)), args.String(1));
    });
    ui.set_function("Text", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        manager()->Text(args.String(0), args.String(1, "center"), static_cast<float>(args.Number(2, 1.0)), args.ColorOr(3, White));
    });

    // ---- Persistent HUD elements
    ui.set_function("Counter", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        return manager()->Counter(args.String(0), args.Number(1, 0.0));
    });
    ui.set_function("Bar", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        Color color;
        const bool hasColor = args.GetColor(2, color);
        return manager()->Bar(args.String(0, "Health"), args.Number(1, 100.0), hasColor ? &color : nullptr);
    });
    ui.set_function("Timer", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        // Timer("Label", seconds) also works
        if (args.Type(0) == sol::type::string)
        {
            return manager()->Timer(args.Number(1, 0.0), args.String(0));
        }
        return manager()->Timer(args.Number(0, 0.0), args.String(1));
    });
    ui.set_function("Objective", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        const Id id = manager()->Objective(args.String(0));
        if (args.Type(1) == sol::type::number)
        {
            manager()->SetMax(id, args.Number(1, 0.0));
        }
        return id;
    });
    ui.set_function("Complete", [manager](sol::variadic_args va) { manager()->CompleteObjective(LuaArgs(va).IdAt(0)); });
    ui.set_function("Waypoint", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        Color color;
        const bool hasColor = args.GetColor(2, color);
        Math::Vector3 position;
        GameObject* object = args.Object(0);
        if (!object && !args.Vector(0, position))
        {
            Logger::Error("UI.Waypoint needs a GameObject or Vector3 target");
            return Id(0);
        }
        return manager()->Waypoint(object, position, args.String(1), hasColor ? &color : nullptr);
    });
    ui.set_function("WorldBar", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        GameObject* object = args.Object(0);
        if (!object)
        {
            Logger::Error("UI.WorldBar needs a GameObject");
            return Id(0);
        }
        return manager()->WorldBar(object, args.Number(1, 100.0), static_cast<float>(args.Number(2, 2.0)));
    });

    // ---- By id
    ui.set_function("Set", [manager](sol::variadic_args va) { LuaArgs args(va); manager()->SetValue(args.IdAt(0), args.Number(1, 0.0)); });
    ui.set_function("Add", [manager](sol::variadic_args va) { LuaArgs args(va); return manager()->AddValue(args.IdAt(0), args.Number(1, 1.0)); });
    ui.set_function("Get", [manager](sol::variadic_args va) { return manager()->GetValue(LuaArgs(va).IdAt(0)); });
    ui.set_function("SetMax", [manager](sol::variadic_args va) { LuaArgs args(va); manager()->SetMax(args.IdAt(0), args.Number(1, 0.0)); });
    ui.set_function("SetText", [manager](sol::variadic_args va) { LuaArgs args(va); manager()->SetText(args.IdAt(0), args.String(1)); });
    ui.set_function("SetColor", [manager](sol::variadic_args va)
    {
        LuaArgs args(va);
        Color color;
        if (args.GetColor(1, color))
        {
            manager()->SetColor(args.IdAt(0), color);
        }
    });
    ui.set_function("Remove", [manager](sol::variadic_args va) { manager()->Remove(LuaArgs(va).IdAt(0)); });
    ui.set_function("Exists", [manager](sol::variadic_args va) { return manager()->Exists(LuaArgs(va).IdAt(0)); });
    ui.set_function("Clear", [manager]() { manager()->Clear(); });
}
