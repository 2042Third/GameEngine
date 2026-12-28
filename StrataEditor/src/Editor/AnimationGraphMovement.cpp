#include "Editor/AnimationGraphMovement.h"

#include "Editor/ClipMotion.h"
#include "Editor/EditorContext.h"

#include <Strata/Animation/AnimationClip.h>
#include <Strata/Animation/AnimationClipSetup.h>
#include <Strata/Animation/AnimationComponents.h>
#include <Strata/Animation/AnimationController.h>
#include <Strata/Animation/ClipMirror.h>
#include <Strata/Animation/Graph/BoneMaskNodes.h>
#include <Strata/Animation/Graph/BoolNodes.h>
#include <Strata/Animation/Graph/ClipNode.h>
#include <Strata/Animation/Graph/FloatNodes.h>
#include <Strata/Animation/Graph/FootIKNode.h>
#include <Strata/Animation/Graph/LayerNodes.h>
#include <Strata/Animation/Graph/ParameterNodes.h>
#include <Strata/Animation/Graph/ReferencePoseNode.h>
#include <Strata/Animation/Graph/StateConditionNodes.h>
#include <Strata/Animation/Graph/TwoBoneIKNode.h>
#include <Strata/Animation/RootMotion.h>
#include <Strata/Animation/Skeleton.h>
#include <Strata/Animation/SyncTrack.h>
#include <Strata/Asset/AssetManager.h>
#include <Strata/Asset/EditorAssetManager.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Reflection/PropertyJson.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scripting/ScriptingComponents.h>

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace Strata
{

	namespace
	{

		using AnimationGraphMovement::Clip;
		using AnimationGraphMovement::c_SamePace;
		using AnimationGraphMovement::Purpose;
		using AnimationGraphMovement::Request;
		using EditResult = AnimationGraphEdit::Result;

		constexpr const char* c_BlendBySpeed = "Blend1D";
		constexpr const char* c_BlendByDirection = "Blend2D";
		constexpr const char* c_StateMachine = "StateMachine";
		constexpr float c_AxisDegrees = 15.0f;
		constexpr float c_PaceRange = 2.0f;       // How much faster or slower than its own pace a clip is put to
		constexpr float c_SameWayDegrees = 20.0f; // Clips that step this nearly the same way are of one direction: its walk, its run
		constexpr float c_CoveredDegrees = 60.0f; // How far off a direction a clip may step and still play for it
		constexpr float c_ToldChange = 0.05f;     // By which a clip that was there plays faster or slower than before
		constexpr float c_ScaleDisagrees = 3.0f;  // A blend whose values are this far from metres per second is not in them
		constexpr float c_FollowTime = 0.2f;      // Seconds the blend takes to a new motion, where the graph had no ease of its own

		EditResult Refuse(std::string error)
		{
			EditResult result;
			result.Error = std::move(error);
			result.ErrorKind = EditorCommandError::InvalidParameters;
			return result;
		}

		const AnimationGraphNode* FindNode(const AnimationFlowGraph& graph, std::string_view id)
		{
			const auto node = std::find_if(graph.Nodes.begin(), graph.Nodes.end(), [id](const AnimationGraphNode& item) { return item.Id == id; });
			return node != graph.Nodes.end() ? &*node : nullptr;
		}

		AnimationGraphNode* FindNode(AnimationFlowGraph& graph, std::string_view id)
		{
			return const_cast<AnimationGraphNode*>(FindNode(std::as_const(graph), id));
		}

		// The node linked into an input or a result.
		const AnimationGraphNode* FindSource(const AnimationFlowGraph& graph, std::string_view to, std::string_view pin)
		{
			const auto link = std::find_if(graph.Links.begin(), graph.Links.end(), [&](const AnimationGraphLink& item) { return item.To == to && item.Pin == pin; });
			return link != graph.Links.end() ? FindNode(graph, link->From) : nullptr;
		}

		std::string SourcePin(size_t source)
		{
			return fmt::format("Source{}", source);
		}

		template<typename T>
		T GetProperty(const std::vector<PropertyValue>& properties, uint32_t index, T fallback)
		{
			const T* value = index < properties.size() ? std::get_if<T>(&properties[index]) : nullptr;
			return value ? *value : fallback;
		}

		// The Float parameter a value comes from, through eases.
		const AnimationGraphParameter* FindParameterBehind(const AnimationGraphData& data, const AnimationFlowGraph& graph, const AnimationGraphNode* node)
		{
			for (size_t step = 0; node && step < graph.Nodes.size(); step++)
			{
				if (node->Type == FloatParameterNode::c_TypeName)
				{
					const int32_t index = data.FindParameter(GetProperty<std::string>(node->Properties, 0, {}));
					return index >= 0 ? &data.Parameters[static_cast<size_t>(index)] : nullptr;
				}
				if (node->Type != FloatEaseNode::c_TypeName)
					return nullptr;
				node = FindSource(graph, node->Id, "Input");
			}
			return nullptr;
		}

		// How big a figure is at rest, along the longest of its three sides.
		float GetFigureSize(const Skeleton& skeleton)
		{
			std::vector<glm::mat4> model(skeleton.GetJointCount());
			skeleton.ComputeModelTransforms(skeleton.GetRestPose(), model);
			glm::vec3 low(model.front()[3]);
			glm::vec3 high = low;
			for (const glm::mat4& joint : model)
			{
				low = glm::min(low, glm::vec3(joint[3]));
				high = glm::max(high, glm::vec3(joint[3]));
			}
			const glm::vec3 size = high - low;
			return std::max({ size.x, size.y, size.z });
		}

		// Of two points of a blend by direction, the cosine between their directions; -1 where one is the center.
		float CompareDirections(const glm::vec2& a, const glm::vec2& b)
		{
			const float lengths = glm::length(a) * glm::length(b);
			return lengths > 0.0f ? glm::dot(a, b) / lengths : -1.0f;
		}

		// One source of the blend being made.
		struct Source
		{
			std::string Node;
			Clip Used;
			glm::vec2 Point = glm::vec2(0.0f);
			float Speed = 1.0f; // The Clip node's
			int32_t SyncOffset = 0;
			std::string Replaces; // The clip its node played until now
		};

		// The state whose blend the clips join.
		struct Target
		{
			uint32_t Graph = 0;
			std::string State; // The name
			std::string Blend; // The node
			bool ByDirection = false;
			std::vector<Source> Sources;
		};

		class MovementEdit
		{
		public:
			MovementEdit(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Request& request)
				: m_Data(data), m_Registry(registry), m_Request(request)
			{
			}

			EditResult Run()
			{
				if (m_Request.Clips.empty())
					return Refuse("Name at least one clip");
				std::vector<const Clip*> all;
				for (const Clip& clip : m_Request.Clips)
					all.push_back(&clip);
				if (m_Request.Idle)
					all.push_back(&*m_Request.Idle);
				for (const Clip& clip : m_Request.Actions)
					all.push_back(&clip);
				for (const Clip* clip : all)
				{
					if (!clip->UnknownJoints.empty() && clip->UnknownJoints.size() * 2 > clip->JointCount)
						return Refuse(fmt::format("'{}' is for another model: it moves {}, which the character does not have", clip->Name, ListNames(clip->UnknownJoints)));
				}
				if (m_Request.As != Purpose::Moving)
					return UseByParameter(all);
				for (size_t index = 0; index < m_Request.Clips.size(); index++)
				{
					const Clip& clip = m_Request.Clips[index];
					if (!clip.Facts)
						return Refuse(fmt::format("'{}' has no steps to move with. {}", clip.Name, clip.Reason));
					if (std::any_of(m_Request.Clips.begin(), m_Request.Clips.begin() + static_cast<std::ptrdiff_t>(index), [&](const Clip& other) { return other.Asset == clip.Asset; }))
						return Refuse(fmt::format("'{}' is named twice", clip.Name));
				}
				if (m_Request.Start && (m_Data.GetNodeCount() > 0 || !m_Data.StateMachines.empty()))
					return Refuse("The graph has nodes already: start with an empty one, or put the clips into this one with animgraph.useClip");
				std::optional<Target> target;
				if (!m_Request.Start && !FindTarget(target))
					return Refuse(m_Error);
				if (target)
				{
					if (!Join(*target))
						return Refuse(m_Error);
				}
				else if (!AddState())
				{
					return Refuse(m_Error);
				}
				if (!AddActions())
					return Refuse(m_Error);
				NoteJoints(all);
				NoteTurning();

				EditResult result;
				AnimationGraphProblem problem;
				if (!m_Data.Validate(m_Registry, &problem))
					return Refuse(fmt::format("The edit does not fit the graph: {}", problem.ToString()));
				result.Success = true;
				std::string names;
				for (size_t index = 0; index < m_Request.Clips.size(); index++)
					names += (index == 0 ? "" : index + 1 < m_Request.Clips.size() ? ", " : " and ") + m_Request.Clips[index].Name;
				result.Description = fmt::format("Use {} for movement", names);
				result.Value = { { "state", m_State }, { "added", target.has_value() }, { "reached", IsReached() }, { "clips", std::move(m_Placed) },
					{ "parameters", { { "side", m_Side }, { "forward", m_Forward } } }, { "notes", std::move(m_Notes) }, { "details", std::move(m_Details) } };
				if (!m_Script.empty())
					result.Value["script"] = m_Script;
				if (!m_ShortStrides.empty())
					result.Value["slides"] = true;
				if (m_Request.Start)
					result.Value["actions"] = std::move(m_AddedActions);
				result.Data = std::move(m_Data);
				return result;
			}
		private:
			bool Fail(std::string error)
			{
				m_Error = std::move(error);
				return false;
			}

			// "A, B and 3 more".
			static std::string ListNames(const std::vector<std::string>& names)
			{
				constexpr size_t c_Named = 3;
				std::string list;
				for (size_t index = 0; index < std::min(names.size(), c_Named); index++)
					list += (index == 0 ? "" : index + 1 == names.size() ? " and " : ", ") + names[index];
				return names.size() > c_Named ? fmt::format("{} and {} more", list, names.size() - c_Named) : list;
			}

			// Whether the state the clips are in plays: its machine starts in it or a transition leads there. (A blend outside any
			// state machine is the graph's pose.)
			bool IsReached() const
			{
				if (m_State.empty())
					return true;
				for (const AnimationStateMachine& machine : m_Data.StateMachines)
				{
					const auto state = std::find_if(machine.States.begin(), machine.States.end(), [this](const AnimationGraphState& item) { return item.Graph == m_StateGraph; });
					if (state == machine.States.end())
						continue;
					const bool linked = std::any_of(m_Data.Graphs.begin(), m_Data.Graphs.end(), [&machine](const AnimationFlowGraph& graph)
					{
						return std::any_of(graph.Links.begin(), graph.Links.end(), [&machine](const AnimationGraphLink& link) { return link.From == machine.Node; });
					});
					return linked && (machine.EntryState == state->Id || std::any_of(machine.Transitions.begin(), machine.Transitions.end(),
						[&state](const AnimationGraphTransition& transition) { return transition.To == state->Id; }));
				}
				return false;
			}

			// What holds for the clips asked for wherever they went.
			void NoteJoints(const std::vector<const Clip*>& all)
			{
				for (const Clip* clip : all)
				{
					if (!clip->UnknownJoints.empty())
						m_Notes.push_back(fmt::format("'{}' also moves {}, which the character does not have: that part of it does not show", clip->Name, ListNames(clip->UnknownJoints)));
				}
				std::vector<std::string> travelling;
				for (const Clip* clip : m_Request.Start || m_Request.As == Purpose::Staying || m_Request.As == Purpose::Once ? all : std::vector<const Clip*>())
				{
					if (clip->Travels)
						travelling.push_back("'" + clip->Name + "'");
				}
				if (!travelling.empty())
				{
					const bool one = travelling.size() == 1;
					m_Notes.push_back(fmt::format("{} {} the character along by {}: it goes twice as far as its script moves it. Turn on Apply Root Motion on its Animator, "
						"or export the {} on the spot (\"In Place\")", ListNames(travelling), one ? "carries" : "carry", one ? "itself" : "themselves", one ? "clip" : "clips"));
				}
			}

			// Whether the character ever goes the way of clips that go aside.
			void NoteTurning()
			{
				std::vector<std::string> aside;
				for (const Clip& clip : m_Request.Clips)
				{
					if (!GoesAhead(GetWay(clip)))
						aside.push_back("'" + clip.Name + "'");
				}
				if (!aside.empty() && m_Request.Strafes)
				{
					m_Script = fmt::format("In the game {} {} while Aim is held (Gameplay/Aim)", ListNames(aside), aside.size() == 1 ? "shows" : "show");
				}
				else if (!aside.empty())
				{
					m_Script = fmt::format("If the character's script always turns it to where it walks, {} never {}: it has to move without turning, for example "
						"while it aims", ListNames(aside), aside.size() == 1 ? "shows" : "show");
				}
			}

			static bool GoesAhead(const glm::vec2& point) { return point.x == 0.0f && point.y > 0.0f; }

			// The state asked for, else the first understood one; none leaves the graph alone. False: the state asked for is not there.
			bool FindTarget(std::optional<Target>& outTarget)
			{
				std::vector<std::pair<const AnimationGraphState*, bool>> states; // And whether its machine enters it first
				for (const AnimationStateMachine& machine : m_Data.StateMachines)
				{
					for (const AnimationGraphState& state : machine.States)
						states.emplace_back(&state, machine.EntryState == state.Id);
				}
				if (!m_Request.State.empty())
				{
					const auto match = [this](const auto& state) { return state.first->Id == m_Request.State || state.first->Name == m_Request.State; };
					const auto state = std::find_if(states.begin(), states.end(), match);
					if (state == states.end())
						return Fail(fmt::format("The graph has no state '{}'", m_Request.State));
					outTarget = Understand(state->first->Graph, state->first->Name);
					if (!outTarget)
						return Fail(fmt::format("The state '{}' does not blend clips by speed: name another one, or none to get a state for the clips alone", state->first->Name));
					return true;
				}
				std::stable_partition(states.begin(), states.end(), [](const auto& state) { return state.second; });
				// The root graph may blend without any state machine.
				outTarget = Understand(0, {});
				for (size_t index = 0; index < states.size() && !outTarget; index++)
					outTarget = Understand(states[index].first->Graph, states[index].first->Name);
				return true;
			}

			std::optional<Target> Understand(uint32_t graphIndex, const std::string& state)
			{
				const AnimationFlowGraph& graph = m_Data.Graphs[graphIndex];
				const AnimationGraphNode* blend = FindSource(graph, AnimationGraphData::c_ResultNode, AnimationGraphData::c_RootResult);
				if (!blend || (blend->Type != c_BlendBySpeed && blend->Type != c_BlendByDirection))
					return std::nullopt;
				Target target { graphIndex, state, blend->Id, blend->Type == c_BlendByDirection, {} };
				if (target.ByDirection)
				{
					const AnimationGraphParameter* side = FindParameterBehind(m_Data, graph, FindSource(graph, blend->Id, "X"));
					const AnimationGraphParameter* forward = FindParameterBehind(m_Data, graph, FindSource(graph, blend->Id, "Y"));
					if (!side || side->Fill != GraphParameterFill::SidewaysSpeed || !forward || forward->Fill != GraphParameterFill::ForwardSpeed)
						return std::nullopt;
					m_Side = side->Name;
					m_Forward = forward->Name;
				}
				else if (!FindSource(graph, blend->Id, "Parameter"))
				{
					return std::nullopt;
				}
				size_t standing = 0;
				size_t stepping = 0;
				for (size_t index = 0; index < blend->DynamicInputProperties.size(); index++)
				{
					const std::vector<PropertyValue>& at = blend->DynamicInputProperties[index];
					const AnimationGraphNode* node = FindSource(graph, blend->Id, SourcePin(index));
					if (!node || node->Type != ClipNode::c_TypeName)
						return std::nullopt;
					const std::optional<Clip> clip = m_Request.Measure ? m_Request.Measure(GetProperty<UUID>(node->Properties, ClipNode::c_ClipProperty, UUID::Null())) : std::nullopt;
					if (!clip)
						return std::nullopt;
					Source source;
					source.Node = node->Id;
					source.Used = *clip;
					source.Speed = GetProperty<float>(node->Properties, ClipNode::c_SpeedProperty, 1.0f);
					source.SyncOffset = GetProperty<int32_t>(node->Properties, ClipNode::c_StartSyncEventOffsetProperty, 0);
					// By speed, y holds the value until the clip's direction is known.
					source.Point = target.ByDirection ? glm::vec2(GetProperty<float>(at, 0, 0.0f), GetProperty<float>(at, 1, 0.0f)) : glm::vec2(0.0f, GetProperty<float>(at, 0, 0.0f));
					if (!target.ByDirection && clip->Facts && !(source.Point.y > 0.0f))
						return std::nullopt;
					if (!clip->Facts && source.Point != glm::vec2(0.0f))
						return std::nullopt;
					(clip->Facts ? stepping : standing)++;
					target.Sources.push_back(std::move(source));
				}
				return standing <= 1 && stepping > 0 ? std::optional<Target>(std::move(target)) : std::nullopt;
			}

			// The scale at which the blend's values are the speeds its clips' feet cover; 0 when no clip tells. A blend by
			// direction keeps the Speed its older clips played at, which still tells it; the new ones have none.
			static float EstimateScale(const Target& target)
			{
				std::vector<float> scales;
				for (const Source& source : target.Sources)
				{
					if (target.ByDirection && source.Speed == 1.0f)
						continue;
					const float covered = source.Used.Facts ? source.Used.Facts->GetGroundSpeed() * std::abs(source.Speed) : 0.0f;
					if (covered > 0.0f)
						scales.push_back(glm::length(source.Point) / covered);
				}
				if (scales.empty())
					return 0.0f;
				std::sort(scales.begin(), scales.end());
				return scales[(scales.size() - 1) / 2];
			}

			bool Join(Target& target)
			{
				m_State = target.State;
				m_StateGraph = target.Graph;
				float scale = m_Request.CharacterScale;
				const float estimated = EstimateScale(target);
				if (!target.ByDirection)
				{
					const bool inMetres = !(scale > 0.0f) || !(estimated > 0.0f) || (estimated < scale * c_ScaleDisagrees && scale < estimated * c_ScaleDisagrees);
					for (Source& source : target.Sources)
					{
						if (source.Used.Facts)
							source.Point = AnimationGraphMovement::GetBlendPoint(source.Used.Facts->GroundVelocity,
								inMetres ? source.Point.y : source.Used.Facts->GetGroundSpeed() * std::abs(source.Speed) * scale);
					}
					if (!inMetres)
						m_Details.push_back("The blend's values were not metres per second: its clips now sit at the speeds their feet cover");
				}
				if (!(scale > 0.0f))
					scale = estimated;
				if (!Place(target, scale))
					return false;
				if (!target.ByDirection)
					BlendByDirection(target);
				Rebuild(target);
				return true;
			}

			// Puts the clips asked for among the sources.
			bool Place(Target& target, float scale)
			{
				if (!(scale > 0.0f))
				{
					scale = 1.0f;
					m_Notes.push_back("No character of the edited scene plays the graph, so its size is not known: the clips are placed for a scale of 1");
				}
				m_Scale = scale;
				// The walk's pace: that of the slowest clip ahead, else of the slowest. New clips move as fast where their stride allows it.
				const Source* reference = nullptr;
				for (const Source& source : target.Sources)
				{
					if (!source.Used.Facts)
						continue;
					const bool closer = !reference || (GoesAhead(source.Point) != GoesAhead(reference->Point) ? GoesAhead(source.Point) : glm::length(source.Point) < glm::length(reference->Point));
					if (closer)
						reference = &source;
				}
				const float pace = reference ? glm::length(reference->Point) : 0.0f;
				const AnimationID first = GetFirstPhase(reference);
				for (const Clip& clip : m_Request.Clips)
				{
					Source source;
					source.Used = clip;
					source.SyncOffset = FindSyncOffset(clip, first);
					Source* replaced = nullptr;
					if (!FindPlace(target, pace, source, replaced))
						return false;
					if (!replaced)
					{
						target.Sources.push_back(std::move(source));
						continue;
					}
					NoteReplacement(*replaced, clip);
					source.Replaces = replaced->Used.Name;
					source.Node = replaced->Node;
					*replaced = std::move(source);
				}
				NotePlaces();
				const auto* blend = m_Registry.Find(c_BlendByDirection);
				if (!blend || !blend->DynamicInputs || target.Sources.size() > blend->DynamicInputs->Max)
					return Fail("The blend has no room for more clips");
				for (const Source& source : target.Sources)
				{
					if (source.Used.Facts && !source.Used.Guessed && (source.Used.SyncEvents.empty() || source.Used.SyncEvents.size() % 4 != 0))
					{
						m_Notes.push_back(fmt::format("The feet of '{}' do not keep step with the other clips: open it, Set Up Events, and mark there when its feet land and pass",
							source.Used.Name));
					}
				}
				NoteMissingDirections(target);
				return true;
			}

			// Where a new clip goes: into the place of a clip that is the same one or steps the same way at nearly the same pace of its
			// own (a run for a run), else to a place of its own. Among clips of its direction it plays at a rate like theirs, so that a
			// jog lies between the walk and the run; the first of a direction goes at the walk's pace as far as its stride allows it.
			// To the side and back a character has one step, not a walk and a run: there a new clip is a better one, at any pace.
			bool FindPlace(Target& target, float pace, Source& source, Source*& outReplaced)
			{
				const Clip& clip = source.Used;
				// A start knows how fast the character goes with each clip: that is what tells a walk from a run there.
				const auto getPace = [this](const Clip& used) { return m_Request.Start && used.Pace > 0.0f ? used.Pace : used.Facts->GetGroundSpeed() * m_Scale; };
				const float own = getPace(clip);
				const glm::vec2 way = GetWay(clip);
				const auto getOwnPace = [&getPace](const Source& other) { return getPace(other.Used); };
				const Source* slower = nullptr;
				const Source* faster = nullptr;
				Source* sameWay = nullptr;
				size_t sameWayCount = 0;
				float nearest = c_SamePace;
				for (Source& other : target.Sources)
				{
					if (!other.Used.Facts)
						continue;
					if (other.Used.Played == clip.Played)
					{
						// A clip setup of the clip that plays bare, or another setup of it, is what the person made to be used instead.
						if (IsAsked(other) || clip.Asset == other.Used.Asset || clip.Setup.empty())
						{
							return Fail(fmt::format("{} already moves with '{}'{}", target.State.empty() ? std::string("The graph") : fmt::format("The state '{}'", target.State), other.Used.Name,
								other.Used.Setup.empty() ? std::string() : fmt::format(" (through '{}')", other.Used.Setup)));
						}
						outReplaced = &other;
						source.Point = other.Point;
						return true;
					}
					if (CompareDirections(GetWay(other.Used), way) < std::cos(glm::radians(c_SameWayDegrees)))
						continue;
					sameWay = &other;
					sameWayCount++;
					const float otherPace = getOwnPace(other);
					if (const float apart = std::max(own / otherPace, otherPace / own); apart < nearest)
					{
						nearest = apart;
						outReplaced = &other;
					}
					if (otherPace < own && (!slower || otherPace > getOwnPace(*slower)))
						slower = &other;
					if (otherPace >= own && (!faster || otherPace < getOwnPace(*faster)))
						faster = &other;
				}
				if (outReplaced)
				{
					source.Point = outReplaced->Point;
					return !IsAsked(*outReplaced) || Fail(fmt::format("'{}' and '{}' step the same way: use one of them", outReplaced->Used.Name, clip.Name));
				}
				if (m_Request.Start)
				{
					source.Point = AnimationGraphMovement::GetBlendPoint(glm::vec2(-way.x, way.y), own);
					const float rate = own / (clip.Facts->GetGroundSpeed() * m_Scale);
					if (rate > c_PaceRange || rate * c_PaceRange < 1.0f)
					{
						m_Details.push_back(fmt::format("'{}' plays at {:.1f} times its own speed to go {:.2f} m a second ({:.2f} by itself), so its steps look {}", clip.Name, rate, own,
							own / rate, rate > 1.0f ? "hurried" : "slow"));
					}
					return true;
				}
				if (sameWayCount == 1 && !GoesAhead(way) && !m_Request.Beside && !IsAsked(*sameWay))
				{
					// Its own stride says where it goes, as if it were the first.
					outReplaced = sameWay;
					slower = nullptr;
					faster = nullptr;
				}

				float placed = pace > 0.0f ? std::clamp(pace, own / c_PaceRange, own * c_PaceRange) : own;
				if (slower && faster)
					placed = glm::mix(glm::length(slower->Point), glm::length(faster->Point), (own - getOwnPace(*slower)) / (getOwnPace(*faster) - getOwnPace(*slower)));
				else if (slower || faster)
					placed = own * glm::length((slower ? slower : faster)->Point) / getOwnPace(slower ? *slower : *faster);
				else if (pace > own * c_PaceRange)
				{
					const auto alike = std::find_if(m_ShortStrides.begin(), m_ShortStrides.end(), [own](const ShortStride& other) { return std::abs(other.Pace - own) < 0.01f * own; });
					ShortStride& stride = alike != m_ShortStrides.end() ? *alike : m_ShortStrides.emplace_back(ShortStride { {}, own });
					stride.Clips.push_back(fmt::format("'{}'", clip.Name));
				}
				// GetBlendPoint takes a velocity over the ground, whose x is to the character's left.
				source.Point = AnimationGraphMovement::GetBlendPoint(glm::vec2(-way.x, way.y), placed);
				return true;
			}

			// The direction in the blend of a clip with steps.
			static glm::vec2 GetWay(const Clip& clip)
			{
				return clip.Way ? *clip.Way : AnimationGraphMovement::GetBlendPoint(clip.Facts->GroundVelocity, 1.0f);
			}

			// What is alike for a clip and its mirror image, said once for both.
			void NotePlaces()
			{
				if (!m_Replacing.empty())
				{
					const bool one = m_Replacing.size() == 1;
					m_Details.push_back(fmt::format("{} {} in place of {}, which {} the same way", ListNames(m_Replacing), one ? "plays" : "play", ListNames(m_Replaced), one ? "steps" : "step"));
				}
				for (const ShortStride& stride : m_ShortStrides)
				{
					const bool one = stride.Clips.size() == 1;
					// The speed is a field of what moves the character, seldom of the model that plays the clips.
					const std::string mover = m_Request.Reach.Entity.empty() ? std::string("in the script that moves it, often on the object above it in the Hierarchy")
						: fmt::format("on '{}', whose script moves it", m_Request.Reach.Entity);
					m_Notes.push_back(fmt::format("The {} of {} {} {:.2f} m a second at twice {} own pace: a character that moves faster that way slides.\n"
						"Lower that speed {} (a field in the Inspector: Strafe Speed in the Third Person sample).\n"
						"Or make the step longer: \"Length of its steps\" where Strata drafts the clip, else the clip itself in Blender.",
						one ? "stride" : "strides", ListNames(stride.Clips), one ? "covers" : "cover", stride.Pace * c_PaceRange, one ? "its" : "their", mover));
				}
			}

			// Says what a clip takes the place of, and what the character no longer raises.
			void NoteReplacement(const Source& replaced, const Clip& clip)
			{
				if (replaced.Used.Played == clip.Played)
					m_Details.push_back(fmt::format("'{}' plays through its clip setup '{}' now", clip.Name, clip.Setup));
				else
				{
					m_Replacing.push_back(fmt::format("'{}'", clip.Name));
					m_Replaced.push_back(fmt::format("'{}'", replaced.Used.Name));
				}
				std::vector<std::string> lost;
				for (const std::string& event : replaced.Used.Events)
				{
					if (std::find(clip.Events.begin(), clip.Events.end(), event) == clip.Events.end())
						lost.push_back(event);
				}
				if (!lost.empty())
				{
					m_Notes.push_back(fmt::format("'{}' does not raise {}, as '{}' did: sounds and scripts that wait for it stay silent until its own Set Up Events has it",
						clip.Name, ListNames(lost), replaced.Used.Setup.empty() ? replaced.Used.Name : replaced.Used.Setup));
				}
			}

			// A character that moves where no clip steps shows the nearest thing the blend has, mostly Idle.
			void NoteMissingDirections(const Target& target)
			{
				struct Direction
				{
					glm::vec2 Way;
					const char* Name;
				};
				constexpr std::array<Direction, 4> c_Directions = { Direction { glm::vec2(0.0f, 1.0f), "ahead" }, Direction { glm::vec2(-1.0f, 0.0f), "to the left" },
					Direction { glm::vec2(1.0f, 0.0f), "to the right" }, Direction { glm::vec2(0.0f, -1.0f), "back" } };
				std::vector<std::string> missing;
				int32_t sides = 0; // Of them
				for (const Direction& direction : c_Directions)
				{
					const bool covered = std::any_of(target.Sources.begin(), target.Sources.end(), [&direction](const Source& source)
					{
						return source.Used.Facts && CompareDirections(source.Point, direction.Way) > std::cos(glm::radians(c_CoveredDegrees));
					});
					if (covered)
						continue;
					missing.emplace_back(direction.Name);
					sides += direction.Way.x != 0.0f ? 1 : 0;
				}
				// A character that turns to where it walks needs one direction only.
				const bool turns = m_Request.Start && std::none_of(target.Sources.begin(), target.Sources.end(), [](const Source& source) { return source.Used.Facts && !GoesAhead(source.Point); });
				if (!missing.empty() && !turns)
				{
					m_Notes.push_back(fmt::format("Nothing steps {} yet, so the character glides there. Use a clip for it too{}", ListNames(missing),
						sides == 1 ? " (for the other side the mirror image of a clip will do)" : ""));
				}
			}

			bool IsAsked(const Source& source) const
			{
				return std::any_of(m_Request.Clips.begin(), m_Request.Clips.end(), [&source](const Clip& clip) { return clip.Asset == source.Used.Asset; });
			}

			// The foot phase the blend's clips start at.
			static AnimationID GetFirstPhase(const Source* reference)
			{
				if (reference && !reference->Used.SyncEvents.empty())
				{
					const int32_t count = static_cast<int32_t>(reference->Used.SyncEvents.size());
					const AnimationID phase = reference->Used.SyncEvents[static_cast<size_t>(((reference->SyncOffset % count) + count) % count)];
					if (phase != c_NoAnimationID)
						return phase;
				}
				return MakeAnimationID(FootPhaseToString(FootPhase::LeftFootDown));
			}

			static int32_t FindSyncOffset(const Clip& clip, AnimationID phase)
			{
				const auto event = std::find(clip.SyncEvents.begin(), clip.SyncEvents.end(), phase);
				return event != clip.SyncEvents.end() ? static_cast<int32_t>(event - clip.SyncEvents.begin()) : 0;
			}

			// Below the graph's other nodes.
			std::string AddNode(AnimationFlowGraph& graph, std::string_view id, std::string_view type)
			{
				std::string unique = AnimationGraphEdit::MakeUniqueId(m_Data, id);
				std::optional<AnimationGraphNode> node = AnimationGraphData::MakeNode(m_Registry, unique, type);
				if (!node)
					return unique;
				node->Position = graph.ResultPosition - glm::vec2(320.0f, 0.0f);
				for (const AnimationGraphNode& other : graph.Nodes)
					node->Position = glm::vec2(std::min(node->Position.x, other.Position.x), std::max(node->Position.y, other.Position.y + 160.0f));
				graph.Nodes.push_back(std::move(*node));
				return unique;
			}

			void SetProperty(AnimationGraphNode* node, std::string_view name, PropertyValue value)
			{
				const AnimationNodeDescriptor* descriptor = node ? m_Registry.Find(node->Type) : nullptr;
				for (size_t index = 0; descriptor && index < descriptor->Properties.size() && index < node->Properties.size(); index++)
				{
					if (descriptor->Properties[index].Info.Name == name)
						node->Properties[index] = std::move(value);
				}
			}

			// The parameter that fills itself, made when the graph has none.
			std::string GetFilledParameter(GraphParameterFill fill, const std::string& name, const std::string& group)
			{
				for (const AnimationGraphParameter& parameter : m_Data.Parameters)
				{
					if (parameter.Type == GraphParameterType::Float && parameter.Fill == fill)
						return parameter.Name;
				}
				AnimationGraphParameter parameter;
				parameter.Name = name;
				for (int number = 2; m_Data.FindParameter(parameter.Name) >= 0; number++)
					parameter.Name = fmt::format("{}{}", name, number);
				parameter.Group = group;
				parameter.Fill = fill;
				m_Data.Parameters.push_back(parameter);
				return parameter.Name;
			}

			// Links "parameter -> ease -> input". An ease follows a value that changes every frame evenly only along a line.
			void LinkMotion(AnimationFlowGraph& graph, const std::string& parameter, const std::string& blend, const char* pin, float easeTime)
			{
				const std::string value = AddNode(graph, parameter + "Value", FloatParameterNode::c_TypeName);
				SetProperty(FindNode(graph, value), "Parameter", parameter);
				const std::string ease = AddNode(graph, parameter + "Ease", FloatEaseNode::c_TypeName);
				SetProperty(FindNode(graph, ease), "Easing", static_cast<int32_t>(EasingOperation::Linear));
				SetProperty(FindNode(graph, ease), "EaseTime", easeTime);
				graph.Links.push_back(AnimationGraphLink { value, ease, "Input" });
				graph.Links.push_back(AnimationGraphLink { ease, blend, pin });
			}

			// Takes away a node and what only it read.
			void RemoveUnused(AnimationFlowGraph& graph, const std::string& id)
			{
				std::vector<std::string> unused = { id };
				while (!unused.empty())
				{
					const std::string node = unused.back();
					unused.pop_back();
					if (std::any_of(graph.Links.begin(), graph.Links.end(), [&node](const AnimationGraphLink& link) { return link.From == node; }))
						continue;
					for (const AnimationGraphLink& link : graph.Links)
					{
						if (link.To == node)
							unused.push_back(link.From);
					}
					std::erase_if(graph.Links, [&node](const AnimationGraphLink& link) { return link.To == node; });
					std::erase_if(graph.Nodes, [&node](const AnimationGraphNode& item) { return item.Id == node; });
				}
			}

			// Turns the Blend1D into a Blend2D of the same name in its place.
			void BlendByDirection(const Target& target)
			{
				AnimationFlowGraph& graph = m_Data.Graphs[target.Graph];
				const AnimationGraphParameter* speed = FindParameterBehind(m_Data, graph, FindSource(graph, target.Blend, "Parameter"));
				const std::string group = speed ? speed->Group : std::string();
				m_Side = GetFilledParameter(GraphParameterFill::SidewaysSpeed, "Side", group);
				m_Forward = GetFilledParameter(GraphParameterFill::ForwardSpeed, "Forward", group);
				const AnimationGraphNode* input = FindSource(graph, target.Blend, "Parameter");
				const std::string read = input->Id;
				const float easeTime = input->Type == FloatEaseNode::c_TypeName ? GetProperty<float>(input->Properties, 1, c_FollowTime) : c_FollowTime;
				std::erase_if(graph.Links, [&target](const AnimationGraphLink& link) { return link.To == target.Blend && link.Pin == "Parameter"; });
				RemoveUnused(graph, read);

				AnimationGraphNode* blend = FindNode(graph, target.Blend);
				const bool loops = GetProperty<bool>(blend->Properties, 0, true);
				if (std::optional<AnimationGraphNode> made = AnimationGraphData::MakeNode(m_Registry, blend->Id, c_BlendByDirection))
				{
					made->Name = "Movement by direction";
					made->Position = blend->Position;
					*blend = std::move(*made);
					SetProperty(blend, "AllowLooping", loops);
					SetProperty(blend, "KeepStepPace", true);
				}
				LinkMotion(graph, m_Side, target.Blend, "X", easeTime);
				LinkMotion(graph, m_Forward, target.Blend, "Y", easeTime);
			}

			// Writes a source into its Clip node, made when it has none (sampling root motion as the others do), and tells where a
			// clip asked for went.
			void WriteClip(AnimationFlowGraph& graph, Source& source, std::optional<bool> rootMotion, bool matchOthers)
			{
				if (source.Node.empty())
				{
					source.Node = AddNode(graph, source.Used.Name + "Clip", ClipNode::c_TypeName);
					if (rootMotion)
						SetProperty(FindNode(graph, source.Node), "SampleRootMotion", *rootMotion);
				}
				AnimationGraphNode* node = FindNode(graph, source.Node);
				if (!source.Used.Facts)
					return;
				const float pace = glm::length(source.Point);
				const float rate = ClipNode::ComputeMatchedSpeed(pace, source.Used.Facts->GetGroundSpeed(), m_Scale);
				if (!IsAsked(source))
				{
					// What a blend by direction already says of its clips is the person's.
					if (!matchOthers)
						return;
					const float before = std::abs(source.Speed);
					if (std::abs(rate - before) > c_ToldChange * before)
						m_Details.push_back(fmt::format("'{}' plays at {:.2f} times its own speed now, not at {:.2f}, so that its feet match the ground", source.Used.Name, rate, before));
				}
				SetProperty(node, "MatchGroundSpeed", std::round(pace * 100.0f) / 100.0f);
				if (!IsAsked(source))
					return;
				node->Name = AnimationGraphEdit::MakeName(source.Used.Name);
				SetProperty(node, "Clip", source.Used.Asset);
				SetProperty(node, "Loop", true);
				SetProperty(node, "Speed", 1.0f);
				SetProperty(node, "StartSyncEventOffset", source.SyncOffset);
				nlohmann::json placed = { { "clip", UUIDToJson(source.Used.Asset) }, { "name", source.Used.Name }, { "node", source.Node },
					{ "direction", ClipMotion::DescribeDirection(source.Used.Facts->GroundVelocity) }, { "side", FloatToJson(source.Point.x) },
					{ "forward", FloatToJson(source.Point.y) },
					{ "playingSpeed", FloatToJson(rate) } };
				if (!source.Replaces.empty())
					placed["replaces"] = source.Replaces;
				m_Placed.push_back(std::move(placed));
			}

			// Writes the sources into the blend and tidies the graph.
			void Rebuild(Target& target)
			{
				AnimationFlowGraph& graph = m_Data.Graphs[target.Graph];
				std::optional<bool> rootMotion;
				for (const Source& source : target.Sources)
				{
					if (!rootMotion && !source.Node.empty() && source.Used.Facts)
						rootMotion = GetProperty<bool>(FindNode(graph, source.Node)->Properties, ClipNode::c_SampleRootMotionProperty, true);
				}
				for (Source& source : target.Sources)
					WriteClip(graph, source, rootMotion, !target.ByDirection);
				AnimationGraphNode* blend = FindNode(graph, target.Blend);
				AnimationGraphData::SetDynamicInputCount(m_Registry, *blend, static_cast<uint32_t>(target.Sources.size()));
				std::erase_if(graph.Links, [&target](const AnimationGraphLink& link) { return link.To == target.Blend && link.Pin.starts_with("Source"); });
				for (size_t index = 0; index < target.Sources.size(); index++)
				{
					blend->DynamicInputProperties[index] = { target.Sources[index].Point.x, target.Sources[index].Point.y };
					graph.Links.push_back(AnimationGraphLink { target.Sources[index].Node, target.Blend, SourcePin(index) });
				}
				Tidy(graph, target.Graph);
			}

			// Comments stay where they are, so a graph that has some keeps its nodes there too.
			void Tidy(AnimationFlowGraph& graph, uint32_t index)
			{
				if (!graph.Comments.empty())
					return;
				const std::vector<glm::vec2> positions = AnimationGraphEdit::LayOutFlowGraph(m_Data, m_Registry, index);
				for (size_t node = 0; node < positions.size(); node++)
					graph.Nodes[node].Position = positions[node];
			}

			// A state that blends the clips alone, for a graph that is not understood.
			bool AddState()
			{
				m_Side.clear();
				m_Forward.clear();
				AnimationFlowGraph& root = m_Data.Graphs[0];
				if (m_Data.StateMachines.empty())
				{
					const std::string id = AddNode(root, "Movement", c_StateMachine);
					AnimationGraphNode* node = FindNode(root, id);
					if (!node)
						return Fail("The graph takes no state machine");
					node->StateMachine = 0;
					m_Data.StateMachines.push_back(AnimationStateMachine { id, {}, {}, {} });
					if (!FindSource(root, AnimationGraphData::c_ResultNode, AnimationGraphData::c_RootResult))
					{
						root.Links.push_back(AnimationGraphLink { id, std::string(AnimationGraphData::c_ResultNode), std::string(AnimationGraphData::c_RootResult) });
					}
					else
					{
						m_Notes.push_back("The graph already has a pose: link the new state machine into it where the character moves");
					}
				}
				AnimationStateMachine& machine = m_Data.StateMachines.front();
				const AnimationGraphNode* machineNode = m_Data.FindNode(machine.Node);
				const AnimationNodeDescriptor* descriptor = machineNode ? m_Registry.Find(machineNode->Type) : nullptr;
				AnimationGraphState state;
				state.Name = "Moving";
				const auto taken = [&machine](const std::string& name) { return std::any_of(machine.States.begin(), machine.States.end(), [&name](const AnimationGraphState& other) { return other.Name == name; }); };
				for (int number = 2; taken(state.Name); number++)
					state.Name = fmt::format("Moving{}", number);
				state.Id = AnimationGraphEdit::MakeUniqueId(m_Data, state.Name);
				if (!descriptor || !AnimationGraphData::MakeStateDefaults(*descriptor, state))
					return Fail("The graph's first state machine takes no states");
				glm::vec2 below(0.0f);
				for (const AnimationGraphState& other : machine.States)
					below = glm::vec2(std::min(below.x, other.Position.x), std::max(below.y, other.Position.y + 120.0f));
				state.Position = below;
				state.Graph = static_cast<uint32_t>(m_Data.Graphs.size());
				AnimationFlowGraph& graph = m_Data.Graphs.emplace_back();
				graph.Role = AnimationGraphRole::State;
				graph.StateMachine = 0;
				const bool first = machine.States.empty();
				if (first)
					machine.EntryState = state.Id;
				m_State = state.Name;
				const std::string stateId = state.Id;
				machine.States.push_back(std::move(state));
				if (!first)
					m_Notes.push_back(fmt::format("The graph blends no clips by speed, so it stays as it is and the clips are in a state of their own, '{}'", m_State));

				Target target;
				target.Graph = static_cast<uint32_t>(m_Data.Graphs.size() - 1);
				target.State = m_State;
				m_StateGraph = target.Graph;
				if (!Place(target, m_Request.CharacterScale))
					return false;
				if (m_Request.Idle)
					AddIdle(target, *m_Request.Idle);
				// A blend for a single clip too: the next one joins it.
				target.Blend = AddNode(m_Data.Graphs[target.Graph], "Movement", c_BlendByDirection);
				SetProperty(FindNode(m_Data.Graphs[target.Graph], target.Blend), "KeepStepPace", true);
				m_Side = GetFilledParameter(GraphParameterFill::SidewaysSpeed, "Side", {});
				m_Forward = GetFilledParameter(GraphParameterFill::ForwardSpeed, "Forward", {});
				AnimationFlowGraph& flow = m_Data.Graphs[target.Graph];
				LinkMotion(flow, m_Side, target.Blend, "X", c_FollowTime);
				LinkMotion(flow, m_Forward, target.Blend, "Y", c_FollowTime);
				flow.Links.push_back(AnimationGraphLink { target.Blend, std::string(AnimationGraphData::c_ResultNode), std::string(AnimationGraphData::c_RootResult) });
				Rebuild(target);
				return true;
			}

			// The pose in the center, whose own steps, if it has any, count for nothing there.
			void AddIdle(Target& target, const Clip& idle)
			{
				AnimationFlowGraph& graph = m_Data.Graphs[target.Graph];
				Source source;
				source.Used = idle;
				source.Used.Facts = nullptr;
				source.Node = AddNode(graph, idle.Name + "Clip", ClipNode::c_TypeName);
				AnimationGraphNode* node = FindNode(graph, source.Node);
				SetProperty(node, "Clip", idle.Asset);
				if (node)
					node->Name = AnimationGraphEdit::MakeName(idle.Name);
				target.Sources.insert(target.Sources.begin(), std::move(source));
			}

			// Ends a transition's graph in a node that says when it fires.
			// With `negated`, when that says no.
			std::string AddCondition(AnimationGraphTransition& transition, uint32_t machine, std::string_view id, std::string_view type, bool negated)
			{
				transition.Graph = static_cast<uint32_t>(m_Data.Graphs.size());
				AnimationFlowGraph& graph = m_Data.Graphs.emplace_back();
				graph.Role = AnimationGraphRole::Transition;
				graph.StateMachine = static_cast<int32_t>(machine);
				graph.ResultPosition = glm::vec2(320.0f, 0.0f);
				const std::string node = AddNode(graph, id, type);
				std::string answer = node;
				if (negated)
				{
					answer = AddNode(graph, std::string(id) + "Not", NotNode::c_TypeName);
					graph.Links.push_back(AnimationGraphLink { node, answer, "Input" });
				}
				graph.Links.push_back(AnimationGraphLink { answer, std::string(AnimationGraphData::c_ResultNode), "Condition" });
				Tidy(graph, transition.Graph);
				return node;
			}

			// A state that plays one clip.
			struct OwnState
			{
				std::string Name;
				std::string Node;      // The Clip node
				std::string Parameter; // That starts it
			};

			// The parameter that starts a clip: the one asked for when the graph has it, else a new one.
			std::optional<std::string> GetStarter(const std::string& name, GraphParameterType type)
			{
				AnimationGraphParameter parameter;
				parameter.Name = m_Request.Parameter.empty() ? name : m_Request.Parameter;
				parameter.Type = type;
				parameter.Group = "Actions";
				if (const int32_t found = m_Data.FindParameter(parameter.Name); found >= 0 && !m_Request.Parameter.empty())
				{
					const AnimationGraphParameter& present = m_Data.Parameters[static_cast<size_t>(found)];
					if (present.Type == type)
					{
						m_Notes.push_back(fmt::format("The {} '{}' was in the graph already, so what else it starts there starts too: another name gives '{}' one of its own",
							type == GraphParameterType::Bool ? "switch" : "trigger", present.Name, name));
						return present.Name;
					}
					Fail(fmt::format("The parameter '{}' is a {}, not a {}", present.Name, GraphParameterTypeToString(present.Type), GraphParameterTypeToString(type)));
					return std::nullopt;
				}
				for (int number = 2; m_Data.FindParameter(parameter.Name) >= 0; number++)
					parameter.Name = fmt::format("{}{}", name, number);
				m_Data.Parameters.push_back(parameter);
				return parameter.Name;
			}

			// Gives a clip a state that leads to `home` (an id; "": nowhere, and nothing starts it) when the clip or its parameter is over. A
			// trigger starts it out of every other state, a Bool only out of `home`: what plays once is not cut short by one that stays true.
			std::optional<OwnState> AddOwnState(const Clip& clip, Purpose purpose, uint32_t machineIndex, const std::string& home, const std::string& mask, const glm::vec2& position)
			{
				constexpr float c_LongestFade = 0.2f; // Seconds
				constexpr float c_FadePart = 0.25f;   // Of the clip, at most
				constexpr float c_LeastDuration = 0.05f;
				const bool stays = purpose == Purpose::Staying;
				if (!stays && clip.Duration < c_LeastDuration)
				{
					Fail(fmt::format("'{}' is a single pose, not something to do once", clip.Name));
					return std::nullopt;
				}
				const AnimationNodeDescriptor* descriptor = m_Registry.Find(c_StateMachine);
				const std::string name = AnimationGraphEdit::MakeName(clip.Name);
				AnimationGraphState state;
				state.Name = MakeStateName(m_Data.StateMachines[machineIndex], name);
				state.Id = AnimationGraphEdit::MakeUniqueId(m_Data, state.Name);
				state.Position = position;
				if (!descriptor || !AnimationGraphData::MakeStateDefaults(*descriptor, state))
				{
					Fail("The graph's state machine takes no states");
					return std::nullopt;
				}
				state.Graph = static_cast<uint32_t>(m_Data.Graphs.size());
				const std::string stateId = state.Id;
				const uint32_t stateGraph = state.Graph;
				OwnState own;
				own.Name = state.Name;
				if (m_Data.StateMachines[machineIndex].EntryState.empty())
					m_Data.StateMachines[machineIndex].EntryState = stateId;
				// In the document before the next id is made: long names are cut to the same one, which must be seen as taken.
				m_Data.StateMachines[machineIndex].States.push_back(std::move(state));
				{
					AnimationFlowGraph& graph = m_Data.Graphs.emplace_back();
					graph.Role = AnimationGraphRole::State;
					graph.StateMachine = static_cast<int32_t>(machineIndex);
					graph.ResultPosition = glm::vec2(320.0f, 0.0f);
					own.Node = AddNode(graph, clip.Name + "Clip", ClipNode::c_TypeName);
					SetProperty(FindNode(graph, own.Node), "Clip", clip.Asset);
					SetProperty(FindNode(graph, own.Node), "Loop", stays && clip.Closes);
					if (AnimationGraphNode* made = FindNode(graph, own.Node))
						made->Name = name;
					graph.Links.push_back(AnimationGraphLink { own.Node, std::string(AnimationGraphData::c_ResultNode), std::string(AnimationGraphData::c_RootResult) });
					if (!mask.empty())
					{
						const std::string part = AddNode(graph, clip.Name + "Mask", BoneMaskNode::c_TypeName);
						SetProperty(FindNode(graph, part), "Mask", mask);
						graph.Links.push_back(AnimationGraphLink { part, std::string(AnimationGraphData::c_ResultNode), "LayerBoneMask" });
					}
					Tidy(graph, stateGraph);
				}
				if (home.empty())
					return own;

				const std::optional<std::string> starter = GetStarter(name, stays ? GraphParameterType::Bool : GraphParameterType::Trigger);
				if (!starter)
					return std::nullopt;
				own.Parameter = *starter;
				const float fade = stays ? c_LongestFade : std::min(c_LongestFade, clip.Duration * c_FadePart);
				AnimationGraphTransition into;
				into.Id = AnimationGraphEdit::MakeUniqueId(m_Data, "To" + stateId);
				into.From = stays ? home : std::string();
				into.To = stateId;
				const bool started = AddTransition(*descriptor, m_Data.StateMachines[machineIndex], into, fade, stays ? BoolParameterNode::c_TypeName : TriggerParameterNode::c_TypeName,
					own.Parameter, machineIndex);
				AnimationGraphTransition back;
				back.Id = AnimationGraphEdit::MakeUniqueId(m_Data, stateId + "Done");
				back.From = stateId;
				back.To = home;
				const bool ended = started && (stays ? AddTransition(*descriptor, m_Data.StateMachines[machineIndex], back, fade, BoolParameterNode::c_TypeName, own.Parameter, machineIndex, true)
					: AddTransition(*descriptor, m_Data.StateMachines[machineIndex], back, fade, StateCompletedConditionNode::c_TypeName, {}, machineIndex));
				if (!ended)
				{
					Fail("The graph's state machine takes no transitions");
					return std::nullopt;
				}
				return own;
			}

			// ": the trigger Wave starts it", for a state that a parameter starts; else nothing.
			std::string DescribeStarter(const AnimationStateMachine& machine, const std::string& state) const
			{
				for (const AnimationGraphTransition& transition : machine.Transitions)
				{
					if (transition.To != state)
						continue;
					for (const AnimationGraphNode& node : m_Data.Graphs[transition.Graph].Nodes)
					{
						if (const std::string starter = DescribeStarter(node); !starter.empty())
							return starter;
					}
				}
				return {};
			}

			// The same for one node of a transition: a parameter by itself, or tests in one node, as converted graphs have them.
			static std::string DescribeStarter(const AnimationGraphNode& node)
			{
				const auto describe = [](bool isSwitch, const std::string& parameter) { return fmt::format(": the {} {} starts it", isSwitch ? "switch" : "trigger", parameter); };
				if (node.Type == BoolParameterNode::c_TypeName || node.Type == TriggerParameterNode::c_TypeName)
					return describe(node.Type == BoolParameterNode::c_TypeName, GetProperty<std::string>(node.Properties, 0, {}));
				if (node.Type != ParameterConditionsNode::c_TypeName || node.Lists.size() <= ParameterConditionsNode::c_ConditionsList)
					return {};
				for (const std::vector<PropertyValue>& condition : node.Lists[ParameterConditionsNode::c_ConditionsList].Items)
				{
					const int32_t mode = GetProperty<int32_t>(condition, ParameterConditionsNode::c_ModeField, 0);
					if (mode == static_cast<int32_t>(ParameterConditionsNode::Mode::True) || mode == static_cast<int32_t>(ParameterConditionsNode::Mode::Set))
						return describe(mode == static_cast<int32_t>(ParameterConditionsNode::Mode::True), GetProperty<std::string>(condition, ParameterConditionsNode::c_ParameterField, {}));
				}
				return {};
			}

			// The lines for the end of OnUpdate that start a clip, by a key as an example, which play as they are pasted.
			void AddStarterLines(std::string& script, const OwnState& own, Purpose purpose) const
			{
				constexpr std::string_view c_Keys = "KLOPJHGB"; // One for each clip, as far as they go
				const char key = c_Keys[m_Placed.size() % c_Keys.size()];
				const auto quote = [](const std::string& text) { return nlohmann::json(text).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace); };
				const AnimationGraphMovement::ScriptReach& reach = m_Request.Reach;
				if (script.empty())
				{
					script = fmt::format("// At the end of OnUpdate in a script on {}. The {} an example.\n", reach.Entity.empty() ? std::string("the character") : quote(reach.Entity),
						m_Request.Clips.size() > 1 ? "keys are" : "key is");
				}
				const auto add = [&](const char* when, const char* call, const char* value)
				{
					script += fmt::format("if (Strata::Input::{}(Strata::Key::{}))\n\t{}.{}({}{});\n", when, key, reach.Animator, call, quote(own.Parameter), value);
				};
				if (purpose == Purpose::Staying)
				{
					add("IsKeyPressed", "SetBool", ", true");
					add("IsKeyReleased", "SetBool", ", false");
				}
				else
				{
					add("IsKeyPressed", "SetTrigger", "");
				}
			}

			static std::string MakeStateName(const AnimationStateMachine& machine, const std::string& name)
			{
				std::string unique = name;
				for (int number = 2; std::any_of(machine.States.begin(), machine.States.end(), [&unique](const AnimationGraphState& other) { return other.Name == unique; }); number++)
					unique = fmt::format("{}{}", name, number);
				return unique;
			}

			// Below the machine's other states.
			static glm::vec2 FindFreePosition(const AnimationStateMachine& machine)
			{
				glm::vec2 below(0.0f);
				for (const AnimationGraphState& other : machine.States)
					below = glm::vec2(std::min(below.x, other.Position.x), std::max(below.y, other.Position.y + 120.0f));
				return below;
			}

			// Staying, Once and Gesture: every clip in a state that a parameter starts.
			EditResult UseByParameter(const std::vector<const Clip*>& all)
			{
				const Purpose purpose = m_Request.As;
				if (!m_Request.Parameter.empty() && m_Request.Clips.size() > 1)
					return Refuse("One parameter starts one clip: name it with a single clip, or leave it out");
				bool understood = false;
				uint32_t machineIndex = 0;
				std::string mask;
				if (!(purpose == Purpose::Gesture ? FindGestureLayer(machineIndex, mask) : FindPosingMachine(machineIndex, understood)))
					return Refuse(m_Error);
				if (purpose == Purpose::Gesture)
					understood = true;
				std::string script;
				for (const Clip& clip : m_Request.Clips)
				{
					const AnimationStateMachine& machine = m_Data.StateMachines[machineIndex];
					const auto plays = std::find_if(machine.States.begin(), machine.States.end(), [&](const AnimationGraphState& state) { return PlaysAlone(state, clip.Asset); });
					if (plays != machine.States.end())
						return Refuse(fmt::format("The state '{}' plays '{}' already{}", plays->Name, clip.Name, DescribeStarter(machine, plays->Id)));
					std::string home = machine.EntryState;
					if (purpose == Purpose::Gesture)
						home = FindOffState(machine)->Id;
					else if (!m_Request.State.empty())
					{
						const auto asked = std::find_if(machine.States.begin(), machine.States.end(), [this](const AnimationGraphState& state) { return state.Id == m_Request.State || state.Name == m_Request.State; });
						if (asked == machine.States.end())
							return Refuse(fmt::format("The state machine that poses the character has no state '{}' to go back to", m_Request.State));
						home = asked->Id;
					}
					const std::optional<OwnState> own = AddOwnState(clip, purpose, machineIndex, home, mask, FindFreePosition(machine));
					if (!own)
						return Refuse(m_Error);
					const std::vector<AnimationGraphState>& states = m_Data.StateMachines[machineIndex].States;
					const auto returns = std::find_if(states.begin(), states.end(), [&home](const AnimationGraphState& state) { return state.Id == home; });
					if (m_State.empty())
					{
						m_State = own->Name;
						m_StateGraph = states.back().Graph;
					}
					if (home.empty())
						m_Notes.push_back(fmt::format("The graph had no states, so it starts with '{}' and nothing leads out of it yet", own->Name));
					else
						AddStarterLines(script, *own, purpose);
					if (purpose == Purpose::Staying && !clip.Closes)
						m_Details.push_back(fmt::format("'{}' ends in another pose than it starts in, so its Clip node does not loop", clip.Name));
					m_Placed.push_back({ { "clip", UUIDToJson(clip.Asset) }, { "name", clip.Name }, { "node", own->Node }, { "state", own->Name }, { "parameter", own->Parameter },
						{ "loops", purpose == Purpose::Staying && clip.Closes }, { "returns", home.empty() ? std::string() : returns->Name } });
				}
				NoteJoints(all);
				AnimationGraphProblem problem;
				if (!m_Data.Validate(m_Registry, &problem))
					return Refuse(fmt::format("The edit does not fit the graph: {}", problem.ToString()));
				std::vector<std::string> names;
				for (const Clip& clip : m_Request.Clips)
					names.push_back(clip.Name);
				EditResult result;
				result.Success = true;
				result.Description = fmt::format("Use {} {}", ListNames(names), purpose == Purpose::Staying ? (names.size() > 1 ? "as states" : "as a state") : purpose == Purpose::Once ? "once" : "as a gesture");
				result.Value = { { "state", m_State }, { "added", understood }, { "reached", IsReached() }, { "clips", std::move(m_Placed) }, { "notes", std::move(m_Notes) },
					{ "details", std::move(m_Details) } };
				if (!script.empty())
					result.Value["script"] = std::move(script);
				result.Data = std::move(m_Data);
				return result;
			}

			// Whether a state's pose is this clip and nothing else.
			bool PlaysAlone(const AnimationGraphState& state, AssetHandle clip) const
			{
				const AnimationGraphNode* pose = FindSource(m_Data.Graphs[state.Graph], AnimationGraphData::c_ResultNode, AnimationGraphData::c_RootResult);
				return pose && pose->Type == ClipNode::c_TypeName && GetProperty<UUID>(pose->Properties, ClipNode::c_ClipProperty, UUID::Null()) == clip;
			}

			// The input of the root graph that takes the character's pose, before IK puts its limbs where they belong.
			AnimationGraphLink FindPoseInput() const
			{
				const AnimationFlowGraph& root = m_Data.Graphs[0];
				AnimationGraphLink input { {}, std::string(AnimationGraphData::c_ResultNode), std::string(AnimationGraphData::c_RootResult) };
				const AnimationGraphNode* source = FindSource(root, input.To, input.Pin);
				while (source && (source->Type == FootIKNode::c_TypeName || source->Type == TwoBoneIKNode::c_TypeName))
				{
					input.To = source->Id;
					input.Pin = "Input";
					source = FindSource(root, input.To, input.Pin);
				}
				input.From = source ? source->Id : std::string();
				return input;
			}

			// The state machine that poses the character, below its layers. A graph whose pose comes from something else keeps it, and the
			// states go into a machine that nothing plays yet.
			bool FindPosingMachine(uint32_t& outMachine, bool& outUnderstood)
			{
				AnimationFlowGraph& root = m_Data.Graphs[0];
				AnimationGraphLink input = FindPoseInput();
				const bool posed = !input.From.empty();
				const AnimationGraphNode* source = FindNode(root, input.From);
				while (source && source->Type == LayerBlendNode::c_TypeName)
					source = FindSource(root, source->Id, "Base");
				outUnderstood = !posed || (source && source->Type == c_StateMachine);
				if (posed && !outUnderstood)
				{
					m_Notes.push_back("No state machine poses the character, so the graph stays as it is and this is in a state machine of its own: link that into the graph where it should play");
					const auto idle = std::find_if(root.Nodes.begin(), root.Nodes.end(), [&root](const AnimationGraphNode& node)
					{
						return node.Type == c_StateMachine && std::none_of(root.Links.begin(), root.Links.end(), [&node](const AnimationGraphLink& link) { return link.From == node.Id; });
					});
					source = idle != root.Nodes.end() ? &*idle : nullptr;
				}
				if (source)
				{
					outMachine = static_cast<uint32_t>(source->StateMachine);
					return true;
				}
				const std::optional<uint32_t> made = AddMachine("Actions");
				if (!made)
					return false;
				outMachine = *made;
				if (!posed)
					root.Links.push_back(AnimationGraphLink { m_Data.StateMachines[outMachine].Node, input.To, input.Pin });
				Tidy(root, 0);
				return true;
			}

			std::optional<uint32_t> AddMachine(const std::string& name)
			{
				AnimationFlowGraph& root = m_Data.Graphs[0];
				const std::string id = AddNode(root, name, c_StateMachine);
				AnimationGraphNode* node = FindNode(root, id);
				if (!node)
				{
					Fail("The graph takes no state machine");
					return std::nullopt;
				}
				node->StateMachine = static_cast<int32_t>(m_Data.StateMachines.size());
				m_Data.StateMachines.push_back(AnimationStateMachine { id, {}, {}, {} });
				return static_cast<uint32_t>(m_Data.StateMachines.size() - 1);
			}

			const AnimationGraphState* FindOffState(const AnimationStateMachine& machine) const
			{
				const AnimationNodeDescriptor* descriptor = m_Registry.Find(c_StateMachine);
				for (size_t property = 0; descriptor && property < descriptor->StateProperties.size(); property++)
				{
					if (descriptor->StateProperties[property].Info.Name != "IsOffState")
						continue;
					const auto off = std::find_if(machine.States.begin(), machine.States.end(),
						[property](const AnimationGraphState& state) { return GetProperty<bool>(state.Properties, static_cast<uint32_t>(property), false); });
					return off != machine.States.end() ? &*off : nullptr;
				}
				return nullptr;
			}

			// The state machine of the layer that gestures play in, and the mask of the joints they move.
			bool FindGestureLayer(uint32_t& outMachine, std::string& outMask)
			{
				if (!FindGestureMask(outMask))
					return false;
				AnimationFlowGraph& root = m_Data.Graphs[0];
				const AnimationGraphLink input = FindPoseInput();
				if (input.From.empty())
					return Fail("The graph has no pose yet that a gesture could be laid over: use clips for moving or for what the character stays in first");
				std::string blend = FindNode(root, input.From)->Type == LayerBlendNode::c_TypeName ? input.From : std::string();
				const uint32_t layers = blend.empty() ? 0 : FindNode(root, blend)->DynamicInputs;
				for (uint32_t layer = 0; layer < layers; layer++)
				{
					const AnimationGraphNode* node = FindSource(root, blend, fmt::format("Layer{}", layer));
					const AnimationGraphNode* machine = node ? FindSource(root, node->Id, "Input") : nullptr;
					if (!machine || machine->Type != c_StateMachine || !FindOffState(m_Data.StateMachines[static_cast<size_t>(machine->StateMachine)]))
						continue;
					outMachine = static_cast<uint32_t>(machine->StateMachine);
					return true;
				}
				if (layers >= LayerBlendNode::c_MaxLayers)
					return Fail("The graph has no room for another layer");
				if (blend.empty())
				{
					blend = AddNode(root, "Layers", LayerBlendNode::c_TypeName);
					for (AnimationGraphLink& link : root.Links)
					{
						if (link.To == input.To && link.Pin == input.Pin)
							link.From = blend;
					}
					root.Links.push_back(AnimationGraphLink { input.From, blend, "Base" });
				}
				const std::string layer = AddNode(root, "GestureLayer", PoseLayerNode::c_TypeName);
				if (AnimationGraphNode* node = FindNode(root, layer))
					node->Name = "Gestures";
				const std::optional<uint32_t> machine = AddMachine("Gestures");
				AnimationGraphNode* over = FindNode(root, blend);
				if (!machine || !over || !AnimationGraphData::SetDynamicInputCount(m_Registry, *over, layers + 1))
					return Fail("The graph takes no layer");
				outMachine = *machine;
				root.Links.push_back(AnimationGraphLink { m_Data.StateMachines[outMachine].Node, layer, "Input" });
				root.Links.push_back(AnimationGraphLink { layer, blend, fmt::format("Layer{}", layers) });
				Tidy(root, 0);
				return AddOffState(outMachine);
			}

			// The state in which the layer does nothing.
			bool AddOffState(uint32_t machineIndex)
			{
				const AnimationNodeDescriptor* descriptor = m_Registry.Find(c_StateMachine);
				AnimationGraphState state;
				state.Name = "None";
				state.Id = AnimationGraphEdit::MakeUniqueId(m_Data, "NoGesture");
				if (!descriptor || !AnimationGraphData::MakeStateDefaults(*descriptor, state))
					return Fail("The graph's state machine takes no states");
				for (size_t property = 0; property < descriptor->StateProperties.size() && property < state.Properties.size(); property++)
				{
					if (descriptor->StateProperties[property].Info.Name == "IsOffState")
						state.Properties[property] = true;
				}
				state.Graph = static_cast<uint32_t>(m_Data.Graphs.size());
				const uint32_t stateGraph = state.Graph;
				m_Data.StateMachines[machineIndex].EntryState = state.Id;
				m_Data.StateMachines[machineIndex].States.push_back(std::move(state));
				AnimationFlowGraph& graph = m_Data.Graphs.emplace_back();
				graph.Role = AnimationGraphRole::State;
				graph.StateMachine = static_cast<int32_t>(machineIndex);
				graph.ResultPosition = glm::vec2(320.0f, 0.0f);
				const std::string pose = AddNode(graph, "NoGesturePose", ReferencePoseNode::c_TypeName);
				graph.Links.push_back(AnimationGraphLink { pose, std::string(AnimationGraphData::c_ResultNode), std::string(AnimationGraphData::c_RootResult) });
				Tidy(graph, stateGraph);
				return FindOffState(m_Data.StateMachines[machineIndex]) || Fail("The graph takes no layer");
			}

			// The mask of the joint asked for and those below, or of the upper body: one the graph has that says just that, else a new one.
			bool FindGestureMask(std::string& outMask)
			{
				if (!m_Request.Character)
					return Fail("No character of the edited scene plays the graph, and only its joints tell what is its upper body: place it, with the graph as the Controller of its Animator");
				const Skeleton& skeleton = *m_Request.Character;
				const JointIndex top = m_Request.Joint.empty() ? AnimationGraphMovement::FindUpperBody(skeleton) : skeleton.FindJoint(m_Request.Joint);
				if (top == c_NoJoint)
				{
					return Fail(m_Request.Joint.empty() ? std::string("The character's upper body was not found by the names of its joints: name the joint it begins with (joint)")
						: fmt::format("The character has no joint '{}'", m_Request.Joint));
				}
				AnimationGraphBoneMask mask;
				mask.Name = m_Request.Joint.empty() ? std::string("UpperBody") : AnimationGraphEdit::MakeName(m_Request.Joint);
				std::vector<uint8_t> below(skeleton.GetJointCount(), 0);
				for (size_t joint = top; joint < below.size(); joint++)
				{
					const JointIndex parent = skeleton.GetParents()[joint];
					below[joint] = joint == top || (parent != c_NoJoint && below[parent]) ? 1 : 0;
					if (below[joint])
						mask.Weights.push_back({ skeleton.GetJointNames()[joint], 1.0f });
				}
				for (const AnimationGraphBoneMask& present : m_Data.BoneMasks)
				{
					if (present.DefaultWeight == mask.DefaultWeight && present.Weights == mask.Weights)
					{
						outMask = present.Name;
						return true;
					}
				}
				const std::string name = mask.Name;
				for (int number = 2; m_Data.FindBoneMask(mask.Name) >= 0; number++)
					mask.Name = fmt::format("{}{}", name, number);
				outMask = mask.Name;
				m_Details.push_back(fmt::format("The bone mask '{}' has the {} joints from '{}' on", mask.Name, mask.Weights.size(), skeleton.GetJointName(top)));
				m_Data.BoneMasks.push_back(std::move(mask));
				return true;
			}

			// What the character does once when a trigger is set, over its whole body: out of any state, and back to the clips' state.
			bool AddActions()
			{
				if (m_Request.Actions.empty())
					return true;
				const std::string moving = m_Data.StateMachines.front().EntryState;
				for (const Clip& clip : m_Request.Actions)
				{
					std::optional<OwnState> added = AddOwnState(clip, Purpose::Once, 0, moving, {}, glm::vec2(0.0f));
					if (!added)
						return false;
					m_AddedActions.push_back({ { "clip", UUIDToJson(clip.Asset) }, { "name", clip.Name }, { "state", added->Name }, { "trigger", added->Parameter } });
				}
				AnimationStateMachine& machine = m_Data.StateMachines.front();
				const std::vector<glm::vec2> positions = AnimationGraphEdit::LayOutStateMachine(machine);
				for (size_t state = 0; state < positions.size(); state++)
					machine.States[state].Position = positions[state];
				return true;
			}

			bool AddTransition(const AnimationNodeDescriptor& descriptor, AnimationStateMachine& machine, AnimationGraphTransition transition, float fade,
				std::string_view condition, const std::string& parameter, uint32_t machineIndex = 0, bool negated = false)
			{
				if (!AnimationGraphData::MakeTransitionDefaults(descriptor, transition))
					return false;
				for (size_t index = 0; index < descriptor.TransitionProperties.size() && index < transition.Properties.size(); index++)
				{
					if (descriptor.TransitionProperties[index].Info.Name == "Duration")
						transition.Properties[index] = fade;
				}
				// Its id is taken before its condition gets one.
				AnimationGraphTransition& added = machine.Transitions.emplace_back(std::move(transition));
				const std::string node = AddCondition(added, machineIndex, added.Id + "When", condition, negated);
				if (!parameter.empty())
					SetProperty(FindNode(m_Data.Graphs[added.Graph], node), "Parameter", parameter);
				return true;
			}
		private:
			// Strides too short for the character's speed, by how fast they go at their own pace.
			struct ShortStride
			{
				std::vector<std::string> Clips; // Quoted
				float Pace = 0.0f;
			};
		private:
			AnimationGraphData m_Data;
			const AnimationNodeRegistry& m_Registry;
			const Request& m_Request;
			std::string m_Error;
			float m_Scale = 1.0f; // The character's
			std::string m_State;        // The name of the state the clips are in; "": none, the graph's own blend
			uint32_t m_StateGraph = 0;  // Its graph
			std::string m_Side;
			std::string m_Forward;
			nlohmann::json m_Placed = nlohmann::json::array();
			std::vector<std::string> m_Replacing; // The new clips, quoted
			std::vector<std::string> m_Replaced;  // What each of them plays in place of
			std::vector<ShortStride> m_ShortStrides;
			nlohmann::json m_Notes = nlohmann::json::array();   // What the person should know or do
			nlohmann::json m_Details = nlohmann::json::array(); // What else changed
			nlohmann::json m_AddedActions = nlohmann::json::array();
			std::string m_Script; // What the character's script must do for the clips; "": nothing
		};

	}

	namespace AnimationGraphMovement
	{

		const char* PurposeToString(Purpose purpose)
		{
			switch (purpose)
			{
				case Purpose::Moving: return "Moving";
				case Purpose::Staying: return "Staying";
				case Purpose::Once: return "Once";
				case Purpose::Gesture: return "Gesture";
			}
			return "Moving";
		}

		std::optional<Purpose> PurposeFromString(std::string_view text)
		{
			for (const Purpose purpose : { Purpose::Moving, Purpose::Staying, Purpose::Once, Purpose::Gesture })
			{
				if (text == PurposeToString(purpose))
					return purpose;
			}
			return std::nullopt;
		}

		JointIndex FindUpperBody(const Skeleton& skeleton)
		{
			// Of the figure's height, at rest: a thigh begins above the first and ends below the second, also where the foot hangs from the
			// root and only the knee is below it.
			constexpr float c_LegStart = 0.25f;
			constexpr float c_LegReach = 0.4f;
			const std::vector<JointIndex>& parents = skeleton.GetParents();
			const std::vector<JointIndex> partners = ClipMirror::FindPartners(skeleton.GetJointNames());
			std::vector<glm::mat4> rest(skeleton.GetJointCount());
			skeleton.ComputeModelTransforms(skeleton.GetRestPose(), rest);
			// Of each joint with all below it.
			std::vector<float> lowest;
			std::vector<size_t> joints(rest.size(), 1);
			std::vector<size_t> depths(rest.size(), 0);
			float bottom = std::numeric_limits<float>::max();
			float top = std::numeric_limits<float>::lowest();
			for (const glm::mat4& joint : rest)
			{
				lowest.push_back(joint[3].y);
				bottom = std::min(bottom, joint[3].y);
				top = std::max(top, joint[3].y);
			}
			for (size_t joint = 0; joint < rest.size(); joint++)
				depths[joint] = parents[joint] != c_NoJoint ? depths[parents[joint]] + 1 : 0;
			for (size_t joint = rest.size(); joint-- > 0;)
			{
				if (parents[joint] == c_NoJoint)
					continue;
				lowest[parents[joint]] = std::min(lowest[parents[joint]], lowest[joint]);
				joints[parents[joint]] += joints[joint];
			}
			// The hips: the first joint of the middle that a pair of legs hangs from. Arms may reach as low, but hang from a later one; what
			// aims the knees has nothing below it.
			JointIndex hips = c_NoJoint;
			for (size_t joint = 0; joint < rest.size(); joint++)
			{
				const JointIndex parent = parents[joint];
				const bool isLeg = parent != c_NoJoint && partners[joint] != joint && partners[parent] == parent && joints[joint] > 1
					&& rest[joint][3].y > bottom + (top - bottom) * c_LegStart && lowest[joint] < bottom + (top - bottom) * c_LegReach;
				if (isLeg && (hips == c_NoJoint || depths[parent] < depths[hips]))
					hips = parent;
			}
			JointIndex upper = c_NoJoint;
			for (size_t joint = 0; joint < rest.size() && hips != c_NoJoint; joint++)
			{
				if (parents[joint] == hips && partners[joint] == joint && (upper == c_NoJoint || joints[joint] > joints[upper]))
					upper = static_cast<JointIndex>(joint);
			}
			return upper;
		}

		AnimationGraphEdit::Result Use(const AnimationGraphData& data, const AnimationNodeRegistry& registry, const Request& request)
		{
			return MovementEdit(data, registry, request).Run();
		}

		bool Travels(const AnimationClip& clip, const Skeleton& skeleton)
		{
			constexpr float c_LeastTravel = 0.1f; // Of the figure's size
			const JointIndex root = skeleton.GetRootMotionJoint();
			if (root == c_NoJoint)
				return false;
			const AnimationClipBinding binding = clip.Bind(skeleton);
			const RootMotionSetup setup = RootMotionSetup::Create(skeleton);
			const glm::vec3 travel = RootMotionMath::Sample(clip, binding, skeleton, setup, clip.GetDuration()).Position
				- RootMotionMath::Sample(clip, binding, skeleton, setup, 0.0f).Position;
			return glm::length(glm::vec2(travel.x, travel.z)) > c_LeastTravel * GetFigureSize(skeleton);
		}

		bool Closes(const AnimationClip& clip, const Skeleton& skeleton)
		{
			constexpr float c_SameSpot = 0.05f; // Of the figure's size
			const size_t count = skeleton.GetJointCount();
			const JointIndex root = skeleton.GetRootMotionJoint();
			if (count == 0)
				return true;
			const AnimationClipBinding binding = clip.Bind(skeleton);
			std::vector<JointPose> pose(skeleton.GetRestPose().begin(), skeleton.GetRestPose().end());
			std::vector<glm::mat4> first(count);
			std::vector<glm::mat4> last(count);
			clip.Sample(binding, 0.0f, pose);
			skeleton.ComputeModelTransforms(pose, first);
			clip.Sample(binding, clip.GetDuration(), pose);
			skeleton.ComputeModelTransforms(pose, last);
			const glm::vec3 travel = root != c_NoJoint ? glm::vec3(last[root][3] - first[root][3]) * glm::vec3(1.0f, 0.0f, 1.0f) : glm::vec3(0.0f);
			float most = 0.0f;
			for (size_t joint = 0; joint < count; joint++)
				most = std::max(most, glm::length(glm::vec3(last[joint][3] - first[joint][3]) - travel));
			return most <= c_SameSpot * GetFigureSize(skeleton);
		}

		ScriptReach FindScriptReach(const Scene& scene, Entity character)
		{
			ScriptReach reach;
			if (!character)
				return reach;
			reach.Entity = character.GetName();
			reach.ID = character.GetUUID();
			// The script beside what moves the character is the one a person adds to; one on the model itself may only play footsteps.
			Entity owner;
			for (Entity entity = character; entity; entity = entity.GetParent())
			{
				if (!entity.HasComponent<ScriptComponent>() || entity.GetComponent<ScriptComponent>().Scripts.empty())
					continue;
				if (!owner)
					owner = entity;
				if (entity.HasComponent<CharacterControllerComponent>() || entity.HasComponent<RigidBodyComponent>())
				{
					owner = entity;
					break;
				}
			}
			if (!owner || owner == character)
				return reach;
			reach.Entity = owner.GetName();
			reach.ID = owner.GetUUID();
			if (scene.FindEntityByName(character.GetName()) == character)
			{
				reach.Animator = fmt::format("Strata::Scene::FindEntityByName({}).GetAnimator()",
					nlohmann::json(character.GetName()).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
				return reach;
			}
			// Another entity has its name: down from the script, child by child.
			std::string path;
			for (Entity entity = character; entity != owner; entity = entity.GetParent())
			{
				const std::vector<Entity> siblings = entity.GetParent().GetChildren();
				path = fmt::format(".GetChildren()[{}]{}", std::find(siblings.begin(), siblings.end(), entity) - siblings.begin(), path);
			}
			reach.Animator = fmt::format("GetEntity(){}.GetAnimator()", path);
			return reach;
		}

		std::optional<Clip> Measure(const EditorAssetManager& assets, AssetHandle handle, const Skeleton* character, std::string* outError)
		{
			const std::optional<ClipMotion> motion = ClipMotion::Measure(assets, handle, outError, character);
			const Ref<const AnimationClip> own = motion ? AssetManager::LoadAssetSync<AnimationClip>(motion->Clip) : nullptr;
			if (!own)
				return std::nullopt;
			Clip clip;
			clip.Asset = handle;
			clip.Played = motion->Clip;
			clip.Name = motion->Name;
			clip.Facts = motion->Facts;
			clip.Reason = motion->Reason;
			clip.Duration = motion->Duration;
			clip.JointCount = own->GetTargetNames().size();
			if (character)
			{
				clip.UnknownJoints = ClipMotion::FindUnknownJoints(*own, *character);
				clip.Travels = Travels(*own, *character);
			}
			const AssetHandle joints = character ? UUID::Null() : ClipMotion::FindSkeleton(assets, handle);
			const Ref<Skeleton> itself = joints.IsValid() ? AssetManager::LoadAssetSync<Skeleton>(joints) : nullptr;
			if (const Skeleton* skeleton = character ? character : itself.get())
				clip.Closes = Closes(*own, *skeleton);
			// A clip setup has a sync track once it is bound to its clip.
			const Ref<AnimationClipSetup> setup = assets.GetAssetType(handle) == AssetType::AnimationClipSetup ? AssetManager::LoadAssetSync<AnimationClipSetup>(handle) : nullptr;
			const Ref<const AnimationClipSetup> bound = setup ? setup->GetBound(own) : nullptr;
			const SyncTrack& track = bound ? bound->GetSyncTrack() : own->GetSyncTrack();
			for (int32_t event = 0; event < track.GetEventCount(); event++)
				clip.SyncEvents.push_back(track.GetEventIDWithoutOffset(event));
			// A setup without tracks raises the clip's own events.
			if (setup)
			{
				const std::optional<AssetMetadata> metadata = assets.GetMetadata(handle);
				clip.Setup = metadata ? metadata->Name : handle.ToString();
			}
			if (setup && !setup->GetTracks().empty())
			{
				for (const AnimationEventTrack& events : setup->GetTracks())
				{
					for (const AnimationClipEvent& event : events.Events)
					{
						if (events.Type == AnimationEventType::ID && std::find(clip.Events.begin(), clip.Events.end(), event.ID) == clip.Events.end())
							clip.Events.push_back(event.ID);
					}
				}
			}
			else if (own->GetFacts())
			{
				clip.Events.emplace_back(AnimationClip::c_FootstepEvent);
			}
			return clip;
		}

		std::vector<Step> FindSteps(const AnimationGraphData& data)
		{
			std::vector<Step> steps;
			for (const AnimationFlowGraph& graph : data.Graphs)
			{
				for (const AnimationGraphNode& node : graph.Nodes)
				{
					if (node.Type != c_BlendByDirection)
						continue;
					const AnimationGraphParameter* side = FindParameterBehind(data, graph, FindSource(graph, node.Id, "X"));
					if (!side || side->Fill != GraphParameterFill::SidewaysSpeed)
						continue;
					for (size_t index = 0; index < node.DynamicInputProperties.size(); index++)
					{
						const std::vector<PropertyValue>& at = node.DynamicInputProperties[index];
						const glm::vec2 point(GetProperty<float>(at, 0, 0.0f), GetProperty<float>(at, 1, 0.0f));
						const AnimationGraphNode* clip = FindSource(graph, node.Id, SourcePin(index));
						if (point != glm::vec2(0.0f))
							steps.push_back({ clip && clip->Type == ClipNode::c_TypeName ? GetProperty<UUID>(clip->Properties, ClipNode::c_ClipProperty, UUID::Null()) : UUID::Null(), point });
					}
				}
			}
			return steps;
		}

		bool StepsAside(const AnimationGraphData& data)
		{
			return FindAsideReach(data) > 0.0f;
		}

		float FindAsideReach(const AnimationGraphData& data)
		{
			float reach = 0.0f;
			for (const Step& step : FindSteps(data))
			{
				const float pace = glm::length(step.Point);
				if ((step.Point.x != 0.0f || step.Point.y < 0.0f) && (reach == 0.0f || pace < reach))
					reach = pace;
			}
			return reach;
		}

		bool StepsToward(const AnimationGraphData& data, const glm::vec2& way)
		{
			const std::vector<Step> steps = FindSteps(data);
			return std::any_of(steps.begin(), steps.end(), [&way](const Step& step) { return CompareDirections(step.Point, way) >= std::cos(glm::radians(c_SameWayDegrees)); });
		}

		Entity FindCharacter(Scene& scene, AssetHandle controller)
		{
			for (const entt::entity handle : scene.GetRegistry().view<AnimatorComponent>())
			{
				if (scene.GetRegistry().get<AnimatorComponent>(handle).Controller == controller)
					return Entity(handle, &scene);
			}
			return Entity();
		}

		Entity CharacterFinder::Find(Scene& scene, AssetHandle asset, AssetHandle AnimatorComponent::* member)
		{
			if (!asset.IsValid())
				return Entity();
			entt::registry& registry = scene.GetRegistry();
			const auto plays = [&](entt::entity handle)
			{
				const AnimatorComponent* animator = registry.valid(handle) ? registry.try_get<AnimatorComponent>(handle) : nullptr;
				return animator && animator->*member == asset;
			};
			const bool same = m_Scene == &scene && m_Asset == asset && m_Member == member;
			if (same && plays(m_Found))
				return Entity(m_Found, &scene);
			// Found none: again when entities came or went, else twice a second (an animator given the asset).
			const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
			if (same && m_Found == entt::null && m_HierarchyVersion == scene.GetHierarchyVersion() && now < m_Next)
				return Entity();
			m_Scene = &scene;
			m_Asset = asset;
			m_Member = member;
			m_HierarchyVersion = scene.GetHierarchyVersion();
			m_Next = now + c_Interval;
			const auto animators = registry.view<AnimatorComponent>();
			const auto found = std::find_if(animators.begin(), animators.end(), plays);
			m_Found = found != animators.end() ? *found : entt::entity(entt::null);
			m_Searches++;
			return m_Found != entt::null ? Entity(m_Found, &scene) : Entity();
		}

		std::vector<AssetHandle> FindControllers(const EditorContext& context, AssetHandle clip)
		{
			std::vector<AssetHandle> controllers;
			std::vector<AssetHandle> others; // Of characters with another skeleton that has the clip's joints
			const EditorAssetManager* assets = context.GetAssetManager();
			const Ref<Scene>& scene = context.GetEditScene();
			const Ref<AnimationClip> played = assets && scene ? ClipMotion::LoadClip(*assets, clip) : nullptr;
			if (!played)
				return controllers;
			const AssetHandle skeleton = ClipMotion::FindSkeleton(*assets, clip);
			for (const entt::entity handle : scene->GetRegistry().view<AnimatorComponent>())
			{
				const AnimatorComponent& animator = scene->GetRegistry().get<AnimatorComponent>(handle);
				if (!animator.Skeleton.IsValid() || assets->GetAssetType(animator.Controller) != AssetType::AnimationController
					|| std::find(controllers.begin(), controllers.end(), animator.Controller) != controllers.end())
					continue;
				const Ref<AnimationController> controller = AssetManager::LoadAssetSync<AnimationController>(animator.Controller);
				if (!controller || !controller->IsGraph())
					continue;
				if (animator.Skeleton == skeleton)
				{
					std::erase(others, animator.Controller);
					controllers.push_back(animator.Controller);
					continue;
				}
				const Ref<Skeleton> joints = std::find(others.begin(), others.end(), animator.Controller) == others.end()
					? AssetManager::LoadAssetSync<Skeleton>(animator.Skeleton) : nullptr;
				if (joints && ClipMotion::FindUnknownJoints(*played, *joints).size() * 2 <= played->GetTargetNames().size())
					others.push_back(animator.Controller);
			}
			controllers.insert(controllers.end(), others.begin(), others.end());
			return controllers;
		}

		glm::vec2 GetBlendPoint(const glm::vec2& groundVelocity, float pace)
		{
			// x to the character's right: a model that faces +z has its left at +x.
			const float length = glm::length(groundVelocity);
			if (!(length > 0.0f))
				return glm::vec2(0.0f);
			glm::vec2 way = glm::vec2(-groundVelocity.x, groundVelocity.y) / length;
			const float limit = std::sin(glm::radians(c_AxisDegrees));
			if (std::abs(way.x) < limit)
				way = glm::vec2(0.0f, way.y < 0.0f ? -1.0f : 1.0f);
			else if (std::abs(way.y) < limit)
				way = glm::vec2(way.x < 0.0f ? -1.0f : 1.0f, 0.0f);
			const auto round = [](float value) { return std::round(value * 100.0f) / 100.0f + 0.0f; };
			return glm::vec2(round(way.x * pace), round(way.y * pace));
		}

	}

}
