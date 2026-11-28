#include "EffectEditor.h"
#include <algorithm>
#include <cmath>
#include <rapidjson/document.h>
#include "src/IMGUI/imgui.h"
#include "src/IMGUI/imgui_internal.h"
#include "Editor.h"
#include "EffectComponent.h"
#include "Texture.h"
#include "DefaultMaterial.h"
#include "Model.h"
#include "IOManager.h"
#include <filesystem>
#include "Logger.h"

using namespace Fx;

namespace
{
	const char* const AnimateIcon = "\xef\x88\x81"; // ICON_FA_CHART_LINE
	const ImU32 ComponentColors[4] = { IM_COL32(240, 90, 90, 255), IM_COL32(110, 220, 110, 255), IM_COL32(110, 150, 255, 255), IM_COL32(230, 230, 230, 255) };
	const char* const ComponentNames[4] = { "X", "Y", "Z", "W" };
	const char* const ColorNames[4] = { "R", "G", "B", "A" };
	const char* const StageNames[] = { "Emitter", "Spawn", "Initialize", "Update", "Render" };

	float& C(Math::Vector4& v, int i) { return (&v.x)[i]; }
	float C(const Math::Vector4& v, int i) { return (&v.x)[i]; }

	Math::Vector4 FirstValue(const Value& value)
	{
		switch (value.ValueMode)
		{
		case Mode::Curve:
		case Mode::RandomCurve:
			return value.CurveA.Evaluate(0.0f);
		default:
			return value.A;
		}
	}

	// Keeps the value's meaning when its mode changes
	void ChangeMode(Value& value, Mode mode)
	{
		if (value.ValueMode == mode)
		{
			return;
		}
		const Math::Vector4 a = FirstValue(value);
		const Math::Vector4 b = value.ValueMode == Mode::Random ? value.B : value.ValueMode == Mode::RandomCurve ? value.CurveB.Evaluate(0.0f) : a;
		switch (mode)
		{
		case Mode::Constant:
			value.A = a;
			value.B = a;
			break;
		case Mode::Random:
			value.A = a;
			value.B = b;
			break;
		case Mode::Curve:
		case Mode::RandomCurve:
			if (value.CurveA.Keys.empty() || (value.ValueMode != Mode::Curve && value.ValueMode != Mode::RandomCurve))
			{
				value.CurveA.Keys = { Key{ 0.0f, a }, Key{ 1.0f, a } };
			}
			if (mode == Mode::RandomCurve && (value.CurveB.Keys.empty() || value.ValueMode != Mode::RandomCurve))
			{
				value.CurveB = value.CurveA;
				if (value.ValueMode == Mode::Random)
				{
					for (Key& key : value.CurveB.Keys)
					{
						key.Value = b;
					}
				}
			}
			break;
		case Mode::Parameter:
			value.A = a;
			break;
		default:
			break;
		}
		value.ValueMode = mode;
	}

	bool DragComponents(const char* label, Math::Vector4& v, int components, bool isColor, float speed = 0.01f)
	{
		switch (components)
		{
		case 1: return ImGui::DragFloat(label, &v.x, speed, 0.0f, 0.0f, "%.3f");
		case 2: return ImGui::DragFloat2(label, &v.x, speed, 0.0f, 0.0f, "%.3f");
		case 3: return ImGui::DragFloat3(label, &v.x, speed, 0.0f, 0.0f, "%.3f");
		default:
			if (isColor)
			{
				return ImGui::ColorEdit4(label, &v.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaPreviewHalf);
			}
			return ImGui::DragFloat4(label, &v.x, speed, 0.0f, 0.0f, "%.3f");
		}
	}

	// A display color for a linear HDR color: brighter than white keeps its hue
	ImU32 DisplayColor(const Math::Vector4& c, bool withAlpha)
	{
		const float peak = std::max({ c.x, c.y, c.z, 1.0f });
		auto channel = [peak](float v) { return static_cast<int>(std::pow(std::clamp(v / peak, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f + 0.5f); };
		const int a = withAlpha ? static_cast<int>(std::clamp(c.w, 0.0f, 1.0f) * 255.0f + 0.5f) : 255;
		return IM_COL32(channel(c.x), channel(c.y), channel(c.z), a);
	}

	void Checker(ImDrawList* draw, ImVec2 a, ImVec2 b)
	{
		draw->AddRectFilled(a, b, IM_COL32(90, 90, 90, 255));
		const float cell = 6.0f;
		for (float y = a.y; y < b.y; y += cell)
		{
			for (float x = a.x + (static_cast<int>((y - a.y) / cell) % 2) * cell; x < b.x; x += cell * 2.0f)
			{
				draw->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, b.x), std::min(y + cell, b.y)), IM_COL32(140, 140, 140, 255));
			}
		}
	}

	void GradientStrip(ImDrawList* draw, ImVec2 a, ImVec2 b, const Curve& curve, float t0, float t1)
	{
		Checker(draw, a, b);
		const int steps = 64;
		const float width = (b.x - a.x) / steps;
		for (int i = 0; i < steps; i++)
		{
			const float t = t0 + (t1 - t0) * (i + 0.5f) / steps;
			draw->AddRectFilled(ImVec2(a.x + i * width, a.y), ImVec2(a.x + (i + 1) * width + 1.0f, b.y), DisplayColor(curve.Evaluate(t), true));
		}
	}

	// A small picture of a curve value for its row
	void CurvePreview(const Value& value, const ParamInfo& info, ImVec2 size)
	{
		ImDrawList* draw = ImGui::GetWindowDrawList();
		const ImVec2 a = ImGui::GetCursorScreenPos();
		const ImVec2 b(a.x + size.x, a.y + size.y);
		if (info.IsColor)
		{
			GradientStrip(draw, a, ImVec2(b.x, a.y + size.y * (value.ValueMode == Mode::RandomCurve ? 0.5f : 1.0f)), value.CurveA, 0.0f, 1.0f);
			if (value.ValueMode == Mode::RandomCurve)
			{
				GradientStrip(draw, ImVec2(a.x, a.y + size.y * 0.5f), b, value.CurveB, 0.0f, 1.0f);
			}
		}
		else
		{
			draw->AddRectFilled(a, b, IM_COL32(30, 30, 34, 255));
			float low = FLT_MAX, high = -FLT_MAX;
			for (const Curve* curve : { &value.CurveA, &value.CurveB })
			{
				if (curve == &value.CurveB && value.ValueMode != Mode::RandomCurve) continue;
				for (int i = 0; i <= 32; i++)
				{
					const Math::Vector4 v = curve->Evaluate(i / 32.0f);
					for (int c = 0; c < info.Components; c++) { low = std::min(low, C(v, c)); high = std::max(high, C(v, c)); }
				}
			}
			if (high - low < 1e-6f) { low -= 0.5f; high += 0.5f; }
			for (const Curve* curve : { &value.CurveA, &value.CurveB })
			{
				if (curve == &value.CurveB && value.ValueMode != Mode::RandomCurve) continue;
				for (int c = 0; c < info.Components; c++)
				{
					ImVec2 last;
					for (int i = 0; i <= 32; i++)
					{
						const float v = C(curve->Evaluate(i / 32.0f), c);
						const ImVec2 p(a.x + size.x * i / 32.0f, b.y - 2.0f - (size.y - 4.0f) * (v - low) / (high - low));
						if (i > 0) draw->AddLine(last, p, info.Components == 1 ? IM_COL32(230, 200, 90, 255) : ComponentColors[c], 1.5f);
						last = p;
					}
				}
			}
		}
		draw->AddRect(a, b, IM_COL32(80, 80, 90, 255));
		ImGui::Dummy(size);
	}

	float NiceStep(float span, int lines)
	{
		const float raw = span / std::max(lines, 1);
		const float power = std::pow(10.0f, std::floor(std::log10(std::max(raw, 1e-9f))));
		for (float m : { 1.0f, 2.0f, 5.0f, 10.0f })
		{
			if (raw <= m * power) return m * power;
		}
		return 10.0f * power;
	}
}

EffectEditor::EffectEditor(std::shared_ptr<EffectAsset> asset)
	: m_asset(std::move(asset))
{
	Rebase();
}

void EffectEditor::Rebase()
{
	m_stable = m_asset->ToJson().ToString();
	m_changed = false;
}

void EffectEditor::Edited()
{
	m_changed = true;
	m_asset->Changed();
}

void EffectEditor::CommitUndo()
{
	// One undo step per finished edit (a drag is one step)
	if (!m_changed || ImGui::IsAnyItemActive() || m_curve.Dragging != 0)
	{
		return;
	}
	const std::string now = m_asset->ToJson().ToString();
	if (now != m_stable)
	{
		m_undo.push_back(m_stable);
		if (m_undo.size() > 200)
		{
			m_undo.erase(m_undo.begin());
		}
		m_stable = now;
	}
	m_changed = false;
}

void EffectEditor::Undo()
{
	if (m_undo.empty())
	{
		return;
	}
	rapidjson::Document document;
	document.Parse(m_undo.back().c_str());
	m_undo.pop_back();
	if (!document.HasParseError() && document.IsObject())
	{
		m_asset->FromJson(document);
		m_asset->Changed();
	}
	m_stable = m_asset->ToJson().ToString();
	m_changed = false;
}

std::vector<std::string> EffectEditor::ParameterNames() const
{
	std::vector<std::string> names;
	for (const UserParameter& p : m_asset->Parameters)
	{
		names.push_back(p.Name);
	}
	return names;
}

Module* EffectEditor::SelectedModule()
{
	if (m_selection.Emitter < 0 || m_selection.Emitter >= static_cast<int>(m_asset->Emitters.size()))
	{
		return nullptr;
	}
	Emitter& emitter = m_asset->Emitters[m_selection.Emitter];
	switch (m_selection.What)
	{
	case Kind::Properties: return &emitter.Properties;
	case Kind::Module: return m_selection.Index < static_cast<int>(emitter.Modules.size()) ? &emitter.Modules[m_selection.Index] : nullptr;
	case Kind::Renderer: return m_selection.Index < static_cast<int>(emitter.Renderers.size()) ? &emitter.Renderers[m_selection.Index] : nullptr;
	default: return nullptr;
	}
}

// ---------------------------------------------------------------------- layout
bool EffectEditor::Draw(EffectComponent* preview, const std::function<void()>& drawViewport, bool keyboardFocus)
{
	bool save = false;
	const ImGuiIO& io = ImGui::GetIO();
	if (keyboardFocus && !io.WantTextInput && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z))
	{
		Undo();
	}
	if (keyboardFocus && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false))
	{
		save = true;
	}
	DrawToolbar(preview, save);

	const ImGuiTableFlags tableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings;
	if (ImGui::BeginTable("##EffectLayout", 3, tableFlags, ImGui::GetContentRegionAvail()))
	{
		ImGui::TableSetupColumn("Stack", ImGuiTableColumnFlags_WidthFixed, 280.0f);
		ImGui::TableSetupColumn("Viewport", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Details", ImGuiTableColumnFlags_WidthFixed, 420.0f);
		ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetContentRegionAvail().y);

		ImGui::TableSetColumnIndex(0);
		if (ImGui::BeginChild("##EffectStack"))
		{
			DrawStack(preview);
		}
		ImGui::EndChild();

		ImGui::TableSetColumnIndex(1);
		drawViewport();

		ImGui::TableSetColumnIndex(2);
		const float height = ImGui::GetContentRegionAvail().y;
		if (ImGui::BeginChild("##EffectDetails", ImVec2(0.0f, height * 0.55f), ImGuiChildFlags_ResizeY))
		{
			DrawDetails();
		}
		ImGui::EndChild();
		if (ImGui::BeginChild("##EffectCurve"))
		{
			DrawCurvePanel();
		}
		ImGui::EndChild();
		ImGui::EndTable();
	}
	CommitUndo();
	return save;
}

void EffectEditor::DrawToolbar(EffectComponent* preview, bool& save)
{
	if (ImGui::Button("\xef\x83\x87  Save")) // ICON_FA_FLOPPY_DISK
	{
		save = true;
	}
	ImGui::SetItemTooltip("Writes the effect file (Ctrl+S). Effects in the scene already show every change");
	ImGui::SameLine();
	ImGui::BeginDisabled(m_undo.empty());
	if (ImGui::Button("Undo"))
	{
		Undo();
	}
	ImGui::EndDisabled();
	if (!preview)
	{
		return;
	}
	ImGui::SameLine();
	ImGui::TextDisabled("|");
	ImGui::SameLine();
	const bool paused = preview->IsPreviewPaused();
	if (ImGui::Button(paused ? "\xef\x81\x8b  Play###EffectPlay" : "\xef\x81\x8c  Pause###EffectPlay")) // ICON_FA_PLAY / PAUSE
	{
		preview->SetPreviewPaused(!paused);
	}
	ImGui::SameLine();
	if (ImGui::Button("Restart"))
	{
		preview->SetPreviewPaused(false);
		preview->Restart();
	}
	ImGui::SameLine();
	ImGui::SetNextItemWidth(90.0f);
	float speed = preview->GetPreviewSpeed();
	if (ImGui::SliderFloat("##EffectSpeed", &speed, 0.05f, 2.0f, "x %.2f"))
	{
		preview->SetPreviewSpeed(speed);
	}
	ImGui::SetItemTooltip("Preview speed");
	ImGui::SameLine();
	ImGui::SetNextItemWidth(160.0f);
	m_seekTime = preview->GetTime();
	if (ImGui::SliderFloat("##EffectTime", &m_seekTime, 0.0f, 10.0f, "%.2f s"))
	{
		preview->SetPreviewPaused(true);
		preview->PreviewSeek(m_seekTime);
	}
	ImGui::SetItemTooltip("Time since the effect started: drag to scrub (the preview pauses)");
	ImGui::SameLine();

	// Ribbons and trails only show while the emitter moves: the preview can move it along a path
	using Motion = EffectComponent::PreviewMotion;
	if (!m_motionChosen && preview->GetAsset())
	{
		m_motionChosen = true;
		const float ribbonLifetime = preview->GetRibbonLifetime();
		if (ribbonLifetime > 0.0f && preview->GetPreviewMotion() == Motion::None)
		{
			// About 2 m of trail: a tracer whose particles live 45 ms needs ~45 m/s, smoke trails stay at walking speed
			const float speed = std::clamp(2.0f / ribbonLifetime, 3.0f, 150.0f);
			preview->SetPreviewMotion(Motion::Circle, preview->GetPreviewMotionRadius(), speed, preview->GetPreviewMotionHeight());
		}
	}
	static const char* motionNames[] = { "Still", "Circle", "Figure 8", "Back And Forth", "Vertical Circle" };
	Motion motion = preview->GetPreviewMotion();
	float radius = preview->GetPreviewMotionRadius();
	float motionSpeed = preview->GetPreviewMotionSpeed();
	float height = preview->GetPreviewMotionHeight();
	bool motionChanged = false;
	ImGui::SetNextItemWidth(130.0f);
	if (ImGui::BeginCombo("##EffectMotion", motionNames[static_cast<int>(motion)]))
	{
		for (int i = 0; i < IM_ARRAYSIZE(motionNames); i++)
		{
			if (ImGui::Selectable(motionNames[i], static_cast<int>(motion) == i))
			{
				motion = static_cast<Motion>(i);
				motionChanged = true;
			}
		}
		ImGui::Separator();
		ImGui::SetNextItemWidth(120.0f);
		motionChanged |= ImGui::DragFloat("Radius##EffectMotion", &radius, 0.02f, 0.05f, 50.0f, "%.2f m");
		ImGui::SetNextItemWidth(120.0f);
		motionChanged |= ImGui::DragFloat("Speed##EffectMotion", &motionSpeed, 0.05f, 0.0f, 200.0f, "%.2f m/s");
		ImGui::SetNextItemWidth(120.0f);
		motionChanged |= ImGui::DragFloat("Height##EffectMotion", &height, 0.02f, -10.0f, 50.0f, "%.2f m");
		ImGui::SetItemTooltip("Above the effect's position: at 0 the path runs along the preview's floor and ribbons sink into it");
		ImGui::EndCombo();
	}
	ImGui::SetItemTooltip("Moves the preview emitter along a path, so ribbons, trails and inherited velocity show. Preview only, not saved in the effect");
	if (motionChanged)
	{
		preview->SetPreviewMotion(motion, radius, motionSpeed, height);
	}
	ImGui::SameLine();
	ImGui::TextColored(ImVec4(0.55f, 0.8f, 1.0f, 1.0f), "%d particles", preview->GetParticleCount());
}

// ---------------------------------------------------------------------- emitter stack
void EffectEditor::DrawStack(EffectComponent* preview)
{
	auto& emitters = m_asset->Emitters;

	// Parameters: values scripts set and values use (Mode Parameter, curves over a User input)
	{
		int sorting = static_cast<int>(m_asset->ParticleSorting);
		ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
		if (ImGui::Combo("Sorting##Fx", &sorting, "Per Emitter\0Particles\0Particle Spheres\0"))
		{
			m_asset->ParticleSorting = static_cast<EffectAsset::Sorting>(sorting);
			Edited();
		}
		ImGui::SetItemTooltip("How blended particles are ordered. Per Emitter: each emitter as one block in list order (Cascade), whole emitters pop in front of each other as the camera moves. Particles: every sprite particle by its distance, smoke and flames interleave. Particle Spheres: by the front of a sphere as wide as the card (big puffs come forward)");
	}
	if (ImGui::CollapsingHeader("Parameters##Fx", ImGuiTreeNodeFlags_DefaultOpen))
	{
		for (size_t i = 0; i < m_asset->Parameters.size(); i++)
		{
			UserParameter& p = m_asset->Parameters[i];
			ImGui::PushID(static_cast<int>(i));
			char name[64];
			strncpy_s(name, p.Name.c_str(), sizeof(name) - 1);
			ImGui::SetNextItemWidth(90.0f);
			if (ImGui::InputText("##Name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue) && name[0] != 0)
			{
				p.Name = name;
				Edited();
			}
			ImGui::SameLine();
			ImGui::SetNextItemWidth(-30.0f);
			if (ImGui::DragFloat4("##Value", &p.Default.x, 0.01f))
			{
				Edited();
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("x"))
			{
				m_asset->Parameters.erase(m_asset->Parameters.begin() + static_cast<long>(i));
				Edited();
				ImGui::PopID();
				break;
			}
			ImGui::PopID();
		}
		if (ImGui::SmallButton("+ Parameter"))
		{
			UserParameter p;
			p.Name = "Param" + std::to_string(m_asset->Parameters.size() + 1);
			m_asset->Parameters.push_back(p);
			Edited();
		}
		ImGui::SetItemTooltip("A value scripts set (SetFloat / SetColor), used by values in Parameter mode or by curves over a User input");
	}

	ImGui::Separator();
	int removeEmitter = -1;
	int moveEmitter = -1, moveBy = 0;
	for (int e = 0; e < static_cast<int>(emitters.size()); e++)
	{
		Emitter& emitter = emitters[e];
		ImGui::PushID(e);
		if (ImGui::Checkbox("##Enabled", &emitter.Enabled))
		{
			Edited();
		}
		ImGui::SameLine();
		const std::string header = emitter.Name + "  (" + std::to_string(preview ? preview->GetEmitterParticleCount(e) : 0) + ")###Emitter";
		const bool open = ImGui::CollapsingHeader(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
		if (ImGui::BeginPopupContextItem("##EmitterMenu"))
		{
			if (ImGui::MenuItem("Duplicate"))
			{
				Emitter copy = emitter;
				copy.Name += " Copy";
				emitters.insert(emitters.begin() + e + 1, copy);
				Edited();
			}
			if (ImGui::MenuItem("Move Up", nullptr, false, e > 0)) { moveEmitter = e; moveBy = -1; }
			if (ImGui::MenuItem("Move Down", nullptr, false, e + 1 < static_cast<int>(emitters.size()))) { moveEmitter = e; moveBy = 1; }
			ImGui::Separator();
			if (ImGui::MenuItem("Delete"))
			{
				removeEmitter = e;
			}
			ImGui::EndPopup();
		}
		if (open && removeEmitter != e)
		{
			ImGui::Indent(8.0f);
			auto row = [&](Kind kind, int index, const char* label, bool* enabled)
			{
				ImGui::PushID(static_cast<int>(kind) * 1000 + index);
				if (enabled)
				{
					if (ImGui::Checkbox("##On", enabled))
					{
						Edited();
					}
					ImGui::SameLine();
				}
				const bool selected = m_selection.Emitter == e && m_selection.What == kind && m_selection.Index == index;
				if (ImGui::Selectable(label, selected))
				{
					m_selection = Selection{ e, kind, index, -1 };
					m_curve = CurveView();
					// The curve editor shows the module's first animated value right away
					if (Module* module = SelectedModule())
					{
						for (size_t i = 0; i < module->Params.size(); i++)
						{
							const Mode mode = module->Params[i].V.ValueMode;
							if (module->Info().Params[i].Kind == ParamKind::Value && (mode == Mode::Curve || mode == Mode::RandomCurve))
							{
								m_selection.Param = static_cast<int>(i);
								break;
							}
						}
					}
				}
				ImGui::PopID();
			};
			row(Kind::Properties, 0, "Emitter Properties", nullptr);

			int removeModule = -1, moveModule = -1, moveModuleBy = 0;
			for (Stage stage : { Stage::Spawn, Stage::Initialize, Stage::Update })
			{
				ImGui::TextDisabled("%s", StageNames[static_cast<int>(stage)]);
				ImGui::SameLine(ImGui::GetContentRegionAvail().x - 14.0f);
				ImGui::PushID(static_cast<int>(stage));
				if (ImGui::SmallButton("+"))
				{
					ImGui::OpenPopup("##AddModule");
				}
				if (ImGui::BeginPopup("##AddModule"))
				{
					for (const ModuleInfo& info : GetModuleInfos())
					{
						if (info.ModuleStage != stage)
						{
							continue;
						}
						const bool present = std::any_of(emitter.Modules.begin(), emitter.Modules.end(), [&info](const Module& m) { return m.Type == info.Type; });
						if (ImGui::MenuItem(info.Name, nullptr, false, !(info.Single && present)))
						{
							// After the last module of its stage, so stages stay in order
							size_t at = 0;
							for (size_t m = 0; m < emitter.Modules.size(); m++)
							{
								if (static_cast<int>(emitter.Modules[m].Info().ModuleStage) <= static_cast<int>(stage))
								{
									at = m + 1;
								}
							}
							emitter.Modules.insert(emitter.Modules.begin() + static_cast<long>(at), Module::Create(info.Type));
							m_selection = Selection{ e, Kind::Module, static_cast<int>(at), -1 };
							Edited();
						}
						if (ImGui::IsItemHovered())
						{
							ImGui::SetTooltip("%s", info.Tooltip);
						}
					}
					ImGui::EndPopup();
				}
				ImGui::PopID();
				for (int m = 0; m < static_cast<int>(emitter.Modules.size()); m++)
				{
					Module& module = emitter.Modules[m];
					if (module.Info().ModuleStage != stage)
					{
						continue;
					}
					ImGui::Indent(8.0f);
					row(Kind::Module, m, module.Info().Name, &module.Enabled);
					// Own ID per row: with one shared popup name every module added its items to the open menu
					ImGui::PushID(m);
					if (ImGui::BeginPopupContextItem("##ModuleMenu"))
					{
						if (ImGui::MenuItem("Move Up", nullptr, false, m > 0)) { moveModule = m; moveModuleBy = -1; }
						if (ImGui::MenuItem("Move Down", nullptr, false, m + 1 < static_cast<int>(emitter.Modules.size()))) { moveModule = m; moveModuleBy = 1; }
						if (ImGui::MenuItem("Duplicate", nullptr, false, !module.Info().Single))
						{
							emitter.Modules.insert(emitter.Modules.begin() + m + 1, module);
							Edited();
						}
						ImGui::Separator();
						if (ImGui::MenuItem("Delete"))
						{
							removeModule = m;
						}
						ImGui::EndPopup();
					}
					ImGui::PopID();
					ImGui::Unindent(8.0f);
				}
			}
			if (removeModule >= 0)
			{
				emitter.Modules.erase(emitter.Modules.begin() + removeModule);
				m_selection = Selection{ e, Kind::Properties, 0, -1 };
				Edited();
			}
			if (moveModule >= 0)
			{
				std::swap(emitter.Modules[moveModule], emitter.Modules[moveModule + moveModuleBy]);
				m_selection = Selection{ e, Kind::Module, moveModule + moveModuleBy, -1 };
				Edited();
			}

			ImGui::TextDisabled("Render");
			ImGui::SameLine(ImGui::GetContentRegionAvail().x - 14.0f);
			if (ImGui::SmallButton("+##Renderer"))
			{
				ImGui::OpenPopup("##AddRenderer");
			}
			if (ImGui::BeginPopup("##AddRenderer"))
			{
				for (const ModuleInfo& info : GetModuleInfos())
				{
					if (info.ModuleStage == Stage::Render && ImGui::MenuItem(info.Name))
					{
						emitter.Renderers.push_back(Module::Create(info.Type));
						m_selection = Selection{ e, Kind::Renderer, static_cast<int>(emitter.Renderers.size()) - 1, -1 };
						Edited();
					}
					if (ImGui::IsItemHovered())
					{
						ImGui::SetTooltip("%s", info.Tooltip);
					}
				}
				ImGui::EndPopup();
			}
			int removeRenderer = -1;
			for (int r = 0; r < static_cast<int>(emitter.Renderers.size()); r++)
			{
				ImGui::Indent(8.0f);
				Module& renderer = emitter.Renderers[r];
				row(Kind::Renderer, r, renderer.Info().Name, &renderer.Enabled);
				ImGui::PushID(r);
				if (ImGui::BeginPopupContextItem("##RendererMenu"))
				{
					if (ImGui::MenuItem("Delete"))
					{
						removeRenderer = r;
					}
					ImGui::EndPopup();
				}
				ImGui::PopID();
				ImGui::Unindent(8.0f);
			}
			if (removeRenderer >= 0)
			{
				emitter.Renderers.erase(emitter.Renderers.begin() + removeRenderer);
				m_selection = Selection{ e, Kind::Properties, 0, -1 };
				Edited();
			}
			ImGui::Unindent(8.0f);
		}
		ImGui::PopID();
	}
	if (removeEmitter >= 0)
	{
		emitters.erase(emitters.begin() + removeEmitter);
		m_selection = Selection{ std::max(0, removeEmitter - 1), Kind::Properties, 0, -1 };
		Edited();
	}
	if (moveEmitter >= 0)
	{
		std::swap(emitters[moveEmitter], emitters[moveEmitter + moveBy]);
		m_selection = Selection{ moveEmitter + moveBy, Kind::Properties, 0, -1 };
		Edited();
	}

	ImGui::Spacing();
	if (ImGui::Button("+ Add Emitter", ImVec2(-1.0f, 0.0f)))
	{
		ImGui::OpenPopup("##AddEmitter");
	}
	if (ImGui::BeginPopup("##AddEmitter"))
	{
		for (const EmitterTemplate& t : GetEmitterTemplates())
		{
			if (ImGui::MenuItem(t.Name))
			{
				emitters.push_back(CreateEmitter(t));
				m_selection = Selection{ static_cast<int>(emitters.size()) - 1, Kind::Properties, 0, -1 };
				Edited();
			}
		}
		ImGui::EndPopup();
	}
}

// ---------------------------------------------------------------------- details
void EffectEditor::DrawDetails()
{
	Module* module = SelectedModule();
	if (!module)
	{
		ImGui::TextDisabled("Select an emitter or a module in the stack");
		return;
	}
	if (m_selection.What == Kind::Properties)
	{
		Emitter& emitter = m_asset->Emitters[m_selection.Emitter];
		char name[128];
		strncpy_s(name, emitter.Name.c_str(), sizeof(name) - 1);
		if (ImGui::InputText("Name##EmitterName", name, sizeof(name)) && name[0] != 0)
		{
			emitter.Name = name;
			Edited();
		}
	}
	ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.45f, 1.0f), "%s", module->Info().Name);
	ImGui::SameLine();
	ImGui::TextDisabled("(%s)", StageNames[static_cast<int>(module->Info().ModuleStage)]);
	ImGui::TextWrapped("%s", module->Info().Tooltip);
	ImGui::Separator();
	if (DrawModuleParams(*module))
	{
		Edited();
	}
}

bool EffectEditor::FilePicker(std::string& text, const char* name)
{
	enum class Kind { Texture, Material, Model, Emitter };
	const std::string slot = name;
	const Kind kind = slot == "Material" ? Kind::Material : slot == "Model" ? Kind::Model : slot == "Source" ? Kind::Emitter : Kind::Texture;
	bool changed = false;

	// [ current file ........ ][x] Label: the label keeps the room the other rows leave for theirs
	const float clearWidth = ImGui::GetFrameHeight();
	const float buttonWidth = std::max(ImGui::CalcItemWidth() - clearWidth - ImGui::GetStyle().ItemInnerSpacing.x, 40.0f);
	const std::string label = (text.empty() ? std::string(kind == Kind::Emitter ? "(choose an emitter)" : "(none)") : text) + "##Pick";
	ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
	if (ImGui::Button(label.c_str(), ImVec2(buttonWidth, 0.0f)))
	{
		ImGui::OpenPopup("##PickFile");
		m_pickerFilter[0] = 0;
		m_pickerFiles.clear();
		if (kind == Kind::Emitter)
		{
			for (const Emitter& emitter : m_asset->Emitters)
			{
				m_pickerFiles.emplace_back(emitter.Name, std::string());
			}
		}
		else
		{
			// The project's files of the slot's kind, found by bare file name like every resource
			const auto accepts = [kind](std::string extension)
			{
				std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				switch (kind)
				{
				case Kind::Material: return extension == ".material";
				case Kind::Model: return extension == ".model";
				default: return extension == ".png" || extension == ".tga" || extension == ".dds" || extension == ".jpg" || extension == ".jpeg" || extension == ".hdr";
				}
			};
			std::error_code error;
			const std::filesystem::path root = IOManager::ProjectDirectory;
			for (auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, error);
				it != std::filesystem::recursive_directory_iterator(); it.increment(error))
			{
				if (error)
				{
					break;
				}
				const std::filesystem::path& path = it->path();
				if (it->is_directory(error))
				{
					// .vscode, .git: nothing to pick in there
					if (!path.filename().empty() && path.filename().string()[0] == '.')
					{
						it.disable_recursion_pending();
					}
					continue;
				}
				if (accepts(path.extension().string()))
				{
					m_pickerFiles.emplace_back(path.filename().string(), path.parent_path().lexically_relative(root).generic_string());
				}
			}
			std::sort(m_pickerFiles.begin(), m_pickerFiles.end());
		}
	}
	ImGui::PopStyleVar();
	if (!text.empty())
	{
		ImGui::SetItemTooltip("%s", text.c_str());
	}
	// Dropped from the asset browser
	switch (kind)
	{
	case Kind::Texture:
	{
		std::shared_ptr<Texture> texture;
		if (Editor::GetInstance()->GetDropResource(texture) && texture) { text = texture->GetFilename(); changed = true; }
		break;
	}
	case Kind::Material:
	{
		std::shared_ptr<DefaultMaterial> material;
		if (Editor::GetInstance()->GetDropResource(material) && material) { text = material->GetFilename(); changed = true; }
		break;
	}
	case Kind::Model:
	{
		std::shared_ptr<Model> model;
		if (Editor::GetInstance()->GetDropResource(model) && model) { text = model->GetFilename(); changed = true; }
		break;
	}
	default:
		break;
	}
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
	ImGui::BeginDisabled(text.empty());
	if (ImGui::Button("x##Clear", ImVec2(clearWidth, 0.0f)))
	{
		text.clear();
		changed = true;
	}
	ImGui::EndDisabled();
	ImGui::SetItemTooltip("Clear");
	ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
	ImGui::TextUnformatted(name);

	ImGui::SetNextWindowSizeConstraints(ImVec2(280.0f, 0.0f), ImVec2(520.0f, 420.0f));
	if (ImGui::BeginPopup("##PickFile"))
	{
		if (ImGui::IsWindowAppearing())
		{
			ImGui::SetKeyboardFocusHere();
		}
		ImGui::SetNextItemWidth(-FLT_MIN);
		ImGui::InputTextWithHint("##Filter", "search", m_pickerFilter, sizeof(m_pickerFilter));
		std::string filter = m_pickerFilter;
		std::transform(filter.begin(), filter.end(), filter.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (ImGui::BeginChild("##PickList", ImVec2(0.0f, 300.0f), ImGuiChildFlags_None))
		{
			if (kind != Kind::Emitter && ImGui::Selectable("(none)", text.empty()))
			{
				text.clear();
				changed = true;
				ImGui::CloseCurrentPopup();
			}
			int shown = 0;
			for (const auto& [file, folder] : m_pickerFiles)
			{
				std::string lower = file;
				std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (!filter.empty() && lower.find(filter) == std::string::npos)
				{
					continue;
				}
				shown++;
				ImGui::PushID(shown);
				if (ImGui::Selectable(file.c_str(), file == text))
				{
					text = file;
					changed = true;
					ImGui::CloseCurrentPopup();
				}
				if (!folder.empty())
				{
					ImGui::SameLine();
					ImGui::TextDisabled("%s", folder.c_str());
				}
				ImGui::PopID();
			}
			if (shown == 0)
			{
				ImGui::TextDisabled(kind == Kind::Emitter ? "No emitters" : "No matching files in the project");
			}
		}
		ImGui::EndChild();
		ImGui::EndPopup();
	}
	return changed;
}

bool EffectEditor::DrawModuleParams(Module& module)
{
	bool changed = false;
	const ModuleInfo& info = module.Info();
	// Widgets fill the row up to a label column as wide as the longest label: the default (65% of the panel) plus the
	// animate button in front pushed labels past the panel's right edge
	float labelWidth = 0.0f;
	for (const ParamInfo& p : info.Params)
	{
		labelWidth = std::max(labelWidth, ImGui::CalcTextSize(p.Name).x);
	}
	labelWidth = std::clamp(labelWidth + ImGui::GetStyle().ItemInnerSpacing.x + 8.0f, 60.0f, ImGui::GetContentRegionAvail().x * 0.45f);
	ImGui::PushItemWidth(-labelWidth);
	for (size_t i = 0; i < info.Params.size() && i < module.Params.size(); i++)
	{
		const ParamInfo& p = info.Params[i];
		Param& param = module.Params[i];
		ImGui::PushID(static_cast<int>(i));
		switch (p.Kind)
		{
		case ParamKind::Value:
			changed |= ValueEditor(param.V, p, static_cast<int>(i));
			break;
		case ParamKind::Bool:
		{
			bool v = param.Option != 0;
			if (ImGui::Checkbox(p.Name, &v)) { param.Option = v ? 1 : 0; changed = true; }
			break;
		}
		case ParamKind::Int:
			changed |= ImGui::DragInt(p.Name, &param.Option, 0.2f, 0, 1000000);
			break;
		case ParamKind::Enum:
			changed |= ImGui::Combo(p.Name, &param.Option, p.EnumNames, p.EnumCount);
			break;
		case ParamKind::Text:
			changed |= FilePicker(param.Text, p.Name);
			break;
		}
		if (p.Tooltip && p.Tooltip[0] && p.Kind != ParamKind::Value)
		{
			ImGui::SetItemTooltip("%s", p.Tooltip);
		}
		ImGui::PopID();
	}
	ImGui::PopItemWidth();
	return changed;
}

bool EffectEditor::ValueEditor(Value& value, const ParamInfo& info, int paramIndex)
{
	bool changed = false;
	const bool animated = value.ValueMode != Mode::Constant;
	// The animate button: what the value is (constant, random, curve, random curve, parameter)
	if (animated)
	{
		ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.45f, 0.15f, 1.0f));
	}
	if (ImGui::SmallButton(AnimateIcon))
	{
		ImGui::OpenPopup("##Animate");
	}
	if (animated)
	{
		ImGui::PopStyleColor();
	}
	ImGui::SetItemTooltip("Animate: constant, random range, curve, random between two curves, or an effect parameter");
	if (ImGui::BeginPopup("##Animate"))
	{
		for (int m = 0; m < static_cast<int>(Mode::Count); m++)
		{
			if (ImGui::MenuItem(ModeNames[m], nullptr, static_cast<int>(value.ValueMode) == m))
			{
				ChangeMode(value, static_cast<Mode>(m));
				if (value.ValueMode == Mode::Curve || value.ValueMode == Mode::RandomCurve)
				{
					m_selection.Param = paramIndex;
					m_curve = CurveView();
				}
				changed = true;
			}
		}
		ImGui::EndPopup();
	}
	ImGui::SameLine();
	switch (value.ValueMode)
	{
	case Mode::Constant:
		if (DragComponents(info.Name, value.A, info.Components, info.IsColor))
		{
			value.B = value.A;
			changed = true;
		}
		break;
	case Mode::Random:
		ImGui::TextUnformatted(info.Name);
		ImGui::Indent(24.0f);
		changed |= DragComponents("Min##A", value.A, info.Components, info.IsColor);
		changed |= DragComponents("Max##B", value.B, info.Components, info.IsColor);
		if (info.Components > 1)
		{
			changed |= ImGui::Checkbox("Uniform##Random", &value.Uniform);
			ImGui::SetItemTooltip("One random number for every component (a random grey stays grey)");
		}
		ImGui::Unindent(24.0f);
		break;
	case Mode::Curve:
	case Mode::RandomCurve:
	{
		ImGui::TextUnformatted(info.Name);
		ImGui::SameLine();
		const bool editing = m_selection.Param == paramIndex;
		if (ImGui::SmallButton(editing ? "editing below" : "edit curve"))
		{
			m_selection.Param = paramIndex;
			m_curve = CurveView();
		}
		ImGui::Indent(24.0f);
		CurvePreview(value, info, ImVec2(ImGui::GetContentRegionAvail().x, info.IsColor ? 18.0f : 34.0f));
		if (ImGui::IsItemClicked())
		{
			m_selection.Param = paramIndex;
			m_curve = CurveView();
		}
		int input = static_cast<int>(value.CurveInput);
		ImGui::SetNextItemWidth(140.0f);
		if (ImGui::Combo("Over##Input", &input, InputNames, static_cast<int>(Input::Count)))
		{
			value.CurveInput = static_cast<Input>(input);
			// Seconds: an untouched 0..1 range would finish the curve in the first second
			if (value.CurveInput == Input::EffectTime && value.InputMin == 0.0f && value.InputMax == 1.0f)
			{
				value.InputMax = 10.0f;
			}
			changed = true;
		}
		ImGui::SetItemTooltip("EffectTime: seconds since the effect started, keeps counting through loops. Use it for a change\nover the whole effect, e.g. a ribbon that gets wider over time (ParticleAge is each particle's own life)");
		if (value.CurveInput != Input::ParticleAge && value.CurveInput != Input::EmitterAge && value.CurveInput != Input::Random)
		{
			ImGui::SameLine();
			ImGui::SetNextItemWidth(120.0f);
			changed |= ImGui::DragFloat2("Range##Input", &value.InputMin, 0.05f);
			ImGui::SetItemTooltip("The input's span that runs over the curve (e.g. 0 to 10 m/s)");
		}
		if (value.CurveInput == Input::User)
		{
			const auto names = ParameterNames();
			ImGui::SetNextItemWidth(140.0f);
			if (ImGui::BeginCombo("Parameter##Curve", value.Parameter.c_str()))
			{
				for (const std::string& n : names)
				{
					if (ImGui::Selectable(n.c_str(), n == value.Parameter)) { value.Parameter = n; changed = true; }
				}
				ImGui::EndCombo();
			}
		}
		if (value.ValueMode == Mode::RandomCurve && info.Components > 1)
		{
			changed |= ImGui::Checkbox("Uniform##RandomCurve", &value.Uniform);
		}
		ImGui::Unindent(24.0f);
		break;
	}
	case Mode::Parameter:
	{
		const auto names = ParameterNames();
		if (ImGui::BeginCombo(info.Name, value.Parameter.empty() ? "(choose a parameter)" : value.Parameter.c_str()))
		{
			for (const std::string& n : names)
			{
				if (ImGui::Selectable(n.c_str(), n == value.Parameter)) { value.Parameter = n; changed = true; }
			}
			ImGui::EndCombo();
		}
		ImGui::SetItemTooltip("Uses the effect's parameter (add them at the top of the stack), its default when it doesn't exist");
		break;
	}
	default:
		break;
	}
	if (info.Tooltip && info.Tooltip[0])
	{
		ImGui::SetItemTooltip("%s", info.Tooltip);
	}
	return changed;
}

// ---------------------------------------------------------------------- curve editor
void EffectEditor::DrawCurvePanel()
{
	Module* module = SelectedModule();
	if (!module || m_selection.Param < 0 || m_selection.Param >= static_cast<int>(module->Params.size()))
	{
		ImGui::TextDisabled("Curve editor: animate a value (the button left of it) as a curve");
		return;
	}
	const ParamInfo& info = module->Info().Params[m_selection.Param];
	Value& value = module->Params[m_selection.Param].V;
	if (info.Kind != ParamKind::Value || (value.ValueMode != Mode::Curve && value.ValueMode != Mode::RandomCurve))
	{
		ImGui::TextDisabled("Curve editor: animate a value (the button left of it) as a curve");
		return;
	}
	ImGui::Text("%s / %s", module->Info().Name, info.Name);
	if (CurveEditor(value, info))
	{
		Edited();
	}
}

bool EffectEditor::GradientEditor(Value& value)
{
	bool changed = false;
	CurveView& view = m_curve;
	const bool random = value.ValueMode == Mode::RandomCurve;
	Curve* curves[2] = { &value.CurveA, &value.CurveB };
	const int curveCount = random ? 2 : 1;
	view.Curve = std::clamp(view.Curve, 0, curveCount - 1);
	Curve& edited = *curves[view.Curve];
	if (view.Key >= static_cast<int>(edited.Keys.size()))
	{
		view.Key = -1;
	}

	if (random)
	{
		ImGui::RadioButton("Min gradient", &view.Curve, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Max gradient", &view.Curve, 1);
		ImGui::SameLine();
	}
	ImGui::TextDisabled("double click the bar: add a stop, drag: move, right click / Delete: remove");
	// Imported curves can be smooth or cubic: the colors blend linearly between stops once they are made linear
	const bool allLinear = std::all_of(edited.Keys.begin(), edited.Keys.end(), [](const Key& key) { return key.Interpolation == Interp::Linear; });
	if (!allLinear)
	{
		ImGui::SameLine();
		if (ImGui::SmallButton("Make Linear"))
		{
			for (Key& key : edited.Keys)
			{
				key.Interpolation = Interp::Linear;
			}
			edited.UpdateTangents();
			changed = true;
		}
		ImGui::SetItemTooltip("Some stops blend with a smooth or cubic curve (imported effects). Linear blends straight from one color to the next");
	}

	// The bar covers the curve's 0..1 (the value's input mapped onto it), wider when stops lie outside
	float t0 = 0.0f, t1 = 1.0f;
	for (const Key& key : edited.Keys)
	{
		t0 = std::min(t0, key.Time);
		t1 = std::max(t1, key.Time);
	}
	ImDrawList* draw = ImGui::GetWindowDrawList();
	const float margin = 8.0f;	// stops at the ends stay grabbable
	const float barHeight = 34.0f;
	const float stopHeight = 22.0f;
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float width = std::max(ImGui::GetContentRegionAvail().x - margin * 2.0f, 40.0f);
	const ImVec2 a(origin.x + margin, origin.y);
	const ImVec2 b(a.x + width, a.y + barHeight);
	auto toX = [&](float t) { return a.x + (t - t0) / (t1 - t0) * width; };
	auto toTime = [&](float x) { return t0 + (x - a.x) / width * (t1 - t0); };

	ImGui::InvisibleButton("##Gradient", ImVec2(width + margin * 2.0f, barHeight + stopHeight + 4.0f), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
	const bool hovered = ImGui::IsItemHovered();
	const ImVec2 mouse = ImGui::GetIO().MousePos;

	// The other gradient of a random curve, faint above the edited one
	if (random)
	{
		const Curve& other = *curves[1 - view.Curve];
		GradientStrip(draw, ImVec2(a.x, a.y), ImVec2(b.x, a.y + 6.0f), other, t0, t1);
	}
	GradientStrip(draw, ImVec2(a.x, a.y + (random ? 7.0f : 0.0f)), b, edited, t0, t1);
	draw->AddRect(a, b, IM_COL32(80, 80, 90, 255));
	// Time ticks under the bar
	for (float t = std::ceil(t0 * 4.0f) / 4.0f; t <= t1 + 1e-6f; t += 0.25f)
	{
		const float x = toX(t);
		draw->AddLine(ImVec2(x, b.y), ImVec2(x, b.y + 3.0f), IM_COL32(120, 120, 130, 255));
	}

	// Stops: a marker under the bar filled with the stop's color
	int hoveredKey = -1;
	for (int i = 0; i < static_cast<int>(edited.Keys.size()); i++)
	{
		const Key& key = edited.Keys[i];
		const float x = toX(key.Time);
		const ImVec2 tip(x, b.y + 1.0f);
		const ImVec2 boxMin(x - 7.0f, b.y + 7.0f), boxMax(x + 7.0f, b.y + stopHeight);
		const bool selected = view.Key == i;
		const ImU32 outline = selected ? IM_COL32(255, 255, 255, 255) : IM_COL32(20, 20, 24, 255);
		draw->AddTriangleFilled(tip, ImVec2(x - 7.0f, boxMin.y), ImVec2(x + 7.0f, boxMin.y), outline);
		Checker(draw, boxMin, boxMax);
		draw->AddRectFilled(boxMin, boxMax, DisplayColor(key.Value, true));
		draw->AddRect(boxMin, boxMax, outline, 0.0f, 0, selected ? 2.0f : 1.0f);
		draw->AddLine(ImVec2(x, a.y), ImVec2(x, b.y), selected ? IM_COL32(255, 255, 255, 160) : IM_COL32(0, 0, 0, 90));
		if (hovered && std::abs(mouse.x - x) < 8.0f && mouse.y >= b.y && mouse.y <= boxMax.y + 2.0f)
		{
			hoveredKey = i;
		}
	}

	if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
	{
		view.Key = hoveredKey;
		view.Dragging = hoveredKey >= 0 ? 1 : 0;
	}
	if (view.Dragging == 1 && ImGui::IsMouseDown(ImGuiMouseButton_Left) && view.Key >= 0)
	{
		// Between its neighbours, so the stops keep their order
		Key& key = edited.Keys[view.Key];
		const float low = view.Key > 0 ? edited.Keys[view.Key - 1].Time + 1e-4f : std::min(t0, key.Time);
		const float high = view.Key + 1 < static_cast<int>(edited.Keys.size()) ? edited.Keys[view.Key + 1].Time - 1e-4f : std::max(t1, key.Time);
		const float time = std::clamp(toTime(mouse.x), low, high);
		if (time != key.Time)
		{
			key.Time = time;
			edited.UpdateTangents();
			changed = true;
		}
	}
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		view.Dragging = 0;
	}
	if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoveredKey < 0)
	{
		// The color the gradient has there, so adding a stop changes nothing until it is edited
		Key key;
		key.Time = std::clamp(toTime(mouse.x), t0, t1);
		key.Value = edited.Evaluate(key.Time);
		key.Interpolation = Interp::Linear;
		edited.Keys.push_back(key);
		edited.Sort();
		edited.UpdateTangents();
		for (int i = 0; i < static_cast<int>(edited.Keys.size()); i++)
		{
			if (edited.Keys[i].Time == key.Time) view.Key = i;
		}
		changed = true;
	}
	const auto removeSelected = [&]()
	{
		if (view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()) && edited.Keys.size() > 1)
		{
			edited.Keys.erase(edited.Keys.begin() + view.Key);
			view.Key = -1;
			edited.UpdateTangents();
			changed = true;
		}
	};
	if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hoveredKey >= 0)
	{
		view.Key = hoveredKey;
		removeSelected();
	}
	if ((hovered || ImGui::IsWindowFocused()) && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete))
	{
		removeSelected();
	}

	// The selected stop: where it is and its color (HDR: values above 1 glow)
	ImGui::Spacing();
	if (view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()))
	{
		Key& key = edited.Keys[view.Key];
		ImGui::SetNextItemWidth(80.0f);
		if (ImGui::DragFloat("Time##Stop", &key.Time, 0.005f, 0.0f, 0.0f, "%.3f"))
		{
			// Typed past a neighbour: sorting moves it, the selection follows it by its time
			const float time = key.Time;
			edited.Sort();
			for (int i = 0; i < static_cast<int>(edited.Keys.size()); i++)
			{
				if (edited.Keys[i].Time == time) view.Key = i;
			}
			edited.UpdateTangents();
			changed = true;
			return changed;
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 70.0f, 120.0f));
		if (ImGui::ColorEdit4("##StopColor", &key.Value.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_PickerHueWheel))
		{
			edited.UpdateTangents();
			changed = true;
		}
		ImGui::SameLine();
		ImGui::BeginDisabled(edited.Keys.size() <= 1);
		if (ImGui::SmallButton("Remove"))
		{
			removeSelected();
		}
		ImGui::EndDisabled();
	}
	else
	{
		ImGui::TextDisabled("Click a stop under the bar to pick its color");
	}
	return changed;
}

bool EffectEditor::CurveEditor(Value& value, const ParamInfo& info)
{
	if (info.IsColor)
	{
		return GradientEditor(value);
	}
	bool changed = false;
	CurveView& view = m_curve;
	const bool random = value.ValueMode == Mode::RandomCurve;
	Curve* curves[2] = { &value.CurveA, &value.CurveB };
	const int curveCount = random ? 2 : 1;
	view.Curve = std::clamp(view.Curve, 0, curveCount - 1);
	Curve& edited = *curves[view.Curve];
	const char* const* names = info.IsColor ? ColorNames : ComponentNames;

	// Toolbar: which curve, which components, fit
	if (random)
	{
		ImGui::RadioButton("Min curve", &view.Curve, 0);
		ImGui::SameLine();
		ImGui::RadioButton("Max curve", &view.Curve, 1);
		ImGui::SameLine();
	}
	for (int c = 0; c < info.Components && info.Components > 1; c++)
	{
		ImGui::PushStyleColor(ImGuiCol_CheckMark, ImGui::ColorConvertU32ToFloat4(ComponentColors[c]));
		ImGui::Checkbox(names[c], &view.Visible[c]);
		ImGui::PopStyleColor();
		ImGui::SameLine();
	}
	if (ImGui::SmallButton("Fit"))
	{
		view.Fit = true;
	}
	ImGui::SameLine();
	ImGui::TextDisabled("double click: key, right click: type / delete");

	// The view: fitted to the keys unless the user zooms
	if (view.Fit)
	{
		float tmin = 0.0f, tmax = 1.0f, vmin = FLT_MAX, vmax = -FLT_MAX;
		for (int k = 0; k < curveCount; k++)
		{
			for (const Key& key : curves[k]->Keys)
			{
				tmin = std::min(tmin, key.Time);
				tmax = std::max(tmax, key.Time);
			}
			for (int i = 0; i <= 64; i++)
			{
				const Math::Vector4 v = curves[k]->Evaluate(tmin + (tmax - tmin) * i / 64.0f);
				for (int c = 0; c < info.Components; c++)
				{
					if (!view.Visible[c]) continue;
					vmin = std::min(vmin, C(v, c));
					vmax = std::max(vmax, C(v, c));
				}
			}
		}
		if (vmin > vmax) { vmin = 0.0f; vmax = 1.0f; }
		if (vmax - vmin < 1e-3f) { vmin -= 0.5f; vmax += 0.5f; }
		const float margin = (vmax - vmin) * 0.12f;
		view.TimeMin = tmin;
		view.TimeMax = tmax;
		view.ValueMin = vmin - margin;
		view.ValueMax = vmax + margin;
		view.Fit = false;
	}

	ImDrawList* draw = ImGui::GetWindowDrawList();
	const float fieldsHeight = ImGui::GetFrameHeightWithSpacing() * 2.2f;
	ImVec2 size = ImGui::GetContentRegionAvail();
	size.y = std::max(size.y - fieldsHeight, 80.0f);
	const float gradient = info.IsColor ? 16.0f : 0.0f;
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	if (info.IsColor)
	{
		GradientStrip(draw, origin, ImVec2(origin.x + size.x, origin.y + gradient - 2.0f), edited, view.TimeMin, view.TimeMax);
	}
	const ImVec2 a(origin.x, origin.y + gradient);
	const ImVec2 b(origin.x + size.x, origin.y + size.y);
	const float w = b.x - a.x, h = b.y - a.y;
	auto toScreen = [&](float t, float v) { return ImVec2(a.x + (t - view.TimeMin) / (view.TimeMax - view.TimeMin) * w, b.y - (v - view.ValueMin) / (view.ValueMax - view.ValueMin) * h); };
	auto toTime = [&](float x) { return view.TimeMin + (x - a.x) / w * (view.TimeMax - view.TimeMin); };
	auto toValue = [&](float y) { return view.ValueMin + (b.y - y) / h * (view.ValueMax - view.ValueMin); };

	ImGui::InvisibleButton("##CurveCanvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
	const bool hovered = ImGui::IsItemHovered();
	draw->PushClipRect(a, b, true);
	draw->AddRectFilled(a, b, IM_COL32(24, 24, 28, 255));
	// Grid
	const float timeStep = NiceStep(view.TimeMax - view.TimeMin, 8);
	for (float t = std::ceil(view.TimeMin / timeStep) * timeStep; t <= view.TimeMax + 1e-6f; t += timeStep)
	{
		const ImVec2 p = toScreen(t, 0.0f);
		draw->AddLine(ImVec2(p.x, a.y), ImVec2(p.x, b.y), IM_COL32(50, 50, 58, 255));
		char text[32];
		snprintf(text, sizeof(text), "%g", std::round(t * 1000.0f) / 1000.0f);
		draw->AddText(ImVec2(p.x + 2.0f, b.y - 14.0f), IM_COL32(120, 120, 130, 255), text);
	}
	const float valueStep = NiceStep(view.ValueMax - view.ValueMin, 6);
	for (float v = std::ceil(view.ValueMin / valueStep) * valueStep; v <= view.ValueMax + 1e-6f; v += valueStep)
	{
		const ImVec2 p = toScreen(0.0f, v);
		draw->AddLine(ImVec2(a.x, p.y), ImVec2(b.x, p.y), std::abs(v) < valueStep * 0.01f ? IM_COL32(80, 80, 90, 255) : IM_COL32(44, 44, 52, 255));
		char text[32];
		snprintf(text, sizeof(text), "%g", std::round(v * 1000.0f) / 1000.0f);
		draw->AddText(ImVec2(a.x + 2.0f, p.y - 14.0f), IM_COL32(120, 120, 130, 255), text);
	}
	// Curves
	for (int k = 0; k < curveCount; k++)
	{
		for (int c = 0; c < info.Components; c++)
		{
			if (!view.Visible[c]) continue;
			ImU32 color = info.Components == 1 ? IM_COL32(230, 200, 90, 255) : ComponentColors[c];
			if (k != view.Curve)
			{
				color = (color & 0x00FFFFFF) | 0x70000000;
			}
			ImVec2 last;
			const int steps = 160;
			for (int i = 0; i <= steps; i++)
			{
				const float t = view.TimeMin + (view.TimeMax - view.TimeMin) * i / steps;
				const ImVec2 p = toScreen(t, C(curves[k]->Evaluate(t), c));
				if (i > 0) draw->AddLine(last, p, color, k == view.Curve ? 2.0f : 1.0f);
				last = p;
			}
		}
	}

	// Keys of the edited curve
	const ImVec2 mouse = ImGui::GetIO().MousePos;
	int hoveredKey = -1, hoveredComponent = -1;
	for (int i = 0; i < static_cast<int>(edited.Keys.size()); i++)
	{
		for (int c = 0; c < info.Components; c++)
		{
			if (!view.Visible[c]) continue;
			const ImVec2 p = toScreen(edited.Keys[i].Time, C(edited.Keys[i].Value, c));
			const bool selected = view.Key == i && view.Component == c;
			draw->AddCircleFilled(p, selected ? 6.0f : 4.5f, selected ? IM_COL32(255, 255, 255, 255) : (info.Components == 1 ? IM_COL32(230, 200, 90, 255) : ComponentColors[c]));
			if (hovered && std::abs(mouse.x - p.x) < 7.0f && std::abs(mouse.y - p.y) < 7.0f)
			{
				hoveredKey = i;
				hoveredComponent = c;
			}
		}
	}
	// Tangent handles of the selected cubic key
	const float handleLength = 40.0f;
	ImVec2 handles[2];
	bool hasHandles = false;
	if (view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()) && edited.Keys[view.Key].Interpolation == Interp::Cubic)
	{
		const Key& key = edited.Keys[view.Key];
		const ImVec2 p = toScreen(key.Time, C(key.Value, view.Component));
		const float pixelsPerTime = w / (view.TimeMax - view.TimeMin);
		const float pixelsPerValue = h / (view.ValueMax - view.ValueMin);
		for (int side = 0; side < 2; side++)
		{
			const float slope = C(side == 0 ? key.ArriveTangent : key.LeaveTangent, view.Component);
			ImVec2 d(pixelsPerTime, -slope * pixelsPerValue);
			const float length = std::sqrt(d.x * d.x + d.y * d.y);
			d = ImVec2(d.x / length * handleLength, d.y / length * handleLength);
			handles[side] = side == 0 ? ImVec2(p.x - d.x, p.y - d.y) : ImVec2(p.x + d.x, p.y + d.y);
			draw->AddLine(p, handles[side], IM_COL32(200, 200, 200, 180));
			draw->AddCircle(handles[side], 4.0f, IM_COL32(255, 255, 255, 255));
		}
		hasHandles = true;
	}
	draw->PopClipRect();

	// Mouse: select / drag keys and handles, add keys, zoom and pan the view
	if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
	{
		view.Dragging = 0;
		if (hasHandles)
		{
			for (int side = 0; side < 2; side++)
			{
				if (std::abs(mouse.x - handles[side].x) < 6.0f && std::abs(mouse.y - handles[side].y) < 6.0f)
				{
					view.Dragging = 2 + side;
				}
			}
		}
		if (view.Dragging == 0 && hoveredKey >= 0)
		{
			view.Key = hoveredKey;
			view.Component = hoveredComponent;
			view.Dragging = 1;
		}
		else if (view.Dragging == 0)
		{
			view.Key = -1;
		}
	}
	if (view.Dragging != 0 && ImGui::IsMouseDown(ImGuiMouseButton_Left) && view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()))
	{
		Key& key = edited.Keys[view.Key];
		if (view.Dragging == 1)
		{
			// Time between its neighbours, value of the component that was grabbed
			const float low = view.Key > 0 ? edited.Keys[view.Key - 1].Time + 1e-4f : -FLT_MAX;
			const float high = view.Key + 1 < static_cast<int>(edited.Keys.size()) ? edited.Keys[view.Key + 1].Time - 1e-4f : FLT_MAX;
			key.Time = std::clamp(toTime(mouse.x), low, high);
			C(key.Value, view.Component) = toValue(mouse.y);
		}
		else
		{
			const float dt = toTime(mouse.x) - key.Time;
			const float dv = toValue(mouse.y) - C(key.Value, view.Component);
			if (std::abs(dt) > 1e-6f)
			{
				const float slope = dv / dt;
				C(key.ArriveTangent, view.Component) = slope;
				C(key.LeaveTangent, view.Component) = slope;
			}
		}
		edited.UpdateTangents();
		changed = true;
	}
	if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
	{
		view.Dragging = 0;
	}
	if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoveredKey < 0)
	{
		Key key;
		key.Time = toTime(mouse.x);
		key.Value = edited.Evaluate(key.Time);
		const int component = info.Components == 1 ? 0 : std::max(0, view.Component);
		C(key.Value, component) = toValue(mouse.y);
		key.Interpolation = Interp::Smooth;
		edited.Keys.push_back(key);
		edited.Sort();
		edited.UpdateTangents();
		for (int i = 0; i < static_cast<int>(edited.Keys.size()); i++)
		{
			if (edited.Keys[i].Time == key.Time) view.Key = i;
		}
		view.Component = component;
		changed = true;
	}
	if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hoveredKey >= 0)
	{
		view.Key = hoveredKey;
		view.Component = hoveredComponent;
		ImGui::OpenPopup("##KeyMenu");
	}
	if (ImGui::BeginPopup("##KeyMenu"))
	{
		if (view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()))
		{
			Key& key = edited.Keys[view.Key];
			for (int i = 0; i < static_cast<int>(Interp::Count); i++)
			{
				if (ImGui::MenuItem(InterpNames[i], nullptr, static_cast<int>(key.Interpolation) == i))
				{
					key.Interpolation = static_cast<Interp>(i);
					edited.UpdateTangents();
					changed = true;
				}
			}
			ImGui::Separator();
			if (ImGui::MenuItem("Delete", nullptr, false, edited.Keys.size() > 1))
			{
				edited.Keys.erase(edited.Keys.begin() + view.Key);
				view.Key = -1;
				edited.UpdateTangents();
				changed = true;
			}
		}
		ImGui::EndPopup();
	}
	if (hovered && ImGui::IsKeyPressed(ImGuiKey_Delete) && view.Key >= 0 && edited.Keys.size() > 1)
	{
		edited.Keys.erase(edited.Keys.begin() + view.Key);
		view.Key = -1;
		changed = true;
	}
	// Wheel zooms the values, Shift + wheel the time, middle drag pans
	if (hovered && ImGui::GetIO().MouseWheel != 0.0f)
	{
		const float factor = ImGui::GetIO().MouseWheel > 0.0f ? 0.85f : 1.0f / 0.85f;
		if (ImGui::GetIO().KeyShift)
		{
			const float t = toTime(mouse.x);
			view.TimeMin = t + (view.TimeMin - t) * factor;
			view.TimeMax = t + (view.TimeMax - t) * factor;
		}
		else
		{
			const float v = toValue(mouse.y);
			view.ValueMin = v + (view.ValueMin - v) * factor;
			view.ValueMax = v + (view.ValueMax - v) * factor;
		}
	}
	if (hovered && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
	{
		const ImVec2 delta = ImGui::GetIO().MouseDelta;
		const float dt = -delta.x / w * (view.TimeMax - view.TimeMin);
		const float dv = delta.y / h * (view.ValueMax - view.ValueMin);
		view.TimeMin += dt; view.TimeMax += dt;
		view.ValueMin += dv; view.ValueMax += dv;
	}

	// The selected key's numbers
	if (view.Key >= 0 && view.Key < static_cast<int>(edited.Keys.size()))
	{
		Key& key = edited.Keys[view.Key];
		ImGui::SetNextItemWidth(70.0f);
		if (ImGui::DragFloat("Time##Key", &key.Time, 0.005f))
		{
			edited.Sort();
			edited.UpdateTangents();
			changed = true;
		}
		ImGui::SameLine();
		ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - 110.0f, 80.0f));
		if (DragComponents("##KeyValue", key.Value, info.Components, info.IsColor))
		{
			edited.UpdateTangents();
			changed = true;
		}
		ImGui::SameLine();
		int interp = static_cast<int>(key.Interpolation);
		ImGui::SetNextItemWidth(90.0f);
		if (ImGui::Combo("##KeyInterp", &interp, InterpNames, static_cast<int>(Interp::Count)))
		{
			key.Interpolation = static_cast<Interp>(interp);
			edited.UpdateTangents();
			changed = true;
		}
	}
	else
	{
		ImGui::TextDisabled("Click a key to edit it");
	}
	return changed;
}
