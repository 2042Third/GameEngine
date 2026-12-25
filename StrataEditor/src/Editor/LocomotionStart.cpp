#include "Editor/LocomotionStart.h"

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
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cmath>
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

		// "walkback" as the known words it is made of, longest first; nothing when some of it is none. Single letters do not count.
		bool SplitWords(std::string_view text, std::vector<std::string>& outWords)
		{
			if (text.empty())
				return true;
			for (size_t length = text.size(); length > 1; length--)
			{
				if (!FindWord(text.substr(0, length)))
					continue;
				outWords.emplace_back(text.substr(0, length));
				if (SplitWords(text.substr(length), outWords))
					return true;
				outWords.pop_back();
			}
			return false;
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
				std::vector<std::string> split;
				if (!FindWord(part) && SplitWords(part, split))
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
				std::string name = clips[index].Name.empty() ? std::string("Clip") : clips[index].Name;
				name = name.substr(0, AnimationGraphData::c_MaxNameLength);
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

		std::string FindMisfit(Use use, const std::string& name, glm::vec2 groundVelocity)
		{
			if (use != Use::Walk && use != Use::Run)
				return {};
			const glm::vec2 way = AnimationGraphMovement::GetBlendPoint(groundVelocity, 1.0f);
			if (way.y > std::abs(way.x))
				return {};
			return fmt::format("The feet of '{}' step {}, not forward. If it is a {}, the model faces the wrong way: in Blender its front must face -Y "
				"(what Numpad 1 looks at); turn it there and export it again", name, ClipMotion::DescribeDirection(groundVelocity), use == Use::Walk ? "walk" : "run");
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
			movement.CharacterScale = character ? AnimationMath::GetUniformScale(scene->GetWorldTransform(character)) : 1.0f;
			if (!(movement.CharacterScale > 0.0f))
				return EditorCommandResult::Fail(fmt::format("'{}' has a scale of 0", character.GetName()));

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
				if (!clip->Facts)
				{
					clip->Guessed = true;
					clip->Facts = CreateRef<const ClipFacts>(ClipFacts { {}, GetUsualVelocity(use) / movement.CharacterScale });
					notes.push_back(fmt::format("The steps of '{}' cannot be measured ({}): it plays {} at {:.1f} m a second as a guess, so its feet may slide", clip->Name, clip->Reason,
						DescribeUse(use), glm::length(GetUsualVelocity(use))));
				}
				else if (const std::string misfit = FindMisfit(use, clip->Name, clip->Facts->GroundVelocity); !misfit.empty())
				{
					return EditorCommandResult::InvalidParameters(misfit);
				}
				else
				{
					const glm::vec2 way = AnimationGraphMovement::GetBlendPoint(clip->Facts->GroundVelocity, 1.0f);
					const glm::vec2 meant = AnimationGraphMovement::GetBlendPoint(GetUsualVelocity(use), 1.0f);
					// Many a step to the side goes ahead a little too: it plays the way it is for. What goes another way altogether does not.
					if (glm::dot(way, meant) >= 0.5f)
						clip->Way = meant;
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
				movement.Clips.push_back(std::move(*clip));
				marks.push_back(std::move(feet));
			}
			if (!request.Clips[static_cast<size_t>(Use::Walk)].IsValid() && !request.Clips[static_cast<size_t>(Use::Run)].IsValid())
				return EditorCommandResult::InvalidParameters("Choose the clip the character walks with");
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
			const auto getFolder = [](const std::string& path) { return path.find('/') == std::string::npos ? std::string() : path.substr(0, path.rfind('/')); };
			if (request.Controller.IsValid())
			{
				const std::optional<AssetMetadata> metadata = assets->GetMetadata(request.Controller);
				const Ref<AnimationController> controller = metadata && metadata->Type == AssetType::AnimationController ? AssetManager::LoadAssetSync<AnimationController>(request.Controller) : nullptr;
				if (!controller || !controller->IsGraph())
					return EditorCommandResult::InvalidParameters("The controller is no animation graph that loads");
				if (!request.Path.empty())
					return EditorCommandResult::InvalidParameters("Give a path for a new graph or a controller to fill, not both");
				empty = *controller->GetGraphData();
				controllerPath = metadata->Path;
			}
			else if (controllerPath.empty())
			{
				controllerPath = CommandUtils::MakeUniqueAssetPath(*assets, getFolder(model->Path), FileSystem::ToUTF8(FileSystem::FromUTF8(model->Path).stem()),
					GetNativeAssetExtension(AssetType::AnimationController), "Character");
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
					data.Tracks.push_back(std::move(track));
				const std::optional<std::string> document = ClipSetupEdit::CheckEventTimes(data, clip.Duration, &error) ? ClipSetupEdit::BuildDocument(data, &error) : std::nullopt;
				if (!document)
					return fail(fmt::format("The clip setup of '{}': {}", clip.Name, error));
				const std::string path = CommandUtils::MakeUniqueAssetPath(*assets, getFolder(controllerPath), fmt::format("{}.{}", stem, clip.Name),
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
				return fail(fmt::format("Loading the graph failed: {}", assets->GetAssetError(controller)));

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
			value["controller"] = UUIDToJson(controller);
			value["path"] = controllerPath;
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
