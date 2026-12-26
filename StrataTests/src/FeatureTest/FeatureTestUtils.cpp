#include "FeatureTest/FeatureTestUtils.h"

#include "Scripting/ScriptTestUtils.h"
#include "Strata/Animation/AnimationClip.h"
#include "Strata/Animation/AnimationComponents.h"
#include "Strata/Animation/AnimationSystem.h"
#include "Strata/Animation/AnimatorInstance.h"
#include "Strata/Animation/Graph/AnimationGraphDefinition.h"
#include "Strata/Animation/Graph/AnimationGraphInstance.h"
#include "Strata/Animation/Graph/Blend2DNode.h"
#include "Strata/Animation/Graph/ClipNode.h"
#include "Strata/Animation/Skeleton.h"
#include "Strata/Asset/AssetImporter.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/GameUI/GameUIScene.h"
#include "Strata/Input/Input.h"
#include "Strata/Input/InputActions.h"
#include "Strata/Physics/PhysicsSystem.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/SceneSerializer.h"
#include "Strata/Scene/SceneServices.h"
#include "Strata/Scripting/ScriptSystem.h"
#include "Strata/Scripting/ScriptTypes.h"
#include "Strata/Scripting/ScriptingComponents.h"
#include "TestHelpers.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <optional>
#include <variant>

namespace Strata::Tests
{

	namespace
	{

		struct ExpectedLogMessage
		{
			LogLevel Level = LogLevel::Info;
			std::string_view Text;
			bool Exact = true; // Otherwise the message only has to contain Text
		};

		// Messages the feature scripts log on purpose (LogFeatures and ExceptionProbe in StrataTests/FeatureTest/Scripts).
		constexpr ExpectedLogMessage c_ExpectedLogMessages[] = {
			{ LogLevel::Trace, "FeatureTest trace: 1" },
			{ LogLevel::Info, "FeatureTest info: text 2.5 false" },
			{ LogLevel::Warn, "FeatureTest expected warning: true, 7, 0.5, (1, 2), (1, 2, 3), (1, 2, 3, 4), quat(0, 0, 0, 1), Entity(42), Asset(43)" },
			{ LogLevel::Error, "FeatureTest expected error: scripts report errors" },
			{ LogLevel::Error, "threw an exception in OnUpdate: FeatureTest: deliberate exception. The script is disabled.", false },
		};

		bool Matches(const LogEntry& entry, const ExpectedLogMessage& expected)
		{
			if (entry.Logger != "Script" || entry.Level != expected.Level)
				return false;
			return expected.Exact ? entry.Message == expected.Text : entry.Message.find(expected.Text) != std::string::npos;
		}

		Entity RequireEntity(Scene& scene, std::string_view name)
		{
			const Entity entity = scene.FindEntityByName(name);
			INFO("Entity '", std::string(name), "' of the feature scene");
			REQUIRE(entity.IsValid());
			return entity;
		}

		// The input InputFeatures expects around its press frame (see InputFeatures.cpp).
		void SimulateInput(int32_t frame, int32_t pressFrame)
		{
			if (frame == pressFrame - 1)
			{
				Input::ProcessMouseMove({ 100.0f, 60.0f });
			}
			else if (frame == pressFrame)
			{
				Input::ProcessKey(Key::Space, true);
				Input::ProcessMouseButton(Mouse::ButtonLeft, true);
				Input::ProcessMouseMove({ 120.0f, 50.0f });
				Input::ProcessScroll({ 0.0f, 2.0f });
				// Gamepad 0 connects with A down, the left stick at full tilt and the right trigger half pressed.
				const float axes[c_GamepadAxisCount] = { 0.6f, 0.8f, 0.0f, 0.0f, 0.0f, 0.5f };
				bool buttons[c_GamepadButtonCount] = {};
				buttons[static_cast<size_t>(GamepadButton::A)] = true;
				Input::ProcessGamepad(0, true, axes, buttons);
			}
			else if (frame == pressFrame + 2)
			{
				Input::ProcessKey(Key::Space, false);
				Input::ProcessMouseButton(Mouse::ButtonLeft, false);
				const float axes[c_GamepadAxisCount] = {};
				const bool buttons[c_GamepadButtonCount] = {};
				Input::ProcessGamepad(0, true, axes, buttons);
			}
		}

		// A UI element of the feature canvas where the player sees it: its rect in input coordinates.
		UIBox FindUIElement(Scene& scene, std::string_view name)
		{
			GameUIScene& ui = GameUIScene::Get(scene);
			const UIInputScreen input = GameUIScene::GetInputScreen();
			UICanvasView view;
			uint32_t element = 0;
			INFO("UI element '", std::string(name), "' of the feature scene");
			REQUIRE(ui.FindElement(RequireEntity(scene, name).GetHandle(), input.Screen, view, element));
			const UIBox box = ui.GetElementBox(view, element);
			return UIBox { box.Min * view.Scale / input.InputToPixels, box.Size * view.Scale / input.InputToPixels };
		}

		// How many frames after its click frame UIFeatures' scenario gives its last input (Escape goes up; see UIFeatures.cpp).
		constexpr int32_t c_UIScenarioLastFrame = 18;

		// The player UIFeatures expects around its click frame (see UIFeatures.cpp), as device input.
		void SimulateUIInput(Scene& scene, int32_t frame, int32_t clickFrame)
		{
			switch (frame - clickFrame)
			{
				case -1:
					Input::ProcessMouseMove(FindUIElement(scene, "Play Button").GetCenter());
					break;
				case 0:
					Input::ProcessMouseButton(Mouse::ButtonLeft, true);
					break;
				case 2:
					Input::ProcessMouseMove(FindUIElement(scene, "Sound Toggle").GetCenter());
					Input::ProcessMouseButton(Mouse::ButtonLeft, true);
					break;
				case 4:
				{
					const UIBox slider = FindUIElement(scene, "Volume Slider");
					Input::ProcessMouseMove({ slider.Min.x + 1.0f, slider.GetCenter().y });
					Input::ProcessMouseButton(Mouse::ButtonLeft, true);
					break;
				}
				case 5:
				{
					const UIBox slider = FindUIElement(scene, "Volume Slider");
					Input::ProcessMouseMove({ slider.GetMax().x + slider.Size.x, slider.GetCenter().y });
					break;
				}
				case 1:
				case 3:
				case 6:
					Input::ProcessMouseButton(Mouse::ButtonLeft, false);
					break;
				case 7:
					Input::ProcessKey(Key::Up, true);
					break;
				case 8:
					Input::ProcessKey(Key::Up, false);
					Input::ProcessText('O');
					Input::ProcessText('K');
					break;
				case 9:
				case 10:
				{
					// Gamepad 1 (InputFeatures watches gamepad 0): B down, then up.
					const float axes[c_GamepadAxisCount] = {};
					bool buttons[c_GamepadButtonCount] = {};
					buttons[static_cast<size_t>(GamepadButton::B)] = frame - clickFrame == 9;
					Input::ProcessGamepad(1, true, axes, buttons);
					if (frame - clickFrame == 10)
						Input::ProcessKey(Key::Enter, true);
					break;
				}
				case 11:
					Input::ProcessKey(Key::Enter, false);
					break;
				case 12:
					Input::ProcessMouseMove(FindUIElement(scene, "Name Field").GetCenter());
					Input::ProcessMouseButton(Mouse::ButtonLeft, true);
					break;
				case 13:
					Input::ProcessMouseButton(Mouse::ButtonLeft, false);
					Input::ProcessKey(Key::End, true);
					break;
				case 14:
					Input::ProcessKey(Key::End, false);
					Input::ProcessKey(Key::Backspace, true);
					break;
				case 15:
					Input::ProcessKey(Key::Backspace, false);
					Input::ProcessText('u');
					Input::ProcessText('m');
					break;
				case 16:
					Input::ProcessKey(Key::Enter, true);
					break;
				case 17:
					Input::ProcessKey(Key::Enter, false);
					Input::ProcessKey(Key::Escape, true);
					break;
				case c_UIScenarioLastFrame:
					Input::ProcessKey(Key::Escape, false);
					break;
				default:
					break;
			}
		}

		// Leaves the global input state clean for other tests, also when a check fails.
		struct ScopedInput
		{
			ScopedInput()
			{
				Input::Reset();
				Input::SetViewport({ 0.0f, 0.0f }, { 0.0f, 0.0f });
			}

			~ScopedInput()
			{
				Input::Reset();
			}

			ScopedInput(const ScopedInput&) = delete;
			ScopedInput& operator=(const ScopedInput&) = delete;
		};

		// Every live instance of a feature script (a class with the fields Checks, Failure and Completed) completed without
		// a failed check. Returns the number of instances checked.
		int32_t CheckFeatureScripts(Scene& scene, const ScriptSystem& system, const ScriptEngine& engine)
		{
			int32_t checked = 0;
			for (const Entity entity : scene.GetEntitiesInHierarchyOrder())
			{
				const ScriptComponent* scripts = entity.TryGetComponent<ScriptComponent>();
				if (!scripts)
					continue;

				for (const ScriptEntry& entry : scripts->Scripts)
				{
					const ScriptClassInfo* info = engine.FindClass(entry.ClassName);
					INFO("Script ", entry.ClassName, " on entity '", entity.GetName(), "'");
					REQUIRE_MESSAGE(info, "the feature script module has no such class");
					if (!info->FindField("Checks") || !info->FindField("Failure") || !info->FindField("Completed"))
						continue;

					const std::optional<PropertyValue> failure = system.GetFieldValue(entity, entry.ClassName, "Failure");
					const std::optional<PropertyValue> completed = system.GetFieldValue(entity, entry.ClassName, "Completed");
					const std::optional<PropertyValue> checks = system.GetFieldValue(entity, entry.ClassName, "Checks");
					REQUIRE_MESSAGE((failure && completed && checks), "the script has no live instance");
					const std::string& failedCheck = std::get<std::string>(*failure);
					CHECK_MESSAGE(failedCheck.empty(), "failed check: ", failedCheck);
					CHECK_MESSAGE(std::get<bool>(*completed), "the script did not complete its scenario (", std::get<int32_t>(*checks), " checks ran)");
					CHECK(std::get<int32_t>(*checks) > 0);
					checked++;
				}
			}
			return checked;
		}

		// Every ScriptCallback value (derived from their names, so new callbacks are included).
		std::vector<ScriptCallback> GetScriptCallbacks()
		{
			std::vector<ScriptCallback> callbacks;
			for (uint32_t value = 0; value < 256; value++)
			{
				const ScriptCallback callback = static_cast<ScriptCallback>(value);
				if (std::string_view(ScriptCallbackToString(callback)) != "Unknown")
					callbacks.push_back(callback);
			}
			return callbacks;
		}

		std::vector<std::string> GetJournal(Scene& scene)
		{
			const Entity journal = RequireEntity(scene, "Journal");
			REQUIRE(journal.HasComponent<TextComponent>());
			const std::string& text = journal.GetComponent<TextComponent>().Text;

			std::vector<std::string> entries;
			size_t start = 0;
			while (start < text.size())
			{
				size_t end = text.find(';', start);
				if (end == std::string::npos)
					end = text.size();
				if (end > start)
					entries.push_back(text.substr(start, end - start));
				start = end + 1;
			}
			return entries;
		}

	}

	std::filesystem::path GetFeatureProjectSourceDirectory()
	{
		return FileSystem::FromUTF8(STRATA_FEATURE_TEST_DIR);
	}

	std::filesystem::path GetFeatureScriptModule()
	{
		return GetTestScriptModule(STRATA_TEST_SCRIPTS_FEATURETEST);
	}

	std::filesystem::path CopyFeatureProject(const std::filesystem::path& directory)
	{
		const std::filesystem::path source = GetFeatureProjectSourceDirectory();
		const std::filesystem::path projectFile = directory / "FeatureTest.stproj";
		REQUIRE(FileSystem::Copy(source / "FeatureTest.stproj", projectFile));
		REQUIRE(FileSystem::CopyDirectory(source / "Assets", directory / "Assets"));
		return projectFile;
	}

	void LoadAllAssets(AssetManagerBase& manager)
	{
		for (const AssetMetadata& metadata : manager.GetAllMetadata())
		{
			if (metadata.IsBuiltin())
				continue;
			INFO("Asset ", metadata.Path, " ", metadata.SubAssetKey);
			const bool loaded = manager.LoadAssetSync(metadata.Handle) != nullptr;
			CHECK_MESSAGE(loaded, manager.GetAssetError(metadata.Handle));
		}
	}

	////////////////////////////////////////////////////////////////////////////////
	// FeatureProject
	////////////////////////////////////////////////////////////////////////////////

	FeatureProject::FeatureProject()
		: m_Directory(CreateTemporaryDirectory("FeatureProject")), m_PreviousAssetManager(AssetManager::GetActive()), m_PreviousProject(Project::GetActive())
	{
		std::string error;
		m_Project = Project::Load(CopyFeatureProject(m_Directory), &error);
		REQUIRE_MESSAGE(m_Project, error);
		REQUIRE(m_Project->GetSettingsProblems().empty());
		m_SettingsProvider = CreateScope<EngineServices::ScopedProvider<IProjectSettings>>(m_Project->GetSettings());

		EditorAssetManagerSpecification specification;
		specification.AssetDirectory = m_Project->GetAssetDirectory();
		specification.CacheDirectory = m_Project->GetCacheDirectory();
		specification.WatchFiles = false;
		m_AssetManager = CreateRef<EditorAssetManager>(specification);
		m_AssetManager->Scan();

		AssetManager::SetActive(m_AssetManager);
		Project::SetActive(m_Project);
	}

	FeatureProject::~FeatureProject()
	{
		AssetManager::SetActive(m_PreviousAssetManager);
		Project::SetActive(m_PreviousProject);
	}

	Ref<Scene> FeatureProject::LoadStartScene() const
	{
		const AssetHandle handle = m_Project->GetConfig().StartScene;
		REQUIRE(m_AssetManager->GetAssetType(handle) == AssetType::Scene);
		const Ref<SceneAsset> asset = AssetManager::LoadAssetSync<SceneAsset>(handle);
		REQUIRE_MESSAGE(asset, m_AssetManager->GetAssetError(handle));

		// What the loader could not read as written fails the test (the scene asset only logs it).
		for (const std::string& warning : asset->GetWarnings())
			FAIL_CHECK("Loading the feature scene warned: ", warning);
		std::string error;
		Ref<Scene> scene = asset->CreateScene(&error);
		REQUIRE_MESSAGE(scene, error);
		return scene;
	}

	////////////////////////////////////////////////////////////////////////////////
	// Logs
	////////////////////////////////////////////////////////////////////////////////

	ScopedScriptLogLevel::ScopedScriptLogLevel()
		: m_Previous(Log::GetScriptLogger()->level())
	{
		Log::GetScriptLogger()->set_level(spdlog::level::trace);
	}

	ScopedScriptLogLevel::~ScopedScriptLogLevel()
	{
		Log::GetScriptLogger()->set_level(m_Previous);
	}

	////////////////////////////////////////////////////////////////////////////////
	// Feature runs
	////////////////////////////////////////////////////////////////////////////////

	void PlayFeatureScene(Scene& scene, ScriptEngine& engine, const std::function<void()>& advanceFrame)
	{
		ScopedInput input;
		REQUIRE(scene.IsRunning());
		const int32_t pressFrame = GetField<int32_t>(GetScriptSystem(scene), RequireEntity(scene, "Input Features"), "InputFeatures", "PressFrame");
		REQUIRE(pressFrame > 1);
		REQUIRE(pressFrame + 2 < c_FeatureReloadFrame);
		// The player's UI input comes after InputFeatures' (which checks that no mouse button is down before its press).
		const int32_t clickFrame = GetField<int32_t>(GetScriptSystem(scene), RequireEntity(scene, "UI Features"), "UIFeatures", "ClickFrame");
		REQUIRE(clickFrame - 1 > pressFrame + 2);
		// The whole UI scenario ends before the hot reload, which would land in the middle of a field's editing.
		REQUIRE(clickFrame + c_UIScenarioLastFrame < c_FeatureReloadFrame);

		for (int32_t frame = 0; frame < c_FeatureFrames; frame++)
		{
			INFO("Frame ", frame);
			Input::BeginFrame();
			SimulateInput(frame, pressFrame);
			SimulateUIInput(scene, frame, clickFrame);
			// Where Application updates them: after the frame's input is in.
			InputActions::Update();
			advanceFrame();
			REQUIRE_FALSE(engine.IsFaulted());
			// The scene's caches (world transforms, activity, hierarchy links, lookup indices) match a full recomputation after
			// every frame, in every runner and configuration.
			std::string error;
			REQUIRE_MESSAGE(scene.ValidateWorldTransforms(&error), error);
			REQUIRE_MESSAGE(scene.ValidateHierarchy(&error), error);
			REQUIRE_MESSAGE(scene.ValidateInterpolation(&error), error);
			if (GameUIScene* ui = GameUIScene::Find(scene))
				REQUIRE_MESSAGE(ui->Validate(&error), error);
			if (frame == c_FeatureReloadFrame)
				REQUIRE_MESSAGE(engine.Reload(&error), error);
		}
	}

	void CheckFeatureResults(Scene& scene, const ScriptEngine& engine)
	{
		const ScriptSystem& system = GetScriptSystem(scene);
		// Every FeatureScript instance alive at the end: the authored ones, the crates and the physics probes.
		CHECK(CheckFeatureScripts(scene, system, engine) >= 20);

		// One update per frame, across the hot reload (fields survive it).
		CHECK(GetField<int32_t>(system, RequireEntity(scene, "Field Features"), "FieldFeatures", "Count") == -7 + c_FeatureFrames);
		CHECK(GetField<int32_t>(system, RequireEntity(scene, "Lifecycle Features"), "LifecycleFeatures", "Reloads") == 1);
		// Runs that interpolate drew frames between two steps' poses (the scripts checked them).
		if (scene.IsInterpolationEnabled())
			CHECK(GetField<int32_t>(system, RequireEntity(scene, "Interpolation Features"), "InterpolationFeatures", "BetweenSteps") > 0);

		// The bodies rest where the physics probes saw them.
		int32_t bodies = 0;
		for (const Entity entity : scene.GetEntitiesInHierarchyOrder())
		{
			if (!system.HasInstance(entity, "PhysicsFeatures"))
				continue;
			INFO("Body ", entity.GetName());
			const float restHeight = GetField<float>(system, entity, "PhysicsFeatures", "RestHeight");
			const float tolerance = GetField<float>(system, entity, "PhysicsFeatures", "Tolerance");
			const float height = scene.GetWorldTransform(entity)[3].y;
			CHECK(std::abs(height - restHeight) <= tolerance);
			bodies++;
		}
		CHECK(bodies == 3);

		// The scene's physics capacities (a scene setting: non-default in every field, so they prove that they serialize) sized
		// its world's room, and sufficed: it never grew. (Its MaxBodyPairs, a 0.4.0 key box3d has no use for, loads without a
		// warning.)
		const PhysicsCapacitySettings& capacity = scene.GetSettings().PhysicsCapacity;
		CHECK(capacity.MaxBodies != PhysicsCapacitySettings().MaxBodies);
		CHECK(capacity.MaxContactConstraints != PhysicsCapacitySettings().MaxContactConstraints);
		const PhysicsSystem* physics = scene.GetSystem<PhysicsSystem>();
		REQUIRE(physics != nullptr);
		const PhysicsStats physicsStats = physics->GetStats();
		CHECK(physicsStats.MaxBodies == capacity.MaxBodies);
		CHECK(physicsStats.MaxContactConstraints == capacity.MaxContactConstraints);
		CHECK(physicsStats.BodyOverflowCount == 0);
		CHECK(physicsStats.GrowthCount == 0);

		// The project's collision layers (names and a matrix that is not the default) reached the running scene: Feature.stscene
		// stores none, so they came from FeatureTest.stproj; the feature scripts read them (PhysicsApiFeatures).
		const PhysicsLayerSettings& layers = scene.GetPhysicsLayers();
		CHECK(layers.Names[3] == "Triggers");
		CHECK_FALSE(layers.IsDefaultMatrix());
		CHECK_FALSE(physics->DoLayersCollide(7, 7));
		CHECK(physics->DoLayersCollide(8, 9)); // A script turned the pair off and on again

		// The joint rig: the weld that cannot hold its weight broke (the weight lies on the rig's floor), every other joint type
		// is simulated, and the disabled copies never were.
		IJointControl* joints = scene.GetService<IJointControl>();
		REQUIRE(joints != nullptr);
		CHECK(joints->GetJointState(RequireEntity(scene, "Weld Joint"))->State == PhysicsJointState::Broken);
		CHECK(scene.GetWorldTransform(RequireEntity(scene, "Welded Weight"))[3].y < 1.0f);
		for (const char* name : { "Flap Hinge", "Block Rail", "Bob Socket", "Rope Joint", "Wheel Mount", "Crate Motor", "Script Door Hinge" })
		{
			INFO("Joint ", name);
			CHECK(joints->GetJointState(RequireEntity(scene, name))->State == PhysicsJointState::Active);
		}
		CHECK(physicsStats.Joints.Joints == 15);
		CHECK(physicsStats.Joints.Disabled == 7);
		// The script's door (JointFeatures) was let go of, and the joints it made for its checks are gone.
		CHECK(physicsStats.Joints.Grabs == 0);
		CHECK_FALSE(scene.FindEntityByName("Script Spare Joint").IsValid());

		// The fragile probe destroyed itself when it landed (inside its OnCollisionEnter).
		CHECK_FALSE(scene.FindEntityByName("Fragile Probe").IsValid());

		// The animation graphs ran in the Animation system: the arm graph with the values its script gave it, the values graph
		// with its value nodes updated.
		const AnimationSystem* animation = scene.GetSystem<AnimationSystem>();
		REQUIRE(animation != nullptr);
		const AnimationGraphInstance* armGraph = animation->FindGraphInstance(RequireEntity(scene, "Graph Rig"));
		REQUIRE(armGraph != nullptr);
		const int32_t speed = armGraph->FindParameter("Speed");
		REQUIRE(speed >= 0);
		CHECK(armGraph->GetParameters()[static_cast<size_t>(speed)].Float == 0.75f);
		const AnimationGraphInstance* valuesGraph = animation->FindGraphInstance(RequireEntity(scene, "Values Rig"));
		REQUIRE(valuesGraph != nullptr);
		CHECK(valuesGraph->GetActiveNodes().size() > 10);
		// The clip rig's graph plays the clip setup Swing.stclip (its script heard the setup's events).
		const AnimationGraphInstance* clipGraph = animation->FindGraphInstance(RequireEntity(scene, "Clip Rig"));
		REQUIRE(clipGraph != nullptr);
		CHECK(GetField<int32_t>(system, RequireEntity(scene, "Clip Rig"), "ClipEventFeatures", "Steps") >= 2);
		// The states graph, whose states its script forced (AnimationStateFeatures).
		REQUIRE(animation->FindGraphInstance(RequireEntity(scene, "States Rig")) != nullptr);
		// The walker goes to its right at half a metre a second (MovementFeatures): Side filled itself, Forward has what the script set,
		// and the step to the right plays as fast as its stride (a unit a second, at half size) takes for the metre a second it stands for.
		// That stride is the mirror image of the StepLeft kept beside the model, not of the model's own, which covers half as much.
		const AnimationGraphInstance* walkerGraph = animation->FindGraphInstance(RequireEntity(scene, "Walker Rig"));
		REQUIRE(walkerGraph != nullptr);
		const int32_t side = walkerGraph->FindParameter("Side");
		const int32_t forward = walkerGraph->FindParameter("Forward");
		REQUIRE(side >= 0);
		REQUIRE(forward >= 0);
		CHECK(walkerGraph->GetParameters()[static_cast<size_t>(side)].Float == doctest::Approx(0.5f).epsilon(0.02));
		CHECK(walkerGraph->GetParameters()[static_cast<size_t>(forward)].Float == -0.25f);
		const ClipNode* step = static_cast<const ClipNode*>(walkerGraph->GetNode(walkerGraph->GetDefinition().FindNode("StepRightClip")));
		REQUIRE(step != nullptr);
		CHECK(step->GetPlaybackSpeed() == doctest::Approx(2.0f).epsilon(0.02));
		// The step back, a clip the model does not have, plays with it, and so does the standing pose, which holds neither up: a stride
		// takes half a second as with the steps alone.
		const ClipNode* back = static_cast<const ClipNode*>(walkerGraph->GetNode(walkerGraph->GetDefinition().FindNode("StepBackClip")));
		REQUIRE(back != nullptr);
		CHECK(back->HasClip());
		CHECK(back->GetPlaybackSpeed() == doctest::Approx(2.0f).epsilon(0.02));
		const Blend2DNode* movement = static_cast<const Blend2DNode*>(walkerGraph->GetNode(walkerGraph->GetDefinition().FindNode("Movement2")));
		REQUIRE(movement != nullptr);
		std::vector<float> shares(4);
		movement->GetWeights().GetSourceWeights(shares);
		CHECK(shares[0] == doctest::Approx(0.0f)); // To the left
		CHECK(shares[1] == doctest::Approx(0.5f).epsilon(0.03));
		CHECK(shares[2] == doctest::Approx(0.25f).epsilon(0.03));
		CHECK(shares[3] == doctest::Approx(0.25f).epsilon(0.03));
		CHECK(movement->GetDuration() == doctest::Approx(0.5f).epsilon(0.02));
		CHECK(animation->GetStats().Graphs == 5);
		// The strider steps to its left with the clip the import drafted from its walk: its feet stay on their sides.
		const Entity strider = RequireEntity(scene, "Strider Rig");
		const AnimatorInstance* stride = animation->FindInstance(strider);
		REQUIRE(stride != nullptr);
		CHECK(stride->IsPlaying());
		CHECK(strider.GetComponent<AnimatorComponent>().Clip == DeriveSubAssetHandle(UUID(0xF7A000000000A180ull), "Animation/StrideLeft"));
		IAnimatorControl* animators = scene.GetService<IAnimatorControl>();
		REQUIRE(animators != nullptr);
		const std::optional<glm::mat4> leftFoot = animators->GetJointTransform(strider, "Foot.L");
		const std::optional<glm::mat4> rightFoot = animators->GetJointTransform(strider, "Foot.R");
		REQUIRE(leftFoot);
		REQUIRE(rightFoot);
		CHECK((*leftFoot)[3].x - (*rightFoot)[3].x > 0.02f);
		// Over the clip a foot goes much further to the side than ahead, which a walk's does not.
		const Ref<AnimationClip> strideClip = AssetManager::LoadAssetSync<AnimationClip>(strider.GetComponent<AnimatorComponent>().Clip);
		const Ref<Skeleton> striderJoints = AssetManager::LoadAssetSync<Skeleton>(strider.GetComponent<AnimatorComponent>().Skeleton);
		REQUIRE(strideClip);
		REQUIRE(striderJoints);
		const JointIndex foot = striderJoints->FindJoint("Foot.L");
		REQUIRE(foot != c_NoJoint);
		glm::vec3 low(std::numeric_limits<float>::max());
		glm::vec3 high(std::numeric_limits<float>::lowest());
		for (int sample = 0; sample <= 32; sample++)
		{
			std::vector<JointPose> pose(striderJoints->GetRestPose().begin(), striderJoints->GetRestPose().end());
			strideClip->Sample(strideClip->Bind(*striderJoints), strideClip->GetDuration() * static_cast<float>(sample) / 32.0f, pose);
			std::vector<glm::mat4> model(pose.size());
			striderJoints->ComputeModelTransforms(pose, model);
			low = glm::min(low, glm::vec3(model[foot][3]));
			high = glm::max(high, glm::vec3(model[foot][3]));
		}
		CHECK(high.x - low.x > 3.0f * (high.z - low.z));
	}

	int32_t PlayFeatureQuitFrame(Scene& scene, ScriptEngine& engine, const std::function<void()>& advanceFrame)
	{
		ScriptSystem& system = GetScriptSystem(scene);
		const Entity gameFeatures = RequireEntity(scene, "Game Features");
		REQUIRE(GetField<int32_t>(system, gameFeatures, "GameFeatures", "QuitFrame") == -1); // Nothing quit during the scenario
		const int32_t quitCode = GetField<int32_t>(system, gameFeatures, "GameFeatures", "QuitCode");
		REQUIRE(scene.GetFrameIndex() == static_cast<uint64_t>(c_FeatureFrames));
		REQUIRE(system.SetFieldValue(gameFeatures, "GameFeatures", "QuitFrame", PropertyValue(static_cast<int32_t>(c_FeatureFrames))));
		REQUIRE_FALSE(scene.GetQuitRequest().has_value());

		ScopedInput input;
		advanceFrame();
		REQUIRE_FALSE(engine.IsFaulted());
		return quitCode;
	}
	void CheckFeatureJournal(Scene& scene, const ScriptEngine& engine)
	{
		const std::vector<std::string> journal = GetJournal(scene);
		REQUIRE_FALSE(engine.GetClasses().empty());
		for (const ScriptClassInfo& info : engine.GetClasses())
		{
			const std::string prefix = info.Name + ".OnCreate@";
			bool created = false;
			for (const std::string& entry : journal)
				created |= entry.rfind(prefix, 0) == 0;
			CHECK_MESSAGE(created, "Script class ", info.Name, " never ran in the feature scene: attach it to an entity of "
				"StrataTests/FeatureTest/Assets/Scenes/Feature.stscene (or spawn it) and journal its OnCreate");
		}

		// Every callback the engine offers ran (the scripts journal their callbacks, see FeatureScript.h).
		for (const ScriptCallback callback : GetScriptCallbacks())
		{
			const std::string name = ScriptCallbackToString(callback);
			const std::string event = "." + name + "@";
			const bool ran = std::any_of(journal.begin(), journal.end(), [&](const std::string& entry) { return entry.find(event) != std::string::npos; });
			CHECK_MESSAGE(ran, "Script callback ", name, " never ran: implement it in a feature script that runs and journal its call (Journal(*this, "
				"\"<Class>\", \"", name, "\"))");
		}

		for (const char* expected : { "DoomedProbe.OnDestroy@Doomed", "Helper.OnDestroy@Script Features", "LifecycleFeatures.OnReload@Lifecycle Features",
				 "ExceptionProbe.OnReload@Exception Probe", "LifecycleFeatures.OnDestroy@Lifecycle Features", "FragileProbe.OnCollisionEnter@Fragile Probe",
				 "FragileProbe.OnDestroy@Fragile Probe", "GameFeatures.Quit@Game Features", "SpawnFeatures.ReleaseAssets@Spawn Features",
				 "WorldCellFeatures.OnDestroy@Cell Script" })
		{
			INFO("Journal entry ", expected);
			CHECK(std::find(journal.begin(), journal.end(), expected) != journal.end());
		}
	}

	void CheckFeatureLog(const std::vector<LogEntry>& entries, int32_t runs, std::span<const std::string_view> tolerated)
	{
		std::vector<int32_t> counts(std::size(c_ExpectedLogMessages), 0);
		for (const LogEntry& entry : entries)
		{
			bool known = false;
			for (size_t index = 0; index < std::size(c_ExpectedLogMessages); index++)
			{
				if (Matches(entry, c_ExpectedLogMessages[index]))
				{
					counts[index]++;
					known = true;
				}
			}
			for (const std::string_view text : tolerated)
				known |= entry.Message.find(text) != std::string::npos;
			if (!known && entry.Level >= LogLevel::Warn)
				FAIL_CHECK("Unexpected ", std::string(LogLevelToString(entry.Level)), " from ", entry.Logger, ": ", entry.Message);
		}
		for (size_t index = 0; index < std::size(c_ExpectedLogMessages); index++)
		{
			INFO("Expected log message: ", std::string(c_ExpectedLogMessages[index].Text));
			CHECK(counts[index] == runs);
		}
	}

}
