#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "Editor/VFXPreview.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/CurveEditor.h"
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

#include <nlohmann/json.hpp>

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

}

TEST_SUITE("Editor.UI.VFX")
{
	TEST_CASE("The create menu's Effects submenu adds a preset's effect, making its asset once")
	{
		VFXEditor rig("UIVFXCreateMenu");
		HarnessEditor& editor = rig.Editor;
		REQUIRE(editor.Click("Hierarchy.Create"));
		REQUIRE(editor.Click("Create.Effects"));
		for (const char* preset : { "Fire", "Smoke", "Sparks", "Dust", "Empty" })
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
		CHECK(rig.Item("AssetInspector.Effect.Status").Text.find("Select an entity") != std::string::npos);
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
		const nlohmann::json added = editor.RunToCompletion("vfx.addPreset", { { "preset", "Sparks" } });
		const Entity sparks = editor.Context().GetActiveScene()->GetEntityByUUID(*UUIDFromJson(added["id"]));
		REQUIRE(sparks);
		editor.Context().ClearSelection();
		editor.Frames(2);
		CHECK_FALSE(UI::ItemProbe::Find("Viewport.VFX.Status").has_value());

		editor.Context().Select(sparks.GetUUID());
		REQUIRE(editor.FramesUntil([]() { return UI::ItemProbe::Find("Viewport.VFX.Pause").has_value(); }));
		const VFXPreview* preview = editor.Context().FindVFXPreview();
		REQUIRE(preview);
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
		REQUIRE(editor.Click("Viewport.VFX.Restart"));
		editor.Frames(2);
		// The click was the bar's: the view picked nothing through it.
		CHECK(editor.Context().GetPrimarySelection() == sparks);

		// Play All keeps the bar without a selection; off, the bar goes.
		REQUIRE(editor.Click("Viewport.VFX.All"));
		REQUIRE(editor.FramesUntil([&]() { return preview->GetPlayAll(); }));
		editor.Context().ClearSelection();
		editor.Frames(2);
		REQUIRE(editor.Click("Viewport.VFX.All"));
		REQUIRE(editor.FramesUntil([&]() { return !preview->GetPlayAll(); }));
		REQUIRE(editor.FramesUntil([]() { return !UI::ItemProbe::Find("Viewport.VFX.Status").has_value(); }));
	}
}
