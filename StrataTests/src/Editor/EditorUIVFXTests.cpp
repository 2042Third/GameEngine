#include <doctest/doctest.h>

#include "Editor/CommandJournal.h"
#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/VFXPreview.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/CurveEditor.h"
#include "UI/EditorPanelRegistry.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Math/ColorGradient.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/ParticleModules.h>
#include <Strata/VFX/ParticleSystemAsset.h>
#include <Strata/VFX/ParticleValues.h>
#include <Strata/VFX/VFXComponents.h>

#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <optional>
#include <variant>
#include <vector>
#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An editor with a new project, its windows drawn by the ImGui harness.
	struct VFXEditor
	{
		HarnessEditor Editor;

		explicit VFXEditor(const std::string& name, const ImGuiHarness::Specification& specification = {})
			: Editor(specification)
		{
			Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory(name) / "Game") }, { "name", "Game" } });
			Editor.Frames(2);
		}

		// An effect of the project made from a preset, shown in the Asset tab.
		AssetHandle InspectEffect(const std::string& preset)
		{
			const nlohmann::json created = Editor.RunToCompletion("vfx.create", { { "path", "Effects/" + preset }, { "preset", preset } });
			const AssetHandle effect = *UUIDFromJson(created["asset"]);
			REQUIRE(Editor.Context().SetInspectedAsset(effect));
			REQUIRE(Editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Emitter0").has_value(); }));
			return effect;
		}

		// The first emitter's color over life as a temperature cooling from 2100 K to 1200 K (the Fire preset's flames are a
		// gradient of those colors that also darkens).
		void SetTemperatureColor(AssetHandle effect)
		{
			Editor.RunToCompletion("vfx.set", { { "asset", UUIDToJson(effect) }, { "emitter", "0" }, { "module", "ColorOverLife" },
				{ "properties", { { "Color", { { "Temperature", { { "Curve", { { 0, 2100 }, { 1, 1200 } } } } } } } } } });
			Editor.Frames(1);
		}

		const ParticleSystemData& Data(AssetHandle effect)
		{
			const Ref<ParticleSystemAsset> loaded = Editor.Context().GetAssetManager()->PeekLoadedAsset<ParticleSystemAsset>(effect);
			REQUIRE(loaded);
			// The editor's frames keep the asset alive (it is the loaded one).
			return loaded->GetData();
		}

		// A field of the first emitter's module.
		const ParticleFieldValue& Field(AssetHandle effect, std::string_view module, std::string_view field)
		{
			const ParticleModuleDescriptor* descriptor = ParticleModuleRegistry::GetProcessRegistry().Find(module);
			REQUIRE(descriptor);
			const int32_t index = descriptor->FindField(field);
			REQUIRE(index >= 0);
			const ParticleModuleData* data = Data(effect).Emitters[0].FindModule(module);
			REQUIRE(data);
			return data->Fields[static_cast<size_t>(index)];
		}

		UI::ItemProbe::Item Item(std::string_view probe)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(probe);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(probe), " in the last frame");
			return *item;
		}

		ImVec2 Center(std::string_view probe) { return Item(probe).GetCenter(); }

		// Presses the left button at `from` and moves to `to` over frames; releases unless asked not to.
		void Drag(const ImVec2& from, const ImVec2& to, bool release = true)
		{
			Editor.Harness.MoveMouse(from);
			Editor.Frames(1);
			Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
			Editor.Frames(1);
			constexpr int c_Steps = 6;
			for (int i = 1; i <= c_Steps; ++i)
			{
				const float t = static_cast<float>(i) / static_cast<float>(c_Steps);
				Editor.Harness.MoveMouse(ImVec2(from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t));
				Editor.Frames(1);
			}
			if (release)
			{
				Editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
				Editor.Frames(1);
			}
		}

		size_t UndoCount() { return Editor.Context().GetUndoStack().GetPosition(); }
	};

	constexpr ImGuiHarness::Specification c_Large { ImVec2(1600.0f, 1400.0f), 1.0f };

	// The view a curve editor's probe reports: "N points, time a to b, values c to d".
	struct CurveView
	{
		float TimeBegin = 0.0f;
		float TimeEnd = 0.0f;
		float ValueBegin = 0.0f;
		float ValueEnd = 0.0f;
	};

	CurveView ReadCurveView(const std::string& text)
	{
		CurveView view;
		int points = 0;
		REQUIRE_MESSAGE(std::sscanf(text.c_str(), "%d points, time %f to %f, values %f to %f", &points, &view.TimeBegin, &view.TimeEnd, &view.ValueBegin,
			&view.ValueEnd) == 5, text);
		return view;
	}

}

TEST_SUITE("Editor.UI.VFX")
{
	TEST_CASE("The create menu's Effects submenu adds a preset's effect, making its asset once")
	{
		VFXEditor rig("UIVFXCreateMenu");
		HarnessEditor& editor = rig.Editor;
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Effects"));
		for (const char* preset : { "Fire", "Campfire", "Smoke", "Sparks", "Dust", "Empty" })
			CHECK(UI::ItemProbe::Find(std::string("Create.Effects.") + preset).has_value());
		REQUIRE(editor.Click("Create.Effects.Fire"));
		// The asset is written in the background first: the entity comes, selected, once it is.
		REQUIRE(editor.FramesUntil([&]() { return static_cast<bool>(editor.Context().GetPrimarySelection()); }));
		const Entity fire = editor.Context().GetPrimarySelection();
		REQUIRE(fire.HasComponent<ParticleSystemComponent>());
		CHECK(fire.GetName() == "Fire");
		const AssetHandle effect = fire.GetComponent<ParticleSystemComponent>().Effect;
		const std::optional<AssetMetadata> metadata = editor.Context().GetAssetManager()->GetMetadata(effect);
		REQUIRE(metadata.has_value());
		CHECK(metadata->Path == "Effects/Fire.stparticles");

		// The second one plays the same asset.
		editor.Context().ClearSelection();
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Effects"));
		REQUIRE(editor.Click("Create.Effects.Fire"));
		REQUIRE(editor.FramesUntil([&]() { return static_cast<bool>(editor.Context().GetPrimarySelection()); }));
		const Entity second = editor.Context().GetPrimarySelection();
		CHECK(second != fire);
		CHECK(second.GetComponent<ParticleSystemComponent>().Effect == effect);
	}

	TEST_CASE("The effect editor previews a dragged number and saves it once the drag ends: one undo step")
	{
		VFXEditor rig("UIVFXDrag", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		CHECK(rig.Item("AssetInspector.Effect.Status").Text.find("Place it in the scene") != std::string::npos);
		CHECK(rig.Item("AssetInspector.Effect.Users").Text == "No entity of this scene plays it.");
		CHECK_FALSE(rig.Item("AssetInspector.Effect.Play").Enabled);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		const float before = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min;
		const size_t steps = rig.UndoCount();
		const ImVec2 field = rig.Center("AssetInspector.Effect.Emitter0.Spawn.Rate");
		// While the button is held: the loaded effect follows, nothing is recorded.
		rig.Drag(field, ImVec2(field.x + 200.0f, field.y), false);
		const float dragged = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min;
		CHECK(dragged > before);
		CHECK(rig.UndoCount() == steps);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(2);
		CHECK(rig.UndoCount() == steps + 1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min == doctest::Approx(dragged));
		REQUIRE(editor.FramesUntil([&]() { return !editor.Context().HasSavesInFlight(); }));
		const std::optional<std::string> saved = FileSystem::ReadText(editor.Context().GetAssetManager()->GetAbsolutePath(effect));
		REQUIRE(saved.has_value());
		const nlohmann::json document = nlohmann::json::parse(*saved, nullptr, false);
		REQUIRE(document.contains("ParticleSystem"));
		const nlohmann::json& spawn = document["ParticleSystem"]["Emitters"][0]["Modules"][0];
		REQUIRE(spawn.value("Type", "") == "Spawn");
		CHECK(spawn["Rate"].get<float>() == doctest::Approx(dragged));

		REQUIRE(editor.Context().GetUndoStack().Undo());
		editor.Frames(1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min == doctest::Approx(before));
	}

	TEST_CASE("Ctrl+Z during the drag of an effect's number puts it back: no step, no command, the file unchanged")
	{
		VFXEditor rig("UIVFXDragCancel", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		const float before = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min;
		const size_t steps = rig.UndoCount();
		const std::filesystem::path file = editor.Context().GetAssetManager()->GetAbsolutePath(effect);
		const std::optional<std::string> saved = FileSystem::ReadText(file);
		REQUIRE(saved.has_value());
		// Held without having moved, then moved.
		for (const float distance : { 0.0f, 200.0f })
		{
			CAPTURE(distance);
			const uint64_t latest = editor.Context().GetJournal().GetLatestId();
			const ImVec2 field = rig.Center("AssetInspector.Effect.Emitter0.Spawn.Rate");
			rig.Drag(field, ImVec2(field.x + distance, field.y), false);
			editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			editor.Harness.SetKey(ImGuiKey_Z, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Z, false);
			editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			editor.Frames(1);
			CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min == before);
			editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
			editor.Frames(2);
			CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min == before);
			CHECK(rig.UndoCount() == steps);
			CHECK(editor.Context().GetJournal().GetLatestId() == latest);
			REQUIRE(editor.FramesUntil([&]() { return !editor.Context().HasSavesInFlight(); }));
			CHECK(FileSystem::ReadText(file) == saved);
		}
	}

	TEST_CASE("While the game plays, a dragged and a typed number of the effect editor are one step each, which Ctrl+Z takes back and Ctrl+Y redoes")
	{
		VFXEditor rig("UIVFXPlayUndo", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		editor.RunToCompletion("play.start", { { "build", false } });
		REQUIRE(editor.Context().IsPlaying());
		editor.Frames(2);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		auto rate = [&]() { return std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min; };
		auto chord = [&](ImGuiKey key)
		{
			editor.Harness.SetKey(ImGuiMod_Ctrl, true);
			editor.Harness.SetKey(key, true);
			editor.Frames(1);
			editor.Harness.SetKey(key, false);
			editor.Harness.SetKey(ImGuiMod_Ctrl, false);
			editor.Frames(2);
		};
		const float before = rate();
		const size_t steps = rig.UndoCount();

		const ImVec2 field = rig.Center("AssetInspector.Effect.Emitter0.Spawn.Rate");
		rig.Drag(field, ImVec2(field.x + 200.0f, field.y));
		editor.Frames(2);
		const float dragged = rate();
		CHECK(dragged > before);
		CHECK(rig.UndoCount() == steps + 1);
		const std::string dragName = editor.Context().GetUndoStack().GetUndoName();
		CHECK_MESSAGE(dragName.find("Rate") != std::string::npos, dragName);
		REQUIRE(editor.ReplaceText("AssetInspector.Effect.Emitter0.Spawn.Rate", "42"));
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		CHECK(rate() == doctest::Approx(42.0f));
		CHECK(rig.UndoCount() == steps + 2);
		CHECK(editor.Context().GetUndoStack().GetUndoName() == dragName);

		// The running game plays the loaded effect, which the steps replace at once.
		chord(ImGuiKey_Z);
		CHECK(rate() == doctest::Approx(dragged));
		chord(ImGuiKey_Z);
		CHECK(rate() == doctest::Approx(before));
		chord(ImGuiKey_Y);
		chord(ImGuiKey_Y);
		CHECK(rate() == doctest::Approx(42.0f));
		CHECK(rig.UndoCount() == steps + 2);
		CHECK_FALSE(editor.Context().IsSceneModified());
		editor.RunToCompletion("play.stop");
	}

	TEST_CASE("A drag the Asset tab stops showing is saved: one undo step")
	{
		VFXEditor rig("UIVFXPending", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		const size_t steps = rig.UndoCount();
		const ImVec2 field = rig.Center("AssetInspector.Effect.Emitter0.Spawn.Rate");
		rig.Drag(field, ImVec2(field.x + 150.0f, field.y), false);
		const float dragged = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min;
		editor.Context().SetInspectedAsset(UUID::Null());
		editor.Frames(2);
		CHECK(rig.UndoCount() == steps + 1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(1);
		CHECK(rig.UndoCount() == steps + 1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Min == doctest::Approx(dragged));
	}

	TEST_CASE("A number becomes a curve through its mode menu, and the curve editor's point drag is one undo step")
	{
		VFXEditor rig("UIVFXCurve", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode.Curve"));
		// What the click changed shows in the next frame.
		editor.Frames(1);
		REQUIRE(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Mode == ParticleValueMode::Curve);
		// The constant became a flat curve at its value.
		const FloatCurve flat = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve;
		REQUIRE(flat.GetPointCount() == 2);
		CHECK(flat.GetPoint(1).Value == doctest::Approx(10.0f));

		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Curve"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Point1").has_value(); }));
		const size_t steps = rig.UndoCount();
		const ImVec2 point = rig.Center("AssetInspector.Effect.Popup.Curve.Point1");
		rig.Drag(point, ImVec2(point.x, point.y - 60.0f));
		const FloatCurve raised = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve;
		REQUIRE(raised.GetPointCount() == 2);
		CHECK(raised.GetPoint(1).Value > 10.0f);
		CHECK(raised.GetPoint(0).Value == doctest::Approx(10.0f));
		CHECK(rig.UndoCount() == steps + 1);

		// Ctrl+click adds a point on the curve (the keymap's curve.addPoint); Delete removes the selected one.
		const UI::ItemProbe::Item canvas = rig.Item("AssetInspector.Effect.Popup.Curve");
		const ImVec2 start = rig.Center("AssetInspector.Effect.Popup.Curve.Point0");
		const ImVec2 middle((start.x + rig.Center("AssetInspector.Effect.Popup.Curve.Point1").x) * 0.5f, canvas.Min.y + (canvas.Max.y - canvas.Min.y) * 0.3f);
		editor.Harness.MoveMouse(middle);
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve.GetPointCount() == 3);
		CHECK(rig.UndoCount() == steps + 2);
		// Select the new point (a click without moving edits nothing), then delete it.
		const ImVec2 added = rig.Center("AssetInspector.Effect.Popup.Curve.Point1");
		rig.Drag(added, added);
		CHECK(rig.UndoCount() == steps + 2);
		editor.Harness.SetKey(ImGuiKey_Delete, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Delete, false);
		editor.Frames(1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve.GetPointCount() == 2);
		CHECK(rig.UndoCount() == steps + 3);
	}

	TEST_CASE("The Add Module menu lists what the emitter lacks, and modules and emitters are added and removed as commands do")
	{
		VFXEditor rig("UIVFXStructure", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.AddModule"));
		// The emitter has Spawn, Shape and Initial: those are not offered.
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Effect.Emitter0.AddModule.Spawn").has_value());
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.AddModule.ColorOverLife"));
		// What the click changed shows in the next frame.
		editor.Frames(1);
		REQUIRE(rig.Data(effect).Emitters[0].FindModule("ColorOverLife"));
		const size_t steps = rig.UndoCount();

		// Its color as a gradient, edited in the gradient editor: Ctrl+click on the color row adds a stop.
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode.Gradient"));
		// What the click changed shows in the next frame.
		editor.Frames(1);
		REQUIRE(std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color")).Mode == ParticleColorMode::Gradient);
		const size_t colorStops = std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color")).Gradient.GetColorStops().size();
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Gradient"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Gradient").has_value(); }));
		// The popup names the module as its card does, not by its type.
		CHECK(rig.Item("AssetInspector.Effect.Popup.Title").Text == "Color over Life: Color");
		const UI::ItemProbe::Item ramp = rig.Item("AssetInspector.Effect.Popup.Gradient");
		editor.Harness.MoveMouse(ImVec2(ramp.Min.x + (ramp.Max.x - ramp.Min.x) * 0.37f, ramp.Max.y - 3.0f));
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		CHECK(std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color")).Gradient.GetColorStops().size() == colorStops + 1);
		CHECK(rig.UndoCount() == steps + 2);
		REQUIRE(editor.Click("AssetInspector.Effect.Popup.Done"));
		editor.Frames(1);
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Effect.Popup.Gradient").has_value());

		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Remove"));
		// What the click changed shows in the next frame.
		editor.Frames(1);
		CHECK_FALSE(rig.Data(effect).Emitters[0].FindModule("ColorOverLife"));
		REQUIRE(editor.Click("AssetInspector.Effect.AddEmitter"));
		REQUIRE(editor.Click("AssetInspector.Effect.AddEmitter.Copy0"));
		// What the click changed shows in the next frame.
		editor.Frames(1);
		REQUIRE(rig.Data(effect).Emitters.size() == 2);
		CHECK(rig.Data(effect).Emitters[1].Name != rig.Data(effect).Emitters[0].Name);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Emitter1.Remove").has_value(); }));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter1.Remove"));
		CHECK(rig.Data(effect).Emitters.size() == 1);
		// The last emitter stays.
		editor.Frames(1);
		CHECK_FALSE(rig.Item("AssetInspector.Effect.Emitter0.Remove").Enabled);
		CHECK(rig.UndoCount() == steps + 5);
	}

	TEST_CASE("A temperature becomes the gradient of its blackbody colors, and a color of its first")
	{
		VFXEditor rig("UIVFXTemperature", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Fire");
		rig.SetTemperatureColor(effect);
		const ParticleColorValue flames = std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color"));
		REQUIRE(flames.Mode == ParticleColorMode::Temperature);
		REQUIRE(flames.Temperature.Mode == ParticleValueMode::Curve);
		const float start = flames.Temperature.Curve.Evaluate(0.0f);
		const float end = flames.Temperature.Curve.Evaluate(1.0f);

		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode.Gradient"));
		editor.Frames(1);
		const ParticleColorValue gradient = std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color"));
		REQUIRE(gradient.Mode == ParticleColorMode::Gradient);
		const std::vector<ColorGradient::ColorStop>& stops = gradient.Gradient.GetColorStops();
		REQUIRE(stops.size() > 2);
		const glm::vec3 first = BlackbodyColor(start);
		const glm::vec3 last = BlackbodyColor(end);
		CHECK(stops.front().Color.r == doctest::Approx(first.r));
		CHECK(stops.front().Color.b == doctest::Approx(first.b));
		CHECK(stops.back().Color.r == doctest::Approx(last.r));
		CHECK(stops.back().Color.g == doctest::Approx(last.g));
		// Flames are red: never the white a gradient of the tint alone would be.
		CHECK(stops.front().Color.r > stops.front().Color.b);

		// Undo returns the temperature; a plain color then takes the blackbody color at the start, times the tint.
		REQUIRE(editor.Context().GetUndoStack().Undo());
		editor.Frames(1);
		REQUIRE(std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color")).Mode == ParticleColorMode::Temperature);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Mode.Color"));
		editor.Frames(1);
		const ParticleColorValue plain = std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color"));
		REQUIRE(plain.Mode == ParticleColorMode::Color);
		CHECK(plain.Color.r == doctest::Approx(flames.Color.r * first.r));
		CHECK(plain.Color.b == doctest::Approx(flames.Color.b * first.b));
	}

	TEST_CASE("Curve presets start and end where they should")
	{
		const auto at = [](UI::CurvePreset preset, float t) { return UI::MakeCurvePreset(preset, 2.0f, 6.0f).Evaluate(t); };
		CHECK(at(UI::CurvePreset::LinearUp, 0.25f) == doctest::Approx(3.0f));
		CHECK(at(UI::CurvePreset::LinearDown, 0.25f) == doctest::Approx(5.0f));
		CHECK(at(UI::CurvePreset::EaseIn, 0.5f) == doctest::Approx(3.0f));    // 2 + 4 * 0.25
		CHECK(at(UI::CurvePreset::EaseOut, 0.5f) == doctest::Approx(5.0f));   // 2 + 4 * 0.75
		CHECK(at(UI::CurvePreset::EaseInOut, 0.5f) == doctest::Approx(4.0f));
		CHECK(at(UI::CurvePreset::Bell, 0.0f) == doctest::Approx(2.0f));
		CHECK(at(UI::CurvePreset::Bell, 0.5f) == doctest::Approx(6.0f));
		CHECK(at(UI::CurvePreset::Bell, 1.0f) == doctest::Approx(2.0f));
		for (uint8_t i = 0; i < static_cast<uint8_t>(UI::CurvePreset::Count); ++i)
			CHECK(std::string(UI::GetCurvePresetName(static_cast<UI::CurvePreset>(i))).size() > 0);
	}

	TEST_CASE("The Scene view's preview bar shows while an effect is previewed, runs vfx.preview and never picks through")
	{
		VFXEditor rig("UIVFXBar", c_Large);
		HarnessEditor& editor = rig.Editor;
		// No effect in the scene: no bar.
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.VFX.Status").has_value());
		const nlohmann::json added = editor.RunToCompletion("vfx.addPreset", { { "preset", "Sparks" } });
		const Entity sparks = editor.Context().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(added["id"]));
		REQUIRE(sparks);
		const VFXPreview* preview = editor.Context().FindVFXPreview();
		REQUIRE(preview);
		// Play All is on by default: the placed effect keeps playing, and the bar showing, with nothing selected.
		editor.Context().ClearSelection();
		CHECK(preview->GetPlayAll());
		REQUIRE(editor.FramesUntil([&]() { return preview->GetPreviewedCount() == 1 && UI::ItemProbe::Find("Viewport.VFX.Pause").has_value(); }));

		editor.Context().Select(sparks.GetUUID());
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.VFX.Pause").has_value(); }));
		CHECK(rig.Item("Viewport.VFX.Status").Text.find("1 effect") != std::string::npos);
		REQUIRE(editor.Click("Viewport.VFX.Pause"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Paused; }));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.VFX.Play").has_value(); }));
		REQUIRE(editor.Click("Viewport.VFX.Play"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Playing; }));
		REQUIRE(editor.Click("Viewport.VFX.Bounds"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetShowBounds(); }));
		REQUIRE(editor.Click("Viewport.VFX.Speed"));
		REQUIRE(editor.Click("Viewport.VFX.Speed.4"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetSpeed() == doctest::Approx(2.0f); }));
		REQUIRE(editor.FramesUntil([&]() { return !preview->GetStatus().empty() && preview->GetStatus()[0].Time > 0.5; }));
		const double before = preview->GetStatus()[0].Time;
		REQUIRE(editor.Click("Viewport.VFX.Restart"));
		REQUIRE(editor.FramesUntil([&]() { return !preview->GetStatus().empty() && preview->GetStatus()[0].Time < before; }));
		// The click was the bar's: the view picked nothing through it.
		CHECK(editor.Context().GetPrimarySelection() == sparks);
		REQUIRE(editor.Click("Viewport.VFX.Stop"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Stopped; }));
		CHECK(preview->GetStatus()[0].InstanceState == ParticleInstanceState::Stopped);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.VFX.Play").has_value(); }));
		REQUIRE(editor.Click("Viewport.VFX.Play"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Playing; }));

		// Play All off without a selection: nothing plays, and the bar stays so that Play All can be turned on again.
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(editor.Click("Viewport.VFX.All"));
		REQUIRE(editor.FramesUntil([&]() { return !preview->GetPlayAll() && preview->GetPreviewedCount() == 0; }));
		editor.Frames(2);
		REQUIRE(UI::ItemProbe::Find("Viewport.VFX.All").has_value());
		REQUIRE(editor.Click("Viewport.VFX.All"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetPlayAll() && preview->GetPreviewedCount() == 1; }));
	}

	TEST_CASE("The Content Browser's New menu makes a fresh effect from a preset, selected and renamed in place")
	{
		VFXEditor rig("UIVFXNewEffect", c_Large);
		HarnessEditor& editor = rig.Editor;
		std::vector<std::string> paths;
		for (int i = 0; i < 2; ++i)
		{
			REQUIRE(editor.Click("ContentBrowser.New"));
			REQUIRE(editor.Click("ContentBrowser.New.Effect"));
			for (const char* preset : { "Empty", "Fire", "Campfire", "Smoke", "Sparks", "Dust" })
				CHECK(UI::ItemProbe::Find(std::string("ContentBrowser.New.Effect.") + preset).has_value());
			// Empty comes first, above the presets.
			CHECK(UI::ItemProbe::Find("ContentBrowser.New.Effect.Empty")->Min.y < UI::ItemProbe::Find("ContentBrowser.New.Effect.Fire")->Min.y);
			const AssetHandle before = editor.Context().GetInspectedAsset();
			REQUIRE(editor.Click("ContentBrowser.New.Effect.Fire"));
			// Written in the background first: shown in the Asset tab once it is.
			REQUIRE(editor.FramesUntil([&]() { return editor.Context().GetInspectedAsset().IsValid() && editor.Context().GetInspectedAsset() != before; }));
			const std::optional<AssetMetadata> metadata = editor.Context().GetAssetManager()->GetMetadata(editor.Context().GetInspectedAsset());
			REQUIRE(metadata.has_value());
			paths.push_back(metadata->Path);
			CHECK(metadata->Type == AssetType::ParticleSystem);
			// Its name is being edited, as a new material's is.
			editor.Harness.SetKey(ImGuiKey_Escape, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Escape, false);
			editor.Frames(1);
		}
		// Each is its own (a free name in the open folder); the journal shows the person's commands.
		CHECK(paths[0] == "Fire.stparticles");
		CHECK(paths[1] != paths[0]);
		CHECK(paths[1].starts_with("Fire"));
		CHECK(paths[1].find('/') == std::string::npos);
		size_t creates = 0;
		for (const CommandJournalEntry& entry : editor.Context().GetJournal().GetEntries())
		{
			if (entry.Command == "vfx.create")
			{
				CHECK(entry.Source == CommandSource::UI);
				++creates;
			}
		}
		CHECK(creates == 2);
	}

	TEST_CASE("The effect editor names fields in words, says who plays the effect, and its Play previews them")
	{
		VFXEditor rig("UIVFXHeader", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Fire");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		editor.Frames(1);
		CHECK(rig.Item("AssetInspector.Effect.Emitter0.Spawn.RateOverDistance.Label").Text.find("Rate Over Distance") != std::string::npos);
		CHECK(rig.Item("AssetInspector.Effect.Emitter0.Spawn").Text.find("/s") != std::string::npos);
		// Fire's distance rate is 0 and its flames have no bursts: zero numbers and empty lists say nothing in a summary.
		CHECK(rig.Item("AssetInspector.Effect.Emitter0.Spawn").Text.find("Distance") == std::string::npos);
		CHECK(rig.Item("AssetInspector.Effect.Emitter0.Spawn").Text.find("burst") == std::string::npos);

		// Two entities play it (the preset's asset is reused while unchanged): with Play All off, Play previews both without a
		// selection.
		editor.RunToCompletion("vfx.preview", { { "all", false } });
		editor.RunToCompletion("vfx.addPreset", { { "preset", "Fire" } });
		editor.RunToCompletion("vfx.addPreset", { { "preset", "Fire" }, { "translation", { 3, 0, 0 } } });
		editor.Context().ClearSelection();
		REQUIRE(editor.Context().SetInspectedAsset(effect));
		REQUIRE(editor.FramesUntil([&]() { return rig.Item("AssetInspector.Effect.Users").Text.find("2 entities") != std::string::npos; }));
		CHECK(rig.Item("AssetInspector.Effect.Play").Enabled);
		REQUIRE(editor.Click("AssetInspector.Effect.Play"));
		const VFXPreview* preview = editor.Context().FindVFXPreview();
		REQUIRE(preview);
		REQUIRE(editor.FramesUntil([&]() { return preview->GetPreviewedCount() == 2 && preview->GetState() == VFXPreview::State::Playing; }));
		REQUIRE(editor.FramesUntil([&]() { return rig.Item("AssetInspector.Effect.Status").Text.find("2 previewed") != std::string::npos; }));
		// One button plays and pauses.
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Pause").has_value(); }));
		CHECK_FALSE(UI::ItemProbe::Find("AssetInspector.Effect.Play").has_value());
		REQUIRE(editor.Click("AssetInspector.Effect.Pause"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Paused; }));
		REQUIRE(editor.Click("AssetInspector.Effect.Stop"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetState() == VFXPreview::State::Stopped; }));

		// A temperature shows its color and unit.
		rig.SetTemperatureColor(effect);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife"));
		editor.Frames(1);
		CHECK(UI::ItemProbe::Find("AssetInspector.Effect.Emitter0.ColorOverLife.Color.TemperatureLabel.Label").has_value());
		CHECK(UI::ItemProbe::Find("AssetInspector.Effect.Emitter0.ColorOverLife.Color.TintLabel.Label").has_value());
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Temperature.Curve"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Point0").has_value(); }));
		CHECK(UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Hint").has_value());
	}

	TEST_CASE("A curve point's value is typed, keys typed into it never edit the curve, and the edit is the person's vfx.set")
	{
		VFXEditor rig("UIVFXCurveFields", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode.Curve"));
		editor.Frames(1);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Curve"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Point1").has_value(); }));
		// Selected by a click (no move edits nothing): its fields show.
		const ImVec2 point = rig.Center("AssetInspector.Effect.Popup.Curve.Point1");
		rig.Drag(point, point);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Value").has_value(); }));
		const size_t steps = rig.UndoCount();

		REQUIRE(editor.ReplaceText("AssetInspector.Effect.Popup.Curve.Value", "25"));
		// The mouse over the canvas while the field takes typing: Delete is the field's (at the text's end it deletes nothing),
		// not the curve's.
		editor.Harness.MoveMouse(rig.Center("AssetInspector.Effect.Popup.Curve"));
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Delete, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Delete, false);
		editor.Frames(1);
		CHECK(std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve.GetPointCount() == 2);
		editor.Harness.SetKey(ImGuiKey_Enter, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_Enter, false);
		editor.Frames(2);
		const FloatCurve typed = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve;
		REQUIRE(typed.GetPointCount() == 2);
		CHECK(typed.GetPoint(1).Value == doctest::Approx(25.0f));
		CHECK(rig.UndoCount() == steps + 1);
		const CommandJournalEntry& last = editor.Context().GetJournal().GetEntries().back();
		CHECK(last.Command == "vfx.set");
		CHECK(last.Source == CommandSource::UI);
	}

	TEST_CASE("A playing effect preview keeps the editor at its busy frame rate, and a paused one lets it idle")
	{
		VFXEditor rig("UIVFXBusy", c_Large);
		HarnessEditor& editor = rig.Editor;
		REQUIRE(editor.Layer->IsThrottlingEnabled());
		const nlohmann::json added = editor.RunToCompletion("vfx.addPreset", { { "preset", "Smoke" } });
		editor.Context().Select(*UUIDFromJson(added["id"]));
		const VFXPreview* preview = editor.Context().FindVFXPreview();
		REQUIRE(preview);
		REQUIRE(editor.FramesUntil([&]() { return preview->GetPreviewedCount() == 1 && preview->IsAnimating(); }));
		editor.Frames(3, 1.0f);
		CHECK_FALSE(editor.Layer->IsIdle());
		// Play All plays it with nothing selected too, and so keeps the editor busy (Pause on the bar lets it idle).
		editor.Context().ClearSelection();
		editor.Frames(3, 1.0f);
		CHECK(preview->IsAnimating());
		CHECK_FALSE(editor.Layer->IsIdle());

		editor.RunToCompletion("vfx.preview", { { "action", "pause" } });
		CHECK_FALSE(preview->IsAnimating());
		editor.Frames(3, 1.0f);
		CHECK(editor.Layer->IsIdle());
	}

	TEST_CASE("A narrow Scene view keeps the preview bar's play buttons, dropping the status and labels first")
	{
		VFXEditor rig("UIVFXNarrowBar", ImGuiHarness::Specification { ImVec2(760.0f, 700.0f), 1.0f });
		HarnessEditor& editor = rig.Editor;
		const nlohmann::json added = editor.RunToCompletion("vfx.addPreset", { { "preset", "Sparks" } });
		editor.Context().Select(*UUIDFromJson(added["id"]));
		// Play All already shows the bar: wait for the frame that draws the selection's Edit.
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.VFX.Edit").has_value(); }));
		CHECK(UI::ItemProbe::Find("Viewport.VFX.Pause").has_value());
		CHECK(UI::ItemProbe::Find("Viewport.VFX.Restart").has_value());
		CHECK(UI::ItemProbe::Find("Viewport.VFX.Stop").has_value());
		// The selection's effect opens in the Asset tab from the bar.
		REQUIRE(editor.Click("Viewport.VFX.Edit"));
		CHECK(editor.Context().GetInspectedAsset() == *UUIDFromJson(added["asset"]));
	}

	TEST_CASE("The Inspector shows a Particle System, whose Effect row opens the effect in the Asset tab")
	{
		VFXEditor rig("UIVFXInspectorEdit", c_Large);
		HarnessEditor& editor = rig.Editor;
		const nlohmann::json added = editor.RunToCompletion("vfx.addPreset", { { "preset", "Fire" } });
		const UUID entity = *UUIDFromJson(added["id"]);
		editor.Context().Select(entity);
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Inspector.ParticleSystem.Effect.Edit").has_value(); }));
		CHECK(UI::ItemProbe::Find("Inspector.ParticleSystem.SimulationSpeed").has_value());
		CHECK(UI::ItemProbe::Find("Inspector.ParticleSystem.Effect.Edit")->Enabled);
		REQUIRE(editor.Click("Inspector.ParticleSystem.Effect.Edit"));
		CHECK(editor.Context().GetInspectedAsset() == *UUIDFromJson(added["asset"]));
		// The Asset tab, which shares the Inspector's place, comes forward although the click focused the Inspector.
		EditorPanelRegistry& panels = editor.Layer->GetPanels();
		editor.Frames(3);
		CHECK(panels.GetShownWindowRect(EditorPanels::c_AssetInspector).has_value());
		CHECK_FALSE(panels.GetShownWindowRect(EditorPanels::c_Inspector).has_value());
		// Back to the entities: the Inspector comes forward the same way.
		REQUIRE(editor.Context().SetInspectedAsset(UUID::Null()));
		editor.Frames(3);
		CHECK(panels.GetShownWindowRect(EditorPanels::c_Inspector).has_value());

		const auto editEnabled = []()
		{
			const std::optional<UI::ItemProbe::Item> edit = UI::ItemProbe::Find("Inspector.ParticleSystem.Effect.Edit");
			return edit ? std::optional<bool>(edit->Enabled) : std::nullopt;
		};
		// Two entities playing different effects: which one Edit would open is unclear, so it is off.
		const nlohmann::json smoke = editor.RunToCompletion("vfx.addPreset", { { "preset", "Smoke" } });
		editor.Context().Select(entity);
		editor.Context().Select(*UUIDFromJson(smoke["id"]), true);
		REQUIRE(editor.FramesUntil([&]() { return editEnabled() == std::optional<bool>(false); }));
		editor.Context().Select(entity);
		REQUIRE(editor.FramesUntil([&]() { return editEnabled() == std::optional<bool>(true); }));

		// An effect the project does not have (deleted, or a scene from elsewhere naming it) has nothing to open.
		{
			Entity made = editor.Context().GetEditScene()->GetEntityByUUID(entity);
			REQUIRE(made);
			made.GetComponent<ParticleSystemComponent>().Effect = UUID(0x7E57AB5E17000002ull);
			made.MarkModified<ParticleSystemComponent>();
		}
		REQUIRE(editor.FramesUntil([&]() { return editEnabled() == std::optional<bool>(false); }));

		// Without an effect there is nothing to open.
		editor.Run("component.set", { { "entities", { UUIDToJson(entity) } }, { "component", "ParticleSystem" }, { "values", { { "Effect", nullptr } } } });
		REQUIRE(editor.FramesUntil([&]() { return editEnabled() == std::optional<bool>(false); }));
	}

	TEST_CASE("The curve editor zooms, pans and frames its view, and the mode menu's presets shape the curve")
	{
		VFXEditor rig("UIVFXCurveView", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode.Curve"));
		editor.Frames(1);

		// A preset from the mode menu: one step, the bell between the field's range.
		const size_t steps = rig.UndoCount();
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode.Presets"));
		REQUIRE(editor.Click(fmt::format("AssetInspector.Effect.Emitter0.Spawn.Rate.Mode.Preset{}", static_cast<int>(UI::CurvePreset::Bell))));
		editor.Frames(1);
		const FloatCurve bell = std::get<ParticleValue>(rig.Field(effect, "Spawn", "Rate")).Curve;
		CHECK(bell.Evaluate(0.5f) > bell.Evaluate(0.0f));
		CHECK(bell.Evaluate(0.0f) == doctest::Approx(bell.Evaluate(1.0f)));
		CHECK(rig.UndoCount() == steps + 1);

		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn.Rate.Curve"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Curve.Point1").has_value(); }));
		editor.Frames(2);
		const auto view = [&]() { return ReadCurveView(rig.Item("AssetInspector.Effect.Popup.Curve").Text); };
		const ImVec2 center = rig.Center("AssetInspector.Effect.Popup.Curve");
		editor.Harness.MoveMouse(center);
		editor.Frames(1);
		const CurveView framed = view();
		const auto wheel = [&](ImGuiKey modifier)
		{
			if (modifier != ImGuiKey_None)
				editor.Harness.SetKey(modifier, true);
			editor.Frames(1);
			editor.Harness.ScrollMouse(1.0f);
			editor.Frames(1);
			if (modifier != ImGuiKey_None)
				editor.Harness.SetKey(modifier, false);
			editor.Frames(1);
			return view();
		};
		// The wheel zooms both axes, Ctrl+wheel only the time, Alt+wheel only the values.
		const CurveView zoomed = wheel(ImGuiKey_None);
		CHECK(zoomed.TimeEnd - zoomed.TimeBegin < framed.TimeEnd - framed.TimeBegin);
		CHECK(zoomed.ValueEnd - zoomed.ValueBegin < framed.ValueEnd - framed.ValueBegin);
		const CurveView timeOnly = wheel(ImGuiMod_Ctrl);
		CHECK(timeOnly.TimeEnd - timeOnly.TimeBegin < zoomed.TimeEnd - zoomed.TimeBegin);
		CHECK(timeOnly.ValueEnd - timeOnly.ValueBegin == doctest::Approx(zoomed.ValueEnd - zoomed.ValueBegin));
		const CurveView valuesOnly = wheel(ImGuiMod_Alt);
		CHECK(valuesOnly.TimeEnd - valuesOnly.TimeBegin == doctest::Approx(timeOnly.TimeEnd - timeOnly.TimeBegin));
		CHECK(valuesOnly.ValueEnd - valuesOnly.ValueBegin < timeOnly.ValueEnd - timeOnly.ValueBegin);

		// A middle drag to the right shows earlier times; F frames every point again. Neither is an edit.
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, true);
		editor.Frames(1);
		for (int i = 1; i <= 4; ++i)
		{
			editor.Harness.MoveMouse(ImVec2(center.x + 20.0f * static_cast<float>(i), center.y));
			editor.Frames(1);
		}
		editor.Harness.SetMouseButton(ImGuiMouseButton_Middle, false);
		editor.Frames(1);
		const CurveView panned = view();
		CHECK(panned.TimeBegin < valuesOnly.TimeBegin);
		CHECK(panned.TimeEnd - panned.TimeBegin == doctest::Approx(valuesOnly.TimeEnd - valuesOnly.TimeBegin));
		editor.Harness.SetKey(ImGuiKey_F, true);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiKey_F, false);
		editor.Frames(2);
		const CurveView again = view();
		CHECK(again.TimeBegin <= 0.0f);
		CHECK(again.TimeEnd >= 1.0f);
		CHECK(again.ValueEnd >= bell.Evaluate(0.5f));
		CHECK(rig.UndoCount() == steps + 1);
	}

	TEST_CASE("The gradient editor moves a stop past its neighbour, deletes stops down to the last and adds alphas")
	{
		VFXEditor rig("UIVFXGradientEdits", c_Large);
		HarnessEditor& editor = rig.Editor;
		const AssetHandle effect = rig.InspectEffect("Empty");
		editor.RunToCompletion("vfx.addModule", { { "asset", UUIDToJson(effect) }, { "emitter", "Emitter" }, { "module", "ColorOverLife" } });
		editor.RunToCompletion("vfx.set", { { "asset", UUIDToJson(effect) }, { "emitter", "Emitter" }, { "module", "ColorOverLife" },
			{ "properties", { { "Color", { { "Color", { 1, 1, 1, 1 } },
				{ "Gradient", { { "Colors", { { 0, 1, 0, 0 }, { 0.5, 0, 1, 0 }, { 1, 0, 0, 1 } } }, { "Alphas", { { 0, 1 }, { 1, 0 } } } } } } } } } });
		editor.Frames(1);
		const auto gradient = [&]() { return std::get<ParticleColorValue>(rig.Field(effect, "ColorOverLife", "Color")).Gradient; };
		REQUIRE(gradient().GetColorStops().size() == 3);
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife"));
		REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.ColorOverLife.Color.Gradient"));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Popup.Gradient.Color0").has_value(); }));
		editor.Frames(2);
		CHECK(rig.Item("AssetInspector.Effect.Popup.Gradient.Hint").Text.find("Drag a stop") != std::string::npos);
		const size_t steps = rig.UndoCount();

		// The red stop dragged from 0 past the green one at 0.5: sorted again, red at the drop, one step.
		const UI::ItemProbe::Item ramp = rig.Item("AssetInspector.Effect.Popup.Gradient");
		const ImVec2 red = rig.Center("AssetInspector.Effect.Popup.Gradient.Color0");
		const ImVec2 blue = rig.Center("AssetInspector.Effect.Popup.Gradient.Color2");
		rig.Drag(red, ImVec2(red.x + (blue.x - red.x) * 0.75f, red.y));
		const std::vector<ColorGradient::ColorStop> moved = gradient().GetColorStops();
		REQUIRE(moved.size() == 3);
		CHECK(moved[0].Position == doctest::Approx(0.5f));
		CHECK(moved[0].Color.g == doctest::Approx(1.0f));
		CHECK(moved[1].Position == doctest::Approx(0.75f).epsilon(0.03));
		CHECK(moved[1].Color.r == doctest::Approx(1.0f));
		CHECK(rig.UndoCount() == steps + 1);

		// Delete removes the selected stop (the moved one), each a step, and the last one stays.
		const auto pressDelete = [&]()
		{
			editor.Harness.SetKey(ImGuiKey_Delete, true);
			editor.Frames(1);
			editor.Harness.SetKey(ImGuiKey_Delete, false);
			editor.Frames(1);
		};
		pressDelete();
		CHECK(gradient().GetColorStops().size() == 2);
		CHECK(rig.UndoCount() == steps + 2);
		const ImVec2 first = rig.Center("AssetInspector.Effect.Popup.Gradient.Color0");
		rig.Drag(first, first);
		pressDelete();
		CHECK(gradient().GetColorStops().size() == 1);
		const ImVec2 last = rig.Center("AssetInspector.Effect.Popup.Gradient.Color0");
		rig.Drag(last, last);
		pressDelete();
		CHECK(gradient().GetColorStops().size() == 1);
		CHECK(rig.UndoCount() == steps + 3);

		// Ctrl+click above the bar adds an alpha stop at the gradient's alpha there.
		editor.Harness.MoveMouse(ImVec2(ramp.Min.x + (ramp.Max.x - ramp.Min.x) * 0.4f, ramp.Min.y + 3.0f));
		editor.Harness.SetKey(ImGuiMod_Ctrl, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, true);
		editor.Frames(1);
		editor.Harness.SetMouseButton(ImGuiMouseButton_Left, false);
		editor.Frames(1);
		editor.Harness.SetKey(ImGuiMod_Ctrl, false);
		editor.Frames(1);
		const std::vector<ColorGradient::AlphaStop> alphas = gradient().GetAlphaStops();
		REQUIRE(alphas.size() == 3);
		CHECK(alphas[1].Alpha == doctest::Approx(0.6f).epsilon(0.1));
		CHECK(rig.UndoCount() == steps + 4);
	}

	TEST_CASE("Every module and field of the feature effect draws, and drawing it edits nothing")
	{
		// The feature project's effect (every module type and value kind), copied into a new project through its content.
		VFXEditor rig("UIVFXFeatureEffect", c_Large);
		HarnessEditor& editor = rig.Editor;
		const std::optional<std::string> text = FileSystem::ReadText(FileSystem::FromUTF8(STRATA_FEATURE_TEST_DIR) / "Assets" / "Effects" / "Feature.stparticles");
		REQUIRE(text.has_value());
		const nlohmann::json document = nlohmann::json::parse(*text, nullptr, false);
		REQUIRE(document.contains("ParticleSystem"));
		const nlohmann::json created = editor.RunToCompletion("vfx.create", { { "path", "Effects/Feature" }, { "content", document["ParticleSystem"] } });
		const AssetHandle effect = *UUIDFromJson(created["asset"]);
		const nlohmann::json described = editor.RunToCompletion("vfx.get", { { "asset", created["asset"] } });
		REQUIRE(editor.Context().SetInspectedAsset(effect));
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("AssetInspector.Effect.Emitter0").has_value(); }));
		const size_t steps = editor.Context().GetUndoStack().GetPosition();
		const ParticleModuleRegistry& registry = ParticleModuleRegistry::GetProcessRegistry();
		const nlohmann::json& emitters = described["content"]["Emitters"];
		REQUIRE(emitters.size() >= 4);
		for (size_t emitter = 0; emitter < emitters.size(); ++emitter)
		{
			for (const nlohmann::json& module : emitters[emitter]["Modules"])
			{
				const std::string type = module["Type"].get<std::string>();
				CAPTURE(type);
				const std::string section = fmt::format("AssetInspector.Effect.Emitter{}.{}", emitter, type);
				REQUIRE(editor.FramesUntil([&]() { return UI::ItemProbe::Find(section).has_value(); }));
				const ParticleModuleDescriptor* descriptor = registry.Find(type);
				REQUIRE(descriptor);
				REQUIRE_FALSE(descriptor->Fields.empty());
				// A field has a probe once its section is open (a list's heading, a widget or a label).
				const auto drawn = [&](const ParticleFieldDescriptor& field)
				{
					const std::string probe = fmt::format("{}.{}", section, field.Name);
					return UI::ItemProbe::Find(probe).has_value() || UI::ItemProbe::Find(probe + ".Label").has_value();
				};
				// Scrolled to the top of the Asset tab (a table out of sight draws no rows), then clicked near the header's left
				// end: its summary and buttons sit at its right.
				ImGuiWindow* panel = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
				REQUIRE(panel);
				ImGui::SetScrollY(panel, panel->Scroll.y + UI::ItemProbe::Find(section)->Min.y - panel->InnerRect.Min.y - ImGui::GetFontSize());
				editor.Frames(2);
				const auto toggle = [&]()
				{
					const UI::ItemProbe::Item header = *UI::ItemProbe::Find(section);
					editor.ClickAt(ImVec2(header.Min.x + ImGui::GetFontSize() * 2.0f, header.GetCenter().y));
					editor.Frames(1);
				};
				if (!drawn(descriptor->Fields.front()))
					toggle();
				for (const ParticleFieldDescriptor& field : descriptor->Fields)
				{
					CAPTURE(field.Name);
					CHECK(drawn(field));
				}
				// Closed again, so the cards below stay near the top.
				toggle();
			}
		}
		CHECK(editor.Context().GetUndoStack().GetPosition() == steps);
		CHECK(editor.RunToCompletion("vfx.get", { { "asset", created["asset"] } })["saved"] == true);
	}
}

TEST_SUITE("Editor.UI.Daily.Effects")
{
	TEST_CASE("At the Asset tab widths of 1280, 1920 and 2560 wide windows the effect editor's header and fields stay in the panel")
	{
		for (const float width : { 1280.0f, 1920.0f, 2560.0f })
		{
			CAPTURE(width);
			VFXEditor rig("UIVFXDaily", { ImVec2(width, std::round(width * 9.0f / 16.0f)), 1.0f });
			HarnessEditor& editor = rig.Editor;
			rig.InspectEffect("Fire");
			REQUIRE(editor.Click("AssetInspector.Effect.Emitter0.Spawn"));
			editor.Frames(2);
			ImGuiWindow* panel = editor.FindPanelWindow(EditorPanels::c_AssetInspector);
			REQUIRE(panel);
			const float right = panel->InnerRect.Max.x + 0.5f;
			const float left = panel->InnerRect.Min.x - 0.5f;
			for (const char* probe : { "AssetInspector.Effect.Status", "AssetInspector.Effect.Users", "AssetInspector.Effect.Emitter0.Spawn.Rate",
					 "AssetInspector.Effect.Emitter0.Spawn.Rate.Label" })
			{
				CAPTURE(probe);
				const UI::ItemProbe::Item item = rig.Item(probe);
				CHECK(item.Min.x >= left);
				CHECK(item.Max.x <= right);
				CHECK(item.Max.x > item.Min.x);
			}
			CHECK(rig.Item("AssetInspector.Effect.Emitter0.Spawn.Rate.Label").Text.find("Rate") != std::string::npos);
		}
	}
}
