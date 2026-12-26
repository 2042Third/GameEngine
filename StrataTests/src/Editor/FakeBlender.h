#pragma once

#include "Editor/Blender/BlenderProgram.h"

#include <Strata/Core/Base.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::Tests
{

	// A Blender for tests, which depend on no program outside the build: the test executable, run with Strata's scripts
	// (STRATA_TEST_FAKE_BLENDER, see TestMain.cpp), keeps the contract of Blender/'s scripts on .blend files that are JSON.

	struct FakeAction
	{
		std::string Name;
		std::string Key; // Empty: made in Blender, Strata never saw it
		std::string Fingerprint;
		std::string Clip; // A glTF file whose animation it is

		// The arm's elbow turns by `degrees` and back; a key on every frame. `seconds` at 24 frames a second: an export at another rate
		// plays the same frames.
		static FakeAction Turn(const std::string& name, float degrees, const std::string& key = {}, float seconds = 1.0f);
	};

	struct FakeBlend
	{
		double Rate = 24.0;
		std::vector<FakeAction> Actions;
		std::vector<std::string> WholeObject; // "Slide", or "Slide=2" for its second version
		std::string RestsElsewhere; // Its bones rest elsewhere than the model's joints: refused unless the job takes that
		std::string Refuse; // What its export is refused for: another skeleton
		std::string Wait;   // A file its export waits for

		static std::optional<FakeBlend> Read(const std::filesystem::path& path);
		bool Write(const std::filesystem::path& path) const;

		FakeAction* Find(std::string_view name);
		// Adds an action or replaces the one of its name, keeping its key.
		void Set(FakeAction action);
	};

	// A machine whose one Blender is the test executable, or none.
	Ref<const BlenderMachine> MakeFakeBlenderMachine(bool hasBlender = true);

	// Changes a .blend as a person or another program does.
	void ChangeFakeBlend(const std::filesystem::path& blend, const std::function<void(FakeBlend& blend)>& change);
	// Ctrl+S in the window of `folder`: the file, then the word that it was this window (strata_session.py). `opened`: the clips it showed.
	void SaveInFakeWindow(const std::filesystem::path& folder, const std::filesystem::path& blend, const std::function<void(FakeBlend& blend)>& change,
		const std::vector<std::string>& opened);
	// Ends the fake window as a person closes it, and waits for it; nothing without one.
	void CloseFakeWindow(const std::filesystem::path& folder);

	// What the fake window was asked last (request.json, or the job): written to "asked.json" in the window's folder, to which a file
	// "quit" ends it.
	std::optional<nlohmann::json> ReadAsked(const std::filesystem::path& folder);

	// Plays `script` (strata_prepare.py, strata_export.py or strata_session.py) with its job; the exit code. Nothing for a script it
	// does not know.
	std::optional<int> RunFakeBlenderScript(std::string_view script, const nlohmann::json& job);

}
