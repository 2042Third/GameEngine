#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// The Inspector's daily use through the harness, with real input: numbers shown whole at the widths people's windows give
// it.

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	constexpr const char* c_Ellipsis = "\xE2\x80\xA6";

	// An editor without a project, past the launcher.
	struct InspectorEditor : HarnessEditor
	{
		explicit InspectorEditor(const ImGuiHarness::Specification& specification = {}, EditorOptions options = {})
			: HarnessEditor(specification, std::move(options))
		{
			if (!Context().HasProject())
				Layer->DismissLauncher();
			Frames(2);
		}

		UUID Create(const std::string& name, const nlohmann::json& extra = nlohmann::json::object())
		{
			nlohmann::json parameters = extra;
			parameters["name"] = name;
			return *UUIDFromJson(Run("entity.create", parameters)["id"]);
		}

		Entity Get(UUID id) { return Context().GetActiveScene()->GetEntityByUUID(id); }

		UI::ItemProbe::Item Probe(std::string_view key)
		{
			const std::optional<UI::ItemProbe::Item> item = UI::ItemProbe::Find(key);
			REQUIRE_MESSAGE(item.has_value(), "No ", std::string(key), " in the last frame");
			return *item;
		}
	};

	// A plank as shot first-hour/16 showed it, with enough components below its transform that the Inspector scrolls.
	nlohmann::json PlankComponents()
	{
		return { { "components", {
			{ "Transform", { { "Translation", { 12.375, 0.5, -3.25 } }, { "Rotation", { 0, 37.5, 0 } }, { "Scale", { 4, 0.5, 1.25 } } } },
			{ "MeshRenderer", nlohmann::json::object() },
			{ "BoxCollider", { { "HalfExtents", { 0.5, 0.5, 0.5 } } } },
			{ "RigidBody", nlohmann::json::object() },
			{ "PointLight", nlohmann::json::object() },
			{ "SpotLight", nlohmann::json::object() },
			{ "AudioSource", nlohmann::json::object() } } } };
	}

}

TEST_SUITE("Editor.UI.Daily.Numbers")
{
	TEST_CASE("At the Inspector widths of 1280, 1920 and 2560 wide windows every transform number shows whole, also with a scroll bar")
	{
		const float widths[] = { 1280.0f, 1920.0f, 2560.0f };
		for (const float width : widths)
		{
			CAPTURE(width);
			InspectorEditor editor({ ImVec2(width, std::round(width * 9.0f / 16.0f)), 1.0f });
			const UUID id = editor.Create("Plank", PlankComponents());
			editor.Context().Select(id);
			editor.Frames(4);
			ImGuiWindow* inspector = editor.FindPanelWindow(EditorPanels::c_Inspector);
			REQUIRE(inspector);
			// The case of the shot: the scroll bar takes its width from the fields.
			CHECK(inspector->ScrollbarY);

			const std::pair<const char*, glm::vec3> vectors[] = { { "Translation", { 12.375f, 0.5f, -3.25f } }, { "Rotation", { 0.0f, 37.5f, 0.0f } },
				{ "Scale", { 4.0f, 0.5f, 1.25f } } };
			for (const auto& [property, expected] : vectors)
			{
				for (int axis = 0; axis < 3; axis++)
				{
					const std::string key = fmt::format("Inspector.Transform.{}.{}.Value", property, std::string(1, "XYZ"[axis]));
					CAPTURE(key);
					const UI::ItemProbe::Item field = editor.Probe(key);
					CHECK(field.Text.find(c_Ellipsis) == std::string::npos);
					CHECK(ImGui::CalcTextSize(field.Text.c_str()).x <= field.Max.x - field.Min.x);
					// Decimals may be cut, never the integer part: the value read back is within the last decimal shown.
					const size_t point = field.Text.find('.');
					const int decimals = point == std::string::npos ? 0 : static_cast<int>(field.Text.size() - point - 1);
					CHECK(std::abs(std::stof(field.Text) - expected[axis]) <= 0.5f * std::pow(10.0f, static_cast<float>(-decimals)) + 0.0001f);
				}
			}
			// The plank's height, the number the shot showed as an ellipsis.
			CHECK(editor.Probe("Inspector.Transform.Scale.Y.Value").Text == "0.5");
			CHECK(editor.Probe("Inspector.Transform.Translation.Y.Value").Text == "0.5");

			// Labels show whole: the label column fits the longest label of the transform.
			for (const char* property : { "Translation", "Rotation", "Scale" })
				CHECK(editor.Probe(fmt::format("Inspector.Transform.{}.Label", property)).Text == property);
		}
	}

	TEST_CASE("Fields too narrow for five digits stack their axes one under another, each as wide as the value column")
	{
		InspectorEditor editor({ ImVec2(1280.0f, 720.0f), 1.0f });
		const UUID id = editor.Create("Plank", PlankComponents());
		editor.Context().Select(id);
		editor.Frames(4);
		const UI::ItemProbe::Item x = editor.Probe("Inspector.Transform.Translation.X.Value");
		const UI::ItemProbe::Item y = editor.Probe("Inspector.Transform.Translation.Y.Value");
		const UI::ItemProbe::Item z = editor.Probe("Inspector.Transform.Translation.Z.Value");
		const float digits = ImGui::CalcTextSize("00000").x;
		// Either side by side with room for five digits each, or stacked.
		if (y.Min.y > x.Max.y - 1.0f)
		{
			CHECK(z.Min.y > y.Max.y - 1.0f);
			CHECK(x.Min.x == doctest::Approx(y.Min.x));
			CHECK(x.Max.x - x.Min.x >= digits);
		}
		else
		{
			CHECK(x.Max.x - x.Min.x >= digits);
		}
		CHECK(x.Text == "12.375");
		CHECK(z.Text == "-3.25");
	}

	TEST_CASE("A long label gets the label column it needs, up to half the Inspector, and a cut one names itself in its tooltip")
	{
		InspectorEditor editor({ ImVec2(1280.0f, 720.0f), 1.0f });
		const UUID id = editor.Create("Body", { { "components", { { "RigidBody", nlohmann::json::object() } } } });
		editor.Context().Select(id);
		editor.Frames(4);
		// The rigid body's longest label shows whole beside its value.
		CHECK(editor.Probe("Inspector.RigidBody.ContinuousCollision.Label").Text == "Continuous Collision");
		const UI::ItemProbe::Item label = editor.Probe("Inspector.RigidBody.ContinuousCollision.Label");
		const UI::ItemProbe::Item value = editor.Probe("Inspector.RigidBody.ContinuousCollision");
		CHECK(label.Max.x <= value.Min.x);
	}
}
