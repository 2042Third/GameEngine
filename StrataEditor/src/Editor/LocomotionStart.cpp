#include "Editor/LocomotionStart.h"

#include "Editor/AnimationGraphEdit.h"
#include "Editor/AnimationGraphMovement.h"
#include "Editor/AssetEdit.h"
#include "Editor/AssetFileAction.h"
#include "Editor/ClipMotion.h"
#include "Editor/ClipSetupEdit.h"
#include "Editor/CommandUtils.h"
#include "Editor/EditorContext.h"
#include "Editor/PlayerStrafe.h"
#include "Editor/SceneEdit.h"
#include "Editor/UndoStack.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/Graph/AnimationGraphData.h>
#include <Strata/Animation/Graph/AnimationNodeRegistry.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Core/FileSystem.h>
#include <Strata/Core/Log.h>
#include <Strata/Core/StringUtils.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iterator>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		using LocomotionStart::Use;

		// What a word of a clip's name says.
		enum class Word : uint8_t
		{
			Other = 0, // Something the clip does or holds that is not told here: "melee", "zombie"
			Variant,   // A number or a single letter
			Filler,    // Says nothing: "loop", "anim"
			Idle,
			Stand,
			Walk,
			Run,
			Jog,
			Sprint,
			Step,
			Left,
			Right,
			Back,
			Forward,
			Stopper // The clip is for something else
		};

		struct KnownWord
		{
			std::string_view Text;
			Word Meaning;
		};
		constexpr KnownWord c_KnownWords[] = {
			{ "idle", Word::Idle }, { "idling", Word::Idle }, { "stand", Word::Stand }, { "standing", Word::Stand }, { "breathing", Word::Stand }, { "breathe", Word::Stand },
			{ "walk", Word::Walk }, { "walking", Word::Walk }, { "walks", Word::Walk }, { "run", Word::Run }, { "running", Word::Run }, { "runs", Word::Run },
			{ "jog", Word::Jog }, { "jogging", Word::Jog }, { "sprint", Word::Sprint }, { "sprinting", Word::Sprint },
			{ "strafe", Word::Step }, { "strafing", Word::Step }, { "step", Word::Step }, { "stepping", Word::Step }, { "sidestep", Word::Step }, { "side", Word::Step },
			{ "left", Word::Left }, { "l", Word::Left }, { "right", Word::Right }, { "r", Word::Right },
			{ "back", Word::Back }, { "backward", Word::Back }, { "backwards", Word::Back }, { "bwd", Word::Back }, { "backpedal", Word::Back },
			{ "forward", Word::Forward }, { "forwards", Word::Forward }, { "fwd", Word::Forward }, { "front", Word::Forward }, { "ahead", Word::Forward },
			{ "loop", Word::Filler }, { "looped", Word::Filler }, { "looping", Word::Filler }, { "cycle", Word::Filler }, { "in", Word::Filler }, { "place", Word::Filler },
			{ "inplace", Word::Filler }, { "anim", Word::Filler }, { "animation", Word::Filler }, { "action", Word::Filler }, { "armature", Word::Filler },
			{ "rig", Word::Filler }, { "normal", Word::Filler }, { "basic", Word::Filler }, { "default", Word::Filler }, { "locomotion", Word::Filler },
			{ "jump", Word::Stopper }, { "jumping", Word::Stopper }, { "turn", Word::Stopper }, { "turning", Word::Stopper }, { "dodge", Word::Stopper },
			{ "roll", Word::Stopper }, { "rolling", Word::Stopper }, { "attack", Word::Stopper }, { "attacking", Word::Stopper }, { "hit", Word::Stopper },
			{ "death", Word::Stopper }, { "dead", Word::Stopper }, { "die", Word::Stopper }, { "dying", Word::Stopper }, { "start", Word::Stopper },
			{ "stop", Word::Stopper }, { "stopping", Word::Stopper }, { "end", Word::Stopper }, { "to", Word::Stopper }, { "transition", Word::Stopper },
			{ "crouch", Word::Stopper }, { "crouched", Word::Stopper }, { "crouching", Word::Stopper }, { "sneak", Word::Stopper }, { "sneaking", Word::Stopper },
			{ "crawl", Word::Stopper }, { "crawling", Word::Stopper }, { "prone", Word::Stopper }, { "sit", Word::Stopper }, { "sitting", Word::Stopper },
			{ "lie", Word::Stopper }, { "lying", Word::Stopper }, { "sleep", Word::Stopper }, { "sleeping", Word::Stopper }, { "swim", Word::Stopper },
			{ "swimming", Word::Stopper }, { "climb", Word::Stopper }, { "climbing", Word::Stopper }, { "fly", Word::Stopper }, { "flying", Word::Stopper },
			{ "fall", Word::Stopper }, { "falling", Word::Stopper }, { "land", Word::Stopper }, { "landing", Word::Stopper }, { "slide", Word::Stopper },
			{ "sliding", Word::Stopper }, { "vault", Word::Stopper }, { "wall", Word::Stopper }, { "ladder", Word::Stopper }, { "stairs", Word::Stopper },
			{ "up", Word::Stopper }, { "down", Word::Stopper }, { "pose", Word::Stopper }, { "shoot", Word::Stopper }, { "shooting", Word::Stopper },
			{ "aim", Word::Stopper }, { "aiming", Word::Stopper }, { "reload", Word::Stopper }, { "block", Word::Stopper }, { "blocking", Word::Stopper },
			{ "punch", Word::Stopper }, { "kick", Word::Stopper }, { "slash", Word::Stopper }, { "throw", Word::Stopper }, { "dance", Word::Stopper },
			{ "dancing", Word::Stopper }, { "wave", Word::Stopper }, { "talk", Word::Stopper }, { "talking", Word::Stopper }, { "injured", Word::Stopper },
			{ "stun", Word::Stopper }, { "stunned", Word::Stopper }, { "knockback", Word::Stopper }, { "additive", Word::Stopper }
		};

		std::optional<Word> FindWord(std::string_view text)
		{
			const auto word = std::find_if(std::begin(c_KnownWords), std::end(c_KnownWords), [text](const KnownWord& known) { return known.Text == text; });
			return word != std::end(c_KnownWords) ? std::optional(word->Meaning) : std::nullopt;
		}

		constexpr size_t GetLongestWord()
		{
			size_t longest = 0;
			for (const KnownWord& word : c_KnownWords)
				longest = word.Text.size() > longest ? word.Text.size() : longest;
			return longest;
		}

		// "walkback" as the known words it is made of; nothing when some of it is none. Single letters do not count. Names come from
		// downloaded files, so the time it takes grows with the length alone.
		std::vector<std::string> SplitWords(std::string_view text)
		{
			constexpr size_t c_LongestWord = GetLongestWord();
			std::vector<size_t> words(text.size() + 1, 0); // From each place, the length of the longest word after which the rest splits too; 0: none
			for (size_t start = text.size(); start-- > 0;)
			{
				for (size_t length = std::min(text.size() - start, c_LongestWord); length > 1 && words[start] == 0; length--)
				{
					const size_t end = start + length;
					if ((end == text.size() || words[end] > 0) && FindWord(text.substr(start, length)))
						words[start] = length;
				}
			}
			std::vector<std::string> split;
			for (size_t start = 0; start < text.size() && words[start] > 0; start += words[start])
				split.emplace_back(text.substr(start, words[start]));
			return split;
		}

		// The words of a name in lower case: parted by what is no letter or digit, between small and capital letters and between
		// letters and digits.
		std::vector<std::string> GetWords(std::string_view name)
		{
			enum class Kind : uint8_t { None, Lower, Upper, Digit };
			std::vector<std::string> parts;
			Kind last = Kind::None;
			for (size_t index = 0; index < name.size(); index++)
			{
				const char character = name[index];
				const bool upper = character >= 'A' && character <= 'Z';
				const bool digit = character >= '0' && character <= '9';
				const bool lower = (character >= 'a' && character <= 'z') || static_cast<unsigned char>(character) >= 0x80;
				const Kind kind = upper ? Kind::Upper : digit ? Kind::Digit : lower ? Kind::Lower : Kind::None;
				if (kind == Kind::None)
				{
					last = kind;
					continue;
				}
				// "FBXWalk": the last capital belongs to the small letters after it.
				const bool nextLower = index + 1 < name.size() && name[index + 1] >= 'a' && name[index + 1] <= 'z';
				const bool joins = last == kind ? !(upper && nextLower) : last == Kind::Upper && kind == Kind::Lower;
				if (parts.empty() || !joins)
					parts.emplace_back();
				parts.back().push_back(upper ? static_cast<char>(character - 'A' + 'a') : character);
				last = kind;
			}
			std::vector<std::string> words;
			for (const std::string& part : parts)
			{
				const std::vector<std::string> split = FindWord(part) ? std::vector<std::string>() : SplitWords(part);
				if (!split.empty())
					words.insert(words.end(), split.begin(), split.end());
				else
					words.push_back(part);
			}
			return words;
		}

		// What a name says, as a count per meaning.
		struct NameSense
		{
			std::array<uint32_t, static_cast<size_t>(Word::Stopper) + 1> Counts = {};

			bool Has(Word word) const { return Counts[static_cast<size_t>(word)] > 0; }
			bool HasGait() const { return Has(Word::Walk) || Has(Word::Run) || Has(Word::Jog) || Has(Word::Sprint); }
			// How far the name is from a plain one.
			uint32_t GetDistance() const { return Counts[static_cast<size_t>(Word::Other)] * 8 + (Has(Word::Variant) ? 1 : 0); }
		};

		// How well a clip fits a use by its name, 0 the best; none: not at all.
		std::optional<uint32_t> Rate(Use use, const NameSense& sense)
		{
			if (sense.Has(Word::Stopper))
				return std::nullopt;
			const bool aside = sense.Has(Word::Left) || sense.Has(Word::Right);
			const bool back = sense.Has(Word::Back);
			const bool step = sense.Has(Word::Step);
			// Its gait, where the character steps aside or back: that of a walk before that of a run.
			const auto rateStep = [&]() -> std::optional<uint32_t>
			{
				if (sense.Has(Word::Forward) || (!step && !sense.HasGait()))
					return std::nullopt;
				return sense.GetDistance() + (sense.Has(Word::Walk) ? 0u : sense.HasGait() ? 4u : 2u);
			};
			switch (use)
			{
				case Use::Idle:
					if (sense.HasGait() || aside || back || step || (!sense.Has(Word::Idle) && !sense.Has(Word::Stand)))
						return std::nullopt;
					return sense.GetDistance() + (sense.Has(Word::Idle) ? 0u : 2u);
				case Use::Walk:
					if (!sense.Has(Word::Walk) || sense.Has(Word::Run) || sense.Has(Word::Jog) || sense.Has(Word::Sprint) || aside || back || step)
						return std::nullopt;
					return sense.GetDistance();
				case Use::Run:
					if (!sense.HasGait() || sense.Has(Word::Walk) || aside || back || step)
						return std::nullopt;
					return sense.GetDistance() + (sense.Has(Word::Run) ? 0u : sense.Has(Word::Jog) ? 2u : 4u);
				case Use::Left:
					return !back && sense.Has(Word::Left) && !sense.Has(Word::Right) ? rateStep() : std::nullopt;
				case Use::Right:
					return !back && sense.Has(Word::Right) && !sense.Has(Word::Left) ? rateStep() : std::nullopt;
				case Use::Back:
					return back && !aside ? rateStep() : std::nullopt;
			}
			return std::nullopt;
		}

		// How clips of a use mostly go over the ground, in metres per second; for those whose feet cannot be measured.
		glm::vec2 GetUsualVelocity(Use use)
		{
			switch (use)
			{
				case Use::Idle: return glm::vec2(0.0f);
				case Use::Walk: return glm::vec2(0.0f, 1.4f);
				case Use::Run: return glm::vec2(0.0f, 4.0f);
				case Use::Left: return glm::vec2(1.2f, 0.0f); // A model that faces +z has its left at +x
				case Use::Right: return glm::vec2(-1.2f, 0.0f);
				case Use::Back: return glm::vec2(0.0f, -1.1f);
			}
			return glm::vec2(0.0f);
		}

		const char* DescribeUse(Use use)
		{
			switch (use)
			{
				case Use::Idle: return "in place";
				case Use::Walk:
				case Use::Run: return "ahead";
				case Use::Left: return "to the left";
				case Use::Right: return "to the right";
				case Use::Back: return "back";
			}
			return "";
		}

		// Whether a clip setup of the clip plays all of it and marks its feet through every step, so that it keeps step with others.
		bool HasFeetMarked(const AnimationClipSetup& setup, const AnimationGraphMovement::Clip& through)
		{
			if (setup.GetData().Clip != through.Played || !setup.GetData().Loop || through.SyncEvents.empty() || through.SyncEvents.size() % 4 != 0)
				return false;
			// Of a clip that carries the character along, that motion is a part.
			if (through.Travels && !setup.GetData().RootMotion)
				return false;
			constexpr FootPhase c_Phases[] = { FootPhase::LeftFootDown, FootPhase::RightFootPassing, FootPhase::RightFootDown, FootPhase::LeftFootPassing };
			const auto first = std::find_if(std::begin(c_Phases), std::end(c_Phases), [&through](FootPhase phase) { return MakeAnimationID(FootPhaseToString(phase)) == through.SyncEvents.front(); });
			if (first == std::end(c_Phases))
				return false;
			for (size_t event = 0; event < through.SyncEvents.size(); event++)
			{
				const FootPhase phase = c_Phases[(static_cast<size_t>(first - std::begin(c_Phases)) + event) % std::size(c_Phases)];
				if (through.SyncEvents[event] != MakeAnimationID(FootPhaseToString(phase)))
					return false;
			}
			return true;
		}

		// The folder an asset's path is in; "" for the asset directory.
		std::string GetFolder(const std::string& path)
		{
			return path.find('/') == std::string::npos ? std::string() : path.substr(0, path.rfind('/'));
		}

		// Why no graph can be made at a path relative to the asset directory; "" when one can.
		std::string FindPathProblem(const EditorAssetManager& assets, const std::string& path)
		{
			const std::filesystem::path root = assets.GetAssetDirectory().lexically_normal();
			const std::filesystem::path file = (root / FileSystem::FromUTF8(path)).lexically_normal();
			const std::filesystem::path relative = file.lexically_relative(root);
			if (relative.empty() || *relative.begin() == std::filesystem::path(".."))
				return fmt::format("'{}' is outside the asset directory", path);
			const std::string extension(GetNativeAssetExtension(AssetType::AnimationController));
			if (!StringUtils::EqualsIgnoreCase(FileSystem::ToUTF8(file.extension()), extension) || file.stem().empty())
				return fmt::format("'{}' is no path for an animation graph: it has to end in {}", path, extension);
			if (FileSystem::Exists(file))
				return fmt::format("'{}' already exists: give another path, or an empty graph as controller to fill it", path);
			return {};
		}

		// The clip setups and the controller a start creates: a failed one takes them back.
		class CreatedAssets
		{
		public:
			explicit CreatedAssets(EditorAssetManager& assets)
				: m_Assets(assets)
			{
			}

			AssetHandle Create(const std::string& path, const std::string& document, std::string& outError)
			{
				const AssetHandle handle = m_Assets.CreateNativeAsset(path, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(document.data()), document.size()), &outError);
				if (handle.IsValid())
				{
					const std::optional<AssetMetadata> metadata = m_Assets.GetMetadata(handle);
					m_Created.push_back({ handle, metadata ? metadata->Path : path });
				}
				return handle;
			}

			void Discard()
			{
				for (auto created = m_Created.rbegin(); created != m_Created.rend(); ++created)
				{
					TrashedAssets trashed;
					std::string error;
					if (!m_Assets.MoveToTrash(created->second, trashed, &error))
						ST_WARN("animgraph.startLocomotion: '{}' stays in the project: {}", created->second, error);
				}
				m_Created.clear();
			}

			void AddTo(EditorActionGroup& step) const
			{
				for (const auto& [handle, path] : m_Created)
					step.Add(CreateScope<AssetCreateAction>(m_Assets, fmt::format("Create {}", path), handle, path));
			}

			const std::vector<std::pair<AssetHandle, std::string>>& Get() const { return m_Created; }
		private:
			EditorAssetManager& m_Assets;
			std::vector<std::pair<AssetHandle, std::string>> m_Created; // And their paths
		};

	}

	namespace LocomotionStart
	{

		const char* UseToString(Use use)
		{
			switch (use)
			{
				case Use::Idle: return "idle";
				case Use::Walk: return "walk";
				case Use::Run: return "run";
				case Use::Left: return "left";
				case Use::Right: return "right";
				case Use::Back: return "back";
			}
			return "idle";
		}

		std::vector<ModelClip> FindClips(const EditorAssetManager& assets, AssetHandle model)
		{
			std::vector<ModelClip> clips;
			for (const AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(subAsset);
				if (!metadata || metadata->Type != AssetType::AnimationClip)
					continue;
				const std::string name = metadata->Name.empty() ? metadata->SubAssetKey : metadata->Name;
				std::string unique = name;
				for (int number = 2; std::any_of(clips.begin(), clips.end(), [&unique](const ModelClip& clip) { return clip.Name == unique; }); number++)
					unique = fmt::format("{} ({})", name, number);
				clips.push_back({ subAsset, std::move(unique) });
			}
			return clips;
		}

		AssetHandle FindSkeleton(const EditorAssetManager& assets, AssetHandle model)
		{
			for (const AssetHandle subAsset : assets.GetImportInfo(model).SubAssets)
			{
				if (assets.GetAssetType(subAsset) == AssetType::Skeleton)
					return subAsset;
			}
			return UUID::Null();
		}

		PerUse<std::optional<size_t>> Guess(std::span<const std::string> names)
		{
			std::vector<std::vector<std::string>> words;
			for (const std::string& name : names)
				words.push_back(GetWords(name));
			// What every name says ("Hero|Walk", "Hero|Idle") tells none of them apart.
			const auto isShared = [&words](const std::string& word)
			{
				return words.size() > 1 && std::all_of(words.begin(), words.end(), [&word](const std::vector<std::string>& name) { return std::find(name.begin(), name.end(), word) != name.end(); });
			};
			PerUse<std::optional<size_t>> guess;
			PerUse<uint32_t> best;
			best.fill(std::numeric_limits<uint32_t>::max());
			for (size_t index = 0; index < words.size(); index++)
			{
				NameSense sense;
				for (const std::string& word : words[index])
				{
					std::optional<Word> meaning = FindWord(word);
					if (!meaning && isShared(word))
						meaning = Word::Filler;
					if (!meaning)
						meaning = word.size() == 1 || (word[0] >= '0' && word[0] <= '9') ? Word::Variant : Word::Other;
					sense.Counts[static_cast<size_t>(*meaning)]++;
				}
				for (const Use use : c_Uses)
				{
					const size_t slot = static_cast<size_t>(use);
					const std::optional<uint32_t> rate = Rate(use, sense);
					if (!rate || *rate >= best[slot])
						continue;
					best[slot] = *rate;
					guess[slot] = index;
				}
			}
			return guess;
		}

		nlohmann::json MakeStatePerClip(std::span<const ModelClip> clips, const glm::vec2& result)
		{
			// The canvas units between states, and from the machine to the Result (a node's width and a gap).
			constexpr float c_StateSpacing = 240.0f;
			constexpr float c_MachineOffset = 320.0f;
			nlohmann::json states = nlohmann::json::array();
			std::vector<std::string> names;
			for (size_t index = 0; index < clips.size(); index++)
			{
				// State names are unique in their machine (what IAnimatorControl::Play names): a repeated clip name gets a number.
				std::string name = AnimationGraphEdit::MakeName(clips[index].Name);
				const std::string base = name;
				for (int suffix = 2; std::find(names.begin(), names.end(), name) != names.end(); suffix++)
					name = fmt::format("{}{}", base, suffix);
				names.push_back(name);
				// Ids are the paste's own (it gives them fresh ones); any id of the document's form will do.
				const std::string state = fmt::format("State{}", index);
				const std::string node = fmt::format("Clip{}", index);
				states.push_back({ { "Id", state }, { "Name", name },
					{ "Position", { static_cast<float>(index % 4) * c_StateSpacing, static_cast<float>(index / 4) * c_StateSpacing * 0.5f } },
					{ "Graph", { { "Nodes", { { { "Id", node }, { "Name", name }, { "Type", "Clip" }, { "Position", { 0.0f, 0.0f } },
						{ "Properties", { { "Clip", UUIDToJson(clips[index].Clip) } } } } } },
						{ "Links", { { { "From", node }, { "Pin", "Pose" }, { "To", AnimationGraphData::c_ResultNode } } } } } } });
			}
			const nlohmann::json machine = { { "Id", "Machine" }, { "Name", "Clips" }, { "Type", "StateMachine" },
				{ "Position", { result.x - c_MachineOffset, result.y } },
				{ "StateMachine", { { "EntryState", "State0" }, { "States", std::move(states) }, { "Transitions", nlohmann::json::array() } } } };
			return { { "Nodes", { machine } },
				{ "Links", { { { "From", "Machine" }, { "Pin", "Pose" }, { "To", AnimationGraphData::c_ResultNode } } } } };
		}

		std::string FindMisfit(Use use, const std::string& name, glm::vec2 groundVelocity, bool othersStepAhead)
		{
			if ((use != Use::Walk && use != Use::Run) || StepsAhead(groundVelocity))
				return {};
			const char* direction = ClipMotion::DescribeDirection(groundVelocity);
			if (othersStepAhead)
				return fmt::format("The feet of '{}' step {}, not forward: choose another clip", name, direction);
			return fmt::format("The feet of '{}' step {}, not forward: choose another clip. If this one is a {}, the model faces the wrong way: in Blender its front must "
				"face -Y (what Numpad 1 looks at); turn it there and export it again", name, direction, use == Use::Walk ? "walk" : "run");
		}

		bool StepsAsMeant(Use use, glm::vec2 groundVelocity)
		{
			return glm::dot(AnimationGraphMovement::GetBlendPoint(groundVelocity, 1.0f), AnimationGraphMovement::GetBlendPoint(GetUsualVelocity(use), 1.0f)) >= 0.5f;
		}

		bool StepsAhead(glm::vec2 groundVelocity)
		{
			const glm::vec2 way = AnimationGraphMovement::GetBlendPoint(groundVelocity, 1.0f);
			return way.y > std::abs(way.x);
		}

		std::string FindSpeedProblem(float walk, float run)
		{
			if (!(walk > 0.0f) || !(run > 0.0f) || run >= walk * AnimationGraphMovement::c_SamePace)
				return {};
			return fmt::format("The run goes at {:.2f} m/s and the walk at {:.2f}: the run has to be at least a quarter faster. Set another speed for one of them, or leave one out", run, walk);
		}

		float GetUsualSpeed(Use use)
		{
			return glm::length(GetUsualVelocity(use));
		}

		AssetHandle FindModelWithClips(const EditorAssetManager& assets, AssetHandle skeleton)
		{
			const std::optional<AssetMetadata> metadata = skeleton.IsValid() ? assets.GetMetadata(skeleton) : std::nullopt;
			if (!metadata || metadata->Type != AssetType::Skeleton || !metadata->IsSubAsset())
				return UUID::Null();
			const std::vector<AssetHandle> parts = assets.GetImportInfo(metadata->Parent).SubAssets;
			const bool clips = std::any_of(parts.begin(), parts.end(), [&assets](AssetHandle part) { return assets.GetAssetType(part) == AssetType::AnimationClip; });
			return clips ? metadata->Parent : UUID::Null();
		}

		std::string MakeControllerPath(const EditorAssetManager& assets, AssetHandle model)
		{
			const std::optional<AssetMetadata> metadata = assets.GetMetadata(model);
			if (!metadata)
				return {};
			return CommandUtils::MakeUniqueAssetPath(assets, GetFolder(metadata->Path), FileSystem::ToUTF8(FileSystem::FromUTF8(metadata->Path).stem()),
				GetNativeAssetExtension(AssetType::AnimationController), "Character");
		}

		std::vector<Entity> FindCharacters(Scene& scene, AssetHandle skeleton)
		{
			std::vector<Entity> characters;
			if (!skeleton.IsValid())
				return characters;
			for (const entt::entity handle : scene.GetRegistry().view<AnimatorComponent>())
			{
				if (scene.GetRegistry().get<AnimatorComponent>(handle).Skeleton == skeleton)
					characters.emplace_back(handle, &scene);
			}
			std::stable_partition(characters.begin(), characters.end(), [](Entity character) { return !character.GetComponent<AnimatorComponent>().Controller.IsValid(); });
			return characters;
		}

		EditorCommandResult Run(EditorContext& context, const Request& request)
		{
			using AnimationGraphMovement::Clip;

			EditorAssetManager* assets = context.GetAssetManager();
			if (!assets)
				return EditorCommandResult::Fail("No project is open (project.open or project.create)");
			if (context.IsPlaying())
				return EditorCommandResult::Fail("The game is running: play.stop first");
			const std::optional<AssetMetadata> model = assets->GetMetadata(request.Model);
			if (!model || model->Type != AssetType::Model)
				return EditorCommandResult::InvalidParameters("The model is not a model of the project");
			// What the parameters alone tell comes first: nothing is loaded, measured or made for a mistake in them.
			if (request.Controller.IsValid() && !request.Path.empty())
				return EditorCommandResult::InvalidParameters("Give a path for a new graph or a controller to fill, not both");
			if (!request.Path.empty())
			{
				if (std::string problem = FindPathProblem(*assets, request.Path); !problem.empty())
					return EditorCommandResult::InvalidParameters(std::move(problem));
			}
			for (const Use use : c_Uses)
			{
				const float speed = request.Speeds[static_cast<size_t>(use)];
				if (speed == 0.0f)
					continue;
				if (use == Use::Idle || !request.Clips[static_cast<size_t>(use)].IsValid())
					return EditorCommandResult::InvalidParameters(fmt::format("There is a speed for '{}', but no clip that moves", UseToString(use)));
				if (!(speed >= c_SlowestSpeed && speed <= c_FastestSpeed))
					return EditorCommandResult::InvalidParameters(fmt::format("The speed of '{}' must be between {} and {} metres per second", UseToString(use), c_SlowestSpeed, c_FastestSpeed));
			}
			std::string error;

			// Who plays it: its skeleton and size are what the clips are measured on.
			Scene* scene = context.GetEditScene().get();
			const Entity character = scene && request.Character.IsValid() ? scene->GetEntityByUUID(request.Character) : Entity();
			if (request.Character.IsValid() && (!character || !character.HasComponent<AnimatorComponent>()))
				return EditorCommandResult::InvalidParameters("The character is no entity of the edited scene with an Animator");
			if (character && !context.CheckSceneEditable(&error))
				return EditorCommandResult::Fail(error);
			AssetHandle skeletonHandle = character ? character.GetComponent<AnimatorComponent>().Skeleton : UUID::Null();
			if (!skeletonHandle.IsValid())
				skeletonHandle = FindSkeleton(*assets, request.Model);
			if (!skeletonHandle.IsValid())
				return EditorCommandResult::InvalidParameters(fmt::format("'{}' has no skeleton: only a model with an armature can be animated", model->Name));
			const Ref<Skeleton> skeleton = AssetManager::LoadAssetSync<Skeleton>(skeletonHandle);
			if (!skeleton)
				return EditorCommandResult::Fail(fmt::format("Loading the skeleton failed: {}", assets->GetAssetError(skeletonHandle)));

			AnimationGraphMovement::Request movement;
			movement.Start = true;
			if (character && request.Scale != 0.0f)
				return EditorCommandResult::InvalidParameters(fmt::format("'{}' plays the graph and has a size of its own: give a scale only with \"entity\": null", character.GetName()));
			movement.CharacterScale = character ? AnimationMath::GetUniformScale(scene->GetWorldTransform(character)) : request.Scale != 0.0f ? request.Scale : 1.0f;
			if (!(movement.CharacterScale > 0.0f) || !std::isfinite(movement.CharacterScale))
			{
				return character ? EditorCommandResult::Fail(fmt::format("'{}' has a scale of 0", character.GetName()))
					: EditorCommandResult::InvalidParameters("The scale must be more than 0");
			}

			// The clips, each with its steps.
			nlohmann::json notes = nlohmann::json::array();
			std::vector<Ref<const ClipFacts>> marks; // Of movement.Clips: what a new clip setup holds; null: none is needed
			std::vector<AssetHandle> named;
			const auto measure = [&](AssetHandle handle, std::optional<Clip>& outClip) -> std::optional<EditorCommandResult>
			{
				const AssetType type = assets->GetAssetType(handle);
				if (type != AssetType::AnimationClip && type != AssetType::AnimationClipSetup)
					return EditorCommandResult::InvalidParameters(fmt::format("{} is no animation clip or clip setup of the project", handle.ToString()));
				outClip = AnimationGraphMovement::Measure(*assets, handle, skeleton.get(), &error);
				if (!outClip)
					return EditorCommandResult::Fail(error);
				if (std::find(named.begin(), named.end(), outClip->Played) != named.end())
					return EditorCommandResult::InvalidParameters(fmt::format("'{}' is chosen twice: each clip is for one thing", outClip->Name));
				named.push_back(outClip->Played);
				return std::nullopt;
			};
			// Whether the other one of walk and run steps forward: then the model faces the right way.
			const auto stepsAheadBesides = [&](Use use)
			{
				const AssetHandle other = request.Clips[static_cast<size_t>(use == Use::Walk ? Use::Run : Use::Walk)];
				const std::optional<ClipMotion> motion = other.IsValid() ? ClipMotion::Measure(*assets, other, nullptr, skeleton.get()) : std::nullopt;
				return motion && motion->Facts && StepsAhead(motion->Facts->GroundVelocity);
			};
			std::vector<Use> uses; // Of movement.Clips
			PerUse<float> paces = {};
			for (const Use use : c_Uses)
			{
				const AssetHandle handle = request.Clips[static_cast<size_t>(use)];
				if (!handle.IsValid())
					continue;
				std::optional<Clip> clip;
				if (std::optional<EditorCommandResult> failure = measure(handle, clip))
					return std::move(*failure);
				if (use == Use::Idle)
				{
					movement.Idle = std::move(clip);
					continue;
				}
				Ref<const ClipFacts> feet;
				const float asked = request.Speeds[static_cast<size_t>(use)];
				if (!clip->Facts)
				{
					// It plays as it was made, wherever the character is as fast as asked, or as characters mostly are.
					const float speed = asked > 0.0f ? asked : GetUsualSpeed(use);
					clip->Guessed = true;
					clip->Facts = CreateRef<const ClipFacts>(ClipFacts { {}, GetUsualVelocity(use) / GetUsualSpeed(use) * speed / movement.CharacterScale });
					notes.push_back(fmt::format("The steps of '{}' cannot be measured ({}): it plays {} at {:.2f} m a second{}, so its feet may slide", clip->Name, clip->Reason,
						DescribeUse(use), speed, asked > 0.0f ? " as it was made" : " as a guess"));
				}
				else if (!StepsAhead(clip->Facts->GroundVelocity) && (use == Use::Walk || use == Use::Run))
				{
					return EditorCommandResult::InvalidParameters(FindMisfit(use, clip->Name, clip->Facts->GroundVelocity, stepsAheadBesides(use)));
				}
				else
				{
					// Many a step to the side goes ahead a little too: it plays the way it is for. What goes another way altogether does not.
					if (StepsAsMeant(use, clip->Facts->GroundVelocity))
						clip->Way = AnimationGraphMovement::GetBlendPoint(GetUsualVelocity(use), 1.0f);
					else
						notes.push_back(fmt::format("The feet of '{}' step {}, so it plays while the character moves that way", clip->Name, ClipMotion::DescribeDirection(clip->Facts->GroundVelocity)));
					if (!clip->Facts->Feet.empty() && clip->SyncEvents.size() < 4 && clip->Setup.empty())
					{
						const Ref<AnimationClip> bare = AssetManager::LoadAssetSync<AnimationClip>(clip->Played);
						if (bare && !bare->GetFacts())
							feet = clip->Facts;
					}
				}
				if (feet)
				{
					// The one somebody made has their sounds and marks.
					for (const AssetHandle referencer : assets->GetReferencers(clip->Played))
					{
						const Ref<AnimationClipSetup> setup = assets->GetAssetType(referencer) == AssetType::AnimationClipSetup ? AssetManager::LoadAssetSync<AnimationClipSetup>(referencer) : nullptr;
						std::optional<Clip> through = setup ? AnimationGraphMovement::Measure(*assets, referencer, skeleton.get()) : std::nullopt;
						if (!through || !HasFeetMarked(*setup, *through))
							continue;
						through->Way = clip->Way;
						clip = std::move(through);
						feet = nullptr;
						break;
					}
				}
				if (feet)
				{
					clip->SyncEvents.clear();
					for (const ClipFootMark& mark : feet->Feet)
						clip->SyncEvents.push_back(MakeAnimationID(FootPhaseToString(mark.Phase)));
					clip->Events = { std::string(AnimationClip::c_FootstepEvent) };
				}
				clip->Pace = asked > 0.0f ? asked : clip->Facts->GetGroundSpeed() * movement.CharacterScale;
				paces[static_cast<size_t>(use)] = clip->Pace;
				movement.Clips.push_back(std::move(*clip));
				marks.push_back(std::move(feet));
				uses.push_back(use);
			}
			if (!request.Clips[static_cast<size_t>(Use::Walk)].IsValid() && !request.Clips[static_cast<size_t>(Use::Run)].IsValid())
				return EditorCommandResult::InvalidParameters("Choose the clip the character walks with");
			if (std::string problem = FindSpeedProblem(paces[static_cast<size_t>(Use::Walk)], paces[static_cast<size_t>(Use::Run)]); !problem.empty())
				return EditorCommandResult::InvalidParameters(std::move(problem));
			for (const AssetHandle handle : request.Others)
			{
				std::optional<Clip> clip;
				if (std::optional<EditorCommandResult> failure = measure(handle, clip))
					return std::move(*failure);
				movement.Actions.push_back(std::move(*clip));
			}
			if (!movement.Idle)
				notes.push_back("Without a clip to stand with, the character walks on the spot while it stands");

			// The graph it goes into.
			const AnimationNodeRegistry& registry = AnimationNodeRegistry::GetProcessRegistry();
			AnimationGraphData empty;
			empty.Graphs.front().ResultPosition = glm::vec2(320.0f, 0.0f);
			std::string controllerPath = request.Path;
			if (request.Controller.IsValid())
			{
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(request.Controller);
				const Ref<AnimationController> controller = metadata && metadata->Type == AssetType::AnimationController ? AssetManager::LoadAssetSync<AnimationController>(request.Controller) : nullptr;
				if (!controller || !controller->IsGraph())
					return EditorCommandResult::InvalidParameters("The controller is no animation graph that loads");
				empty = *controller->GetGraphData();
				controllerPath = metadata->Path;
			}
			else if (controllerPath.empty())
			{
				controllerPath = MakeControllerPath(*assets, request.Model);
			}
			if (character)
			{
				const AssetHandle player = request.Controller.IsValid() ? request.Controller : character.GetComponent<AnimatorComponent>().Controller;
				const PlayerStrafe strafe = PlayerStrafe::Find(context, player);
				movement.Strafes = strafe.Strafes && strafe.HasAimAction;
			}
			// Once without the clip setups: what cannot be made leaves nothing behind.
			if (const AnimationGraphEdit::Result trial = AnimationGraphMovement::Use(empty, registry, movement); !trial.Success)
				return EditorCommandResult::Fail(trial.Error, trial.ErrorKind);

			CreatedAssets created(*assets);
			const auto fail = [&created](std::string message, EditorCommandError kind = EditorCommandError::Failed)
			{
				created.Discard();
				return EditorCommandResult::Fail(std::move(message), kind);
			};
			const std::string stem = FileSystem::ToUTF8(FileSystem::FromUTF8(controllerPath).stem());
			nlohmann::json setups = nlohmann::json::array();
			for (size_t index = 0; index < movement.Clips.size(); index++)
			{
				if (!marks[index])
					continue;
				Clip& clip = movement.Clips[index];
				AnimationClipSetupData data;
				data.Clip = clip.Played;
				for (AnimationEventTrack& track : AnimationClip::MakeFeetTracks(*marks[index], clip.Duration))
				{
					track.Measured = true;
					data.Tracks.push_back(std::move(track));
				}
				const std::optional<std::string> document = ClipSetupEdit::CheckEventTimes(data, clip.Duration, &error) ? ClipSetupEdit::BuildDocument(data, &error) : std::nullopt;
				if (!document)
					return fail(fmt::format("The clip setup of '{}': {}", clip.Name, error));
				// The clip's name first: names under pictures are cut at their end.
				const std::string path = CommandUtils::MakeUniqueAssetPath(*assets, GetFolder(controllerPath), fmt::format("{}.{}", clip.Name, stem),
					GetNativeAssetExtension(AssetType::AnimationClipSetup), fmt::format("{}.Clip{}", stem, index));
				const AssetHandle setup = created.Create(path, *document, error);
				if (!setup.IsValid())
					return fail(error);
				clip.Asset = setup;
				setups.push_back({ { "clip", UUIDToJson(clip.Played) }, { "name", clip.Name }, { "setup", UUIDToJson(setup) }, { "path", created.Get().back().second } });
			}
			AnimationGraphEdit::Result edit = AnimationGraphMovement::Use(empty, registry, movement);
			const std::optional<std::string> document = edit.Success ? AssetEdit::BuildGraphDocument(*edit.Data, registry, &error) : std::nullopt;
			if (!document)
				return fail(edit.Success ? error : edit.Error, edit.Success ? EditorCommandError::Failed : edit.ErrorKind);

			const std::string name = fmt::format("Make {} walk", model->Name);
			AssetHandle controller = request.Controller;
			Scope<EditorAction> filled;
			if (controller.IsValid())
			{
				EditorCommandError kind = EditorCommandError::Failed;
				filled = AssetEdit::WriteControllerDocument(context, controller, *document, name, {}, &error, &kind);
				if (!filled)
					return fail(error, kind);
			}
			else
			{
				controller = created.Create(controllerPath, *document, error);
				if (!controller.IsValid())
					return fail(error);
				controllerPath = created.Get().back().second;
			}
			const Ref<AnimationController> loaded = AssetManager::LoadAssetSync<AnimationController>(controller);
			if (!loaded)
			{
				const std::string reason = assets->GetAssetError(controller);
				// The filled graph is emptied again before the clip setups it names go.
				if (filled && !filled->Undo(&error))
					ST_WARN("animgraph.startLocomotion: '{}' stays filled: {}", controllerPath, error);
				return fail(fmt::format("Loading the graph failed: {}", reason));
			}

			// One step: the files, the graph and the character that plays it.
			Scope<EditorActionGroup> step = CreateScope<EditorActionGroup>(name);
			created.AddTo(*step);
			step->Add(std::move(filled));
			AssetHandle replaced = UUID::Null();
			if (character && character.GetComponent<AnimatorComponent>().Controller != controller)
			{
				replaced = character.GetComponent<AnimatorComponent>().Controller;
				SceneEditTransaction transaction(*scene, name, { request.Character });
				Entity playing = character;
				playing.GetComponent<AnimatorComponent>().Controller = controller;
				playing.MarkModified<AnimatorComponent>();
				step->Add(transaction.TakeAction());
			}
			context.GetUndoStack().Record(std::move(step));

			nlohmann::json value = std::move(edit.Value);
			for (nlohmann::json& note : value["notes"])
				notes.push_back(std::move(note));
			value["notes"] = std::move(notes);
			value.erase("added");
			value.erase("reached");
			// The clips are told in the order they were asked for.
			for (size_t index = 0; index < std::min(uses.size(), value["clips"].size()); index++)
				value["clips"][index]["use"] = UseToString(uses[index]);
			value["controller"] = UUIDToJson(controller);
			value["path"] = controllerPath;
			value["scale"] = FloatToJson(movement.CharacterScale);
			value["entity"] = character ? UUIDToJson(request.Character) : nlohmann::json();
			if (replaced.IsValid())
				value["replaced"] = UUIDToJson(replaced);
			value["idle"] = movement.Idle ? nlohmann::json { { "clip", UUIDToJson(movement.Idle->Asset) }, { "name", movement.Idle->Name } } : nlohmann::json();
			value["setups"] = std::move(setups);
			value["compiles"] = loaded->GetGraph() != nullptr;
			value["problem"] = loaded->GetGraphProblem();
			return EditorCommandResult::Ok(std::move(value));
		}

	}

}
