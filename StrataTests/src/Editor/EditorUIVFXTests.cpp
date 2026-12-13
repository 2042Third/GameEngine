#include <doctest/doctest.h>

#include "Editor/CommandTestUtils.h"
#include "Editor/HarnessEditor.h"
#include "Editor/ImGuiHarness.h"
#include "EditorLayer.h"
#include "TestHelpers.h"
#include "UI/ItemProbe.h"

#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/VFX/VFXComponents.h>

#include <nlohmann/json.hpp>

#include <string>

using namespace Strata;
using namespace Strata::Tests;

namespace
{

	// An editor with a new project, its windows drawn by the ImGui harness.
	struct VFXEditor
	{
		HarnessEditor Editor;

		explicit VFXEditor(const std::string& name)
		{
			Editor.Run("project.create", { { "directory", FileSystem::ToUTF8(CreateTemporaryDirectory(name) / "Game") }, { "name", "Game" } });
			Editor.Frames(2);
		}
	};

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
}
