#include "Editor/PlayerStrafe.h"

#include "Editor/AnimationGraphMovement.h"
#include "Editor/EditorContext.h"
#include "Editor/ProjectSettingsAction.h"
#include "Editor/ScriptSources.h"
#include "Editor/UndoStack.h"

#include <Strata/Animation/AnimationController.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Hash.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Input/GamepadCodes.h>
#include <Strata/Input/InputActionSet.h>
#include <Strata/Input/KeyCodes.h>
#include <Strata/Input/MouseCodes.h>
#include <Strata/Project/Project.h>
#include <Strata/Reflection/Property.h>
#include <Strata/Scene/Entity.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>
#include <utility>
#include <vector>

namespace Strata
{

	namespace
	{

		constexpr const char* c_SampleDirectory = "ThirdPerson/Scripts";
		constexpr const char* c_PlayerClass = "ThirdPersonPlayer";
		constexpr std::array<const char*, 2> c_PlayerFiles = { "ThirdPersonPlayer.h", "ThirdPersonPlayer.cpp" };
		// The player scripts of released samples whose robot plays an animation graph and does not strafe, by the hash of their
		// text with LF line endings, in c_PlayerFiles' order: 0.9.0's and 0.10.0's. The players before them drive a state table, which
		// today's does not fit. A player that strafes needs no line here: the list is complete.
		constexpr std::array<std::array<uint64_t, 2>, 1> c_ReleasedPlayers = { { { 0xed87041b8402525aull, 0x0570392d1efbedbcull } } };

		std::string WithoutCarriageReturns(std::string text)
		{
			std::erase(text, '\r');
			return text;
		}

		std::filesystem::path GetSampleFile(const EditorContext& context, const char* file)
		{
			return context.GetSamplesDirectory() / FileSystem::FromUTF8(c_SampleDirectory) / file;
		}

		// Whether the project's player is one a release shipped, as it shipped.
		bool IsReleasedPlayer(const std::filesystem::path& scripts)
		{
			std::array<uint64_t, 2> hashes = {};
			for (size_t index = 0; index < c_PlayerFiles.size(); index++)
			{
				const std::filesystem::path file = scripts / c_PlayerFiles[index];
				const std::optional<std::string> text = FileSystem::Exists(file) ? FileSystem::ReadText(file) : std::nullopt;
				if (!text)
					return false;
				hashes[index] = Hash::FNV1a(std::string_view(WithoutCarriageReturns(*text)));
			}
			return std::find(c_ReleasedPlayers.begin(), c_ReleasedPlayers.end(), hashes) != c_ReleasedPlayers.end();
		}

		// The last line that turns something: what comes after it has the last word. 1 without any.
		uint32_t FindTurningLine(std::string_view text)
		{
			size_t last = std::string_view::npos;
			for (const std::string_view call : { "SetWorldRotation(", "SetRotation(", "LookAt(" })
			{
				if (const size_t at = text.rfind(call); at != std::string_view::npos && (last == std::string_view::npos || at > last))
					last = at;
			}
			if (last == std::string_view::npos)
				return 1;
			return 1 + static_cast<uint32_t>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(last), '\n'));
		}

		// The script classes on the character that plays the controller, nearest first.
		std::vector<std::string> FindScriptClasses(const EditorContext& context, AssetHandle controller)
		{
			std::vector<std::string> classes;
			const Ref<Scene>& scene = context.GetEditScene();
			for (Entity entity = scene && controller.IsValid() ? AnimationGraphMovement::FindCharacter(*scene, controller) : Entity(); entity; entity = entity.GetParent())
			{
				if (!entity.HasComponent<ScriptComponent>())
					continue;
				for (const ScriptEntry& script : entity.GetComponent<ScriptComponent>().Scripts)
					classes.push_back(script.ClassName);
			}
			return classes;
		}

		InputActionSet GetProjectActions(const Project& project)
		{
			const nlohmann::json* value = project.GetSettings().FindSection(InputActionSet::c_SectionId);
			std::optional<InputActionSet> set = value ? InputActionSet::FromJson(*value) : std::nullopt;
			return set ? std::move(*set) : InputActionSet::MakeDefault();
		}

		// Files of the script directory replaced by others. Each way checks first that they are as the step left them, so it never
		// writes over what a person typed since.
		class ReplaceScriptsAction final : public EditorAction
		{
		public:
			struct File
			{
				std::filesystem::path Path;
				std::string Before;
				std::string After;
			};

			ReplaceScriptsAction(EditorContext& context, std::vector<File> files)
				: m_Context(context), m_ProjectGeneration(context.GetProjectGeneration()), m_Files(std::move(files))
			{
			}

			const std::string& GetName() const override { return m_Name; }
			bool ChangesScene() const override { return false; }
			bool Execute(std::string* outError) override { return Replace(&File::Before, &File::After, outError); }
			bool Undo(std::string* outError) override { return Replace(&File::After, &File::Before, outError); }
		private:
			bool Replace(std::string File::* from, std::string File::* to, std::string* outError)
			{
				const auto fail = [outError](std::string message)
				{
					if (outError)
						*outError = std::move(message);
					return false;
				};
				if (!m_Context.HasProject() || m_Context.GetProjectGeneration() != m_ProjectGeneration)
					return fail(fmt::format("'{}' changed a project that is no longer open", m_Name));
				for (const File& file : m_Files)
				{
					const std::optional<std::string> text = FileSystem::Exists(file.Path) ? FileSystem::ReadText(file.Path) : std::nullopt;
					if (!text || *text != file.*from)
						return fail(fmt::format("'{}' changed since: it stays as it is", FileSystem::ToUTF8(file.Path.filename())));
				}
				for (size_t index = 0; index < m_Files.size(); index++)
				{
					if (FileSystem::WriteText(m_Files[index].Path, m_Files[index].*to))
						continue;
					// All or none.
					for (size_t written = 0; written <= index; written++)
						FileSystem::WriteText(m_Files[written].Path, m_Files[written].*from);
					return fail(fmt::format("'{}' could not be written", FileSystem::ToUTF8(m_Files[index].Path)));
				}
				return true;
			}
		private:
			EditorContext& m_Context; // Owns the history that owns this step
			uint64_t m_ProjectGeneration;
			std::string m_Name = "Update Player Script";
			std::vector<File> m_Files;
		};

	}

	PlayerStrafe PlayerStrafe::Find(const EditorContext& context, AssetHandle controller)
	{
		PlayerStrafe result;
		if (!context.HasProject())
			return result;
		const Project& project = *context.GetProject();
		const InputActionSet actions = GetProjectActions(project);
		result.HasAimMap = actions.FindMap(c_AimMap).has_value();
		if (const std::optional<InputActionLocation> aim = actions.FindAction(c_AimAction))
		{
			result.HasAimAction = true;
			for (const InputBinding& binding : actions.GetAction(*aim).Bindings)
			{
				result.AimControls += (result.AimControls.empty() ? "" : ", ") + binding.ToString();
				result.AimNames += (result.AimNames.empty() ? "" : " or ") + DescribeBinding(binding);
			}
		}

		const Ref<AnimationController> graph = controller.IsValid() && context.GetAssetManager() ? context.GetAssetManager()->GetAsset<AnimationController>(controller) : nullptr;
		if (graph && graph->GetGraphData())
			result.Reach = AnimationGraphMovement::FindAsideReach(*graph->GetGraphData());

		const std::filesystem::path scripts = project.GetScriptSourceDirectory();
		const std::vector<std::string> classes = FindScriptClasses(context, controller);
		const ScriptSourceListing listing = ListScriptSources(scripts);
		bool turns = false; // The file found so far turns something
		const auto look = [&](const std::string& name)
		{
			const auto source = std::find_if(listing.Files.begin(), listing.Files.end(),
				[&name](const ScriptSourceFile& file) { return std::find(file.Classes.begin(), file.Classes.end(), name) != file.Classes.end(); });
			const std::filesystem::path file = source != listing.Files.end() ? scripts / FileSystem::FromUTF8(source->Path) : std::filesystem::path();
			const std::optional<std::string> text = file.empty() ? std::nullopt : FileSystem::ReadText(file);
			if (!text)
				return;
			result.Strafes |= text->find(fmt::format("\"{}\"", c_AimAction)) != std::string::npos;
			const uint32_t line = FindTurningLine(*text);
			if (!result.File.empty() && (turns || line == 1))
				return;
			turns = line != 1;
			result.File = FileSystem::ToUTF8(file.lexically_relative(project.GetProjectDirectory()));
			result.Class = name;
			result.Line = line;
		};
		for (const std::string& name : classes)
			look(name);
		// No script of the edited scene's character turns it, as in the sample's main menu, whose robot dances: the player that moves
		// the same character in another scene is known by its name.
		bool isSamplePlayer = std::find(classes.begin(), classes.end(), c_PlayerClass) != classes.end();
		if (!isSamplePlayer && !turns && !result.Strafes)
		{
			look(c_PlayerClass);
			isSamplePlayer = true;
		}
		result.CanUpdate = !result.Strafes && isSamplePlayer && IsReleasedPlayer(scripts)
			&& std::all_of(c_PlayerFiles.begin(), c_PlayerFiles.end(), [&context](const char* file) { return FileSystem::Exists(GetSampleFile(context, file)); });
		return result;
	}

	std::string PlayerStrafe::DescribeBinding(const InputBinding& binding)
	{
		const std::string text = binding.ToString();
		if (binding.Type != InputBinding::Shape::Control)
			return text;
		const InputControl& control = binding.Controls[0];
		const std::string name = Utils::PascalCaseToDisplayName(std::string_view(text).substr(text.find('/') + 1));
		switch (control.Type)
		{
			case InputControlType::Key:
				return fmt::format("the key {}", control.Code >= Key::D0 && control.Code <= Key::D9 ? std::to_string(control.Code - Key::D0) : name);
			case InputControlType::MouseButton:
				return control.Code <= Mouse::ButtonMiddle ? fmt::format("the {} mouse button", StringUtils::ToLower(name)) : fmt::format("mouse button {}", control.Code + 1);
			case InputControlType::GamepadButton:
				if (control.Code == static_cast<uint16_t>(GamepadButton::LeftBumper) || control.Code == static_cast<uint16_t>(GamepadButton::RightBumper))
					return fmt::format("the {}", StringUtils::ToLower(name));
				return fmt::format("{} on the gamepad", name);
			case InputControlType::GamepadHalfAxis:
				switch (static_cast<GamepadAxis>(control.Code))
				{
					case GamepadAxis::LeftTrigger: return "the left trigger";
					case GamepadAxis::RightTrigger: return "the right trigger";
					case GamepadAxis::LeftX:
					case GamepadAxis::LeftY: return "the left stick";
					case GamepadAxis::RightX:
					case GamepadAxis::RightY: return "the right stick";
				}
				return text;
			case InputControlType::GamepadAxis:
			case InputControlType::GamepadStick:
				return text; // No Button action takes them
		}
		return text;
	}

	bool PlayerStrafe::Update(EditorContext& context, std::string* outError)
	{
		const auto fail = [outError](std::string message)
		{
			if (outError)
				*outError = std::move(message);
			return false;
		};
		if (!context.HasProject() || !context.GetAssetManager())
			return fail("No project is open (project.open or project.create)");
		const Project& project = *context.GetProject();
		const std::filesystem::path scripts = project.GetScriptSourceDirectory();
		if (!IsReleasedPlayer(scripts))
			return fail("The player's script is not one the Third-Person sample came with, or it was changed: it stays as it is. script.strafe has the lines to add to it");

		std::vector<ReplaceScriptsAction::File> files;
		std::vector<std::filesystem::path> replaced;
		for (const char* name : c_PlayerFiles)
		{
			const std::optional<std::string> before = FileSystem::ReadText(scripts / name);
			const std::filesystem::path sample = GetSampleFile(context, name);
			const std::optional<std::string> after = FileSystem::Exists(sample) ? FileSystem::ReadText(sample) : std::nullopt;
			if (!before || !after)
				return fail(fmt::format("'{}' could not be read", FileSystem::ToUTF8(before ? sample : scripts / name)));
			replaced.push_back(scripts / name);
			files.push_back({ replaced.back(), *before, *after });
		}

		auto step = CreateScope<EditorActionGroup>("Update Player Script");
		step->Add(CreateScope<ReplaceScriptsAction>(context, std::move(files)));
		InputActionSet actions = GetProjectActions(project);
		if (!actions.FindAction(c_AimAction))
		{
			std::optional<uint32_t> map = actions.FindMap(c_AimMap);
			if (actions.GetActionCount() >= InputActionSet::c_MaxActions || (!map && actions.Maps.size() >= InputActionSet::c_MaxMaps))
				return fail("The project has no room for one more input action: Gameplay/Aim is what the player strafes by");
			if (!map)
			{
				actions.Maps.push_back({ c_AimMap, true, {} });
				map = static_cast<uint32_t>(actions.Maps.size() - 1);
			}
			InputAction aim;
			aim.Name = std::string_view(c_AimAction).substr(std::string_view(c_AimMap).size() + 1);
			aim.Kind = InputActionKind::Button;
			aim.DeadZone = InputActionSet::c_DefaultDeadZone;
			for (const std::string& control : GetAimControls())
			{
				if (std::optional<InputBinding> binding = InputBinding::Parse(control))
					aim.Bindings.push_back(std::move(*binding));
			}
			actions.Maps[*map].Actions.push_back(std::move(aim));

			ProjectSettingsValues values = project.GetSettings();
			if (!values.Set(InputActionSet::c_SectionId, actions.ToJson(), context.GetSettingsRegistry(), outError))
				return false;
			Scope<EditorAction> change = CreateProjectSectionAction(context, "Add Input Action", InputActionSet::c_SectionId, values.GetStoredEntry(InputActionSet::c_SectionId), outError);
			if (!change)
				return false;
			step->Add(std::move(change));
		}
		if (!context.GetAssetManager()->KeepInTrash("Scripts", replaced, outError))
			return false;
		return context.GetUndoStack().Execute(std::move(step), outError);
	}

}
