#include <doctest/doctest.h>

#include "Editor/EditorContext.h"
#include "Editor/RotationHints.h"
#include "Editor/TransformEdit.h"
#include "Editor/ViewportToolSettings.h"

#include <Strata/Math/Math.h>
#include <Strata/Physics/PhysicsComponents.h>
#include <Strata/Physics/PhysicsSystem.h>
#include <Strata/Scene/Components.h>
#include <Strata/Scene/Scene.h>
#include <Strata/Scene/SceneSerializer.h>

#include <glm/gtc/matrix_transform.hpp>

#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	constexpr float c_Epsilon = 1e-4f;

	bool Near(const glm::vec3& a, const glm::vec3& b, float epsilon = c_Epsilon)
	{
		return Math::IsNearlyEqual(a, b, epsilon);
	}

	bool Near(const glm::mat4& a, const glm::mat4& b, float epsilon = c_Epsilon)
	{
		for (int column = 0; column < 4; column++)
		{
			for (int row = 0; row < 4; row++)
			{
				if (std::abs(a[column][row] - b[column][row]) > epsilon)
					return false;
			}
		}
		return true;
	}

	glm::mat4 Compose(const glm::vec3& translation, const glm::vec3& eulerDegrees, const glm::vec3& scale)
	{
		return Math::ComposeTransform(translation, Math::EulerDegreesToQuat(eulerDegrees), scale);
	}

	Entity CreateEntity(Scene& scene, const std::string& name, const glm::vec3& translation, const glm::vec3& eulerDegrees = glm::vec3(0.0f),
		const glm::vec3& scale = glm::vec3(1.0f), Entity parent = {})
	{
		Entity entity = parent ? scene.CreateChildEntity(parent, name) : scene.CreateEntity(name);
		TransformComponent& transform = entity.GetComponent<TransformComponent>();
		transform.Translation = translation;
		transform.Rotation = Math::EulerDegreesToQuat(eulerDegrees);
		transform.Scale = scale;
		return entity;
	}

	glm::vec3 WorldPosition(const Scene& scene, Entity entity)
	{
		return glm::vec3(scene.GetWorldTransform(entity)[3]);
	}

	nlohmann::json Snapshot(const EditorContext& context)
	{
		return SceneSerializer::Serialize(*context.GetEditScene())["Scene"]["Entities"];
	}

	// Counts the registry's update signals for transforms (what physics listens to).
	struct TransformSignalCounter
	{
		int Count = 0;
		void OnUpdate(entt::registry&, entt::entity) { Count++; }
	};

}

namespace
{

	constexpr uint64_t c_MaxHintsPlusOne = RotationHints::c_MaxHints + 1;

}

TEST_SUITE("Editor.TransformEdit")
{
	TEST_CASE("Rotation hints are found while their angles give the rotation, and dropped all at once at their cap")
	{
		RotationHints hints;
		const UUID entity;
		const glm::vec3 typed(45.0f, 90.0f, 45.0f);
		const glm::quat rotation = Math::EulerDegreesToQuat(typed);
		hints.Record(entity, "Transform", "Rotation", typed);
		CHECK(hints.Find(entity, "Transform", "Rotation", rotation) == typed);
		// Either sign of the quaternion, and within the match tolerance; not past it, nor for another property or entity.
		CHECK(hints.Find(entity, "Transform", "Rotation", -rotation) == typed);
		const auto turned = [&rotation](double degrees)
		{
			return glm::normalize(glm::angleAxis(static_cast<float>(glm::radians(degrees)), glm::vec3(1.0f, 0.0f, 0.0f)) * rotation);
		};
		CHECK(hints.Find(entity, "Transform", "Rotation", turned(RotationHints::c_MatchDegrees * 0.5)) == typed);
		CHECK_FALSE(hints.Find(entity, "Transform", "Rotation", turned(RotationHints::c_MatchDegrees * 2.0)).has_value());
		CHECK_FALSE(hints.Find(entity, "Transform", "Other", rotation).has_value());
		CHECK_FALSE(hints.Find(UUID(), "Transform", "Rotation", rotation).has_value());
		// Angles that are not numbers are never kept.
		hints.Record(entity, "Transform", "Rotation", glm::vec3(std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f));
		CHECK(hints.Find(entity, "Transform", "Rotation", rotation) == typed);

		// At the cap, a new entity's hint drops all the others (a session edits far fewer); an existing one's replaces it.
		for (size_t index = 1; index < RotationHints::c_MaxHints; index++)
			hints.Record(UUID(index), "Transform", "Rotation", glm::vec3(0.0f));
		hints.Record(entity, "Transform", "Rotation", typed);
		CHECK(hints.Find(entity, "Transform", "Rotation", rotation) == typed);
		CHECK(hints.Find(UUID(1), "Transform", "Rotation", glm::quat(1.0f, 0.0f, 0.0f, 0.0f)).has_value());
		hints.Record(UUID(c_MaxHintsPlusOne), "Transform", "Rotation", glm::vec3(0.0f));
		CHECK_FALSE(hints.Find(entity, "Transform", "Rotation", rotation).has_value());
		CHECK_FALSE(hints.Find(UUID(1), "Transform", "Rotation", glm::quat(1.0f, 0.0f, 0.0f, 0.0f)).has_value());
		CHECK(hints.Find(UUID(c_MaxHintsPlusOne), "Transform", "Rotation", glm::quat(1.0f, 0.0f, 0.0f, 0.0f)).has_value());
	}

	TEST_CASE("World transforms convert to local ones under rotated and scaled parents")
	{
		const glm::mat4 world = Compose(glm::vec3(3.0f, -2.0f, 5.0f), glm::vec3(10.0f, 70.0f, -30.0f), glm::vec3(1.5f, 0.5f, 2.0f));

		// Top level: the world transform is the local one.
		std::optional<TransformComponent> local = TransformEdit::WorldToLocal(glm::mat4(1.0f), world);
		REQUIRE(local);
		CHECK(Near(local->GetTransform(), world));

		// Rotated parents with uniform scale (also mirrored) and parents scaled along the child's axes are exact.
		const glm::mat4 parents[] = {
			Compose(glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 45.0f, 0.0f), glm::vec3(1.0f)),
			Compose(glm::vec3(-4.0f, 0.5f, 9.0f), glm::vec3(30.0f, -60.0f, 15.0f), glm::vec3(2.5f)),
			Compose(glm::vec3(0.0f), glm::vec3(0.0f, 90.0f, 0.0f), glm::vec3(-2.0f, 2.0f, 2.0f)),
			Compose(glm::vec3(1.0f), glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(3.0f, 0.5f, 1.25f))
		};
		const glm::mat4 children[] = {
			world,
			Compose(glm::vec3(0.5f, 1.0f, -2.0f), glm::vec3(0.0f), glm::vec3(1.0f, 2.0f, 3.0f))
		};
		for (size_t parentIndex = 0; parentIndex < std::size(parents); parentIndex++)
		{
			for (const glm::mat4& child : children)
			{
				CAPTURE(parentIndex);
				// Only shear-free combinations: a non-uniformly scaled parent with a rotated child cannot be expressed exactly.
				if (parentIndex == 3 && &child == &children[0])
					continue;
				local = TransformEdit::WorldToLocal(parents[parentIndex], child);
				REQUIRE(local);
				CHECK(Near(parents[parentIndex] * local->GetTransform(), child, 1e-3f));
			}
		}

		// A non-uniformly scaled parent with a rotated child gives the nearest transform: the position stays exact.
		local = TransformEdit::WorldToLocal(parents[3], world);
		REQUIRE(local);
		CHECK(Near(glm::vec3((parents[3] * local->GetTransform())[3]), glm::vec3(world[3]), 1e-3f));

		// Singular parents and non-finite matrices cannot be converted.
		CHECK_FALSE(TransformEdit::WorldToLocal(Compose(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 1.0f)), world));
		glm::mat4 broken = world;
		broken[3][0] = std::nanf("");
		CHECK_FALSE(TransformEdit::WorldToLocal(glm::mat4(1.0f), broken));
		CHECK_FALSE(TransformEdit::WorldToLocal(glm::mat4(1.0f), glm::mat4(0.0f)));
	}

	TEST_CASE("Gizmo names parse back")
	{
		for (GizmoOperation operation : { GizmoOperation::None, GizmoOperation::Translate, GizmoOperation::Rotate, GizmoOperation::Scale })
			CHECK(GizmoOperationFromString(GizmoOperationToString(operation)) == operation);
		for (GizmoSpace space : { GizmoSpace::Local, GizmoSpace::World })
			CHECK(GizmoSpaceFromString(GizmoSpaceToString(space)) == space);
		CHECK_FALSE(GizmoOperationFromString("translate"));
		CHECK_FALSE(GizmoSpaceFromString("Global"));
	}

	TEST_CASE("Translating under a rotated, scaled parent moves by the world offset and is one undo step")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 90.0f, 0.0f), glm::vec3(2.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(1.0f, 0.5f, 1.0f), parent);
		const TransformComponent childStart = child.GetComponent<TransformComponent>();
		const glm::vec3 start = WorldPosition(scene, child);
		const nlohmann::json before = Snapshot(context);
		context.Select(child.GetUUID());

		CHECK_FALSE(TransformDrag::Begin(context, GizmoOperation::None));
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		CHECK(Near(drag->GetStartTransform(), scene.GetWorldTransform(child)));
		CHECK(drag->GetEntities() == std::vector<UUID> { child.GetUUID() });

		// The gizmo reports absolute matrices frame by frame; only the last one counts.
		for (int frame = 1; frame <= 5; frame++)
		{
			const glm::mat4 gizmo = glm::translate(glm::mat4(1.0f), glm::vec3(0.5f * static_cast<float>(frame), 0.0f, -1.0f)) * drag->GetStartTransform();
			std::string error;
			REQUIRE_MESSAGE(drag->Update(context, gizmo, &error), error);
		}
		drag->End(context);
		CHECK(Near(WorldPosition(scene, child), start + glm::vec3(2.5f, 0.0f, -1.0f)));
		const TransformComponent& moved = child.GetComponent<TransformComponent>();
		CHECK(Math::IsNearlyEqual(moved.Rotation, childStart.Rotation));
		CHECK(moved.Scale == childStart.Scale);

		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);
		CHECK(history[0] == "Move Entity");
		const nlohmann::json after = Snapshot(context);
		REQUIRE(context.Undo());
		CHECK(Snapshot(context) == before);
		REQUIRE(context.Redo());
		CHECK(Snapshot(context) == after);

		// A drag that ends where it started leaves no step.
		drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f)) * drag->GetStartTransform()));
		REQUIRE(drag->Update(context, drag->GetStartTransform()));
		drag->End(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 1);
		CHECK(Snapshot(context) == after);

		// A second drag is a second step, even for the same entity.
		drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)) * drag->GetStartTransform()));
		drag->End(context);
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
	}

	TEST_CASE("A change relative to the start moves, turns and scales together, and one that is not finite changes nothing")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Box", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f), glm::vec3(2.0f));
		context.Select(entity.GetUUID());
		const nlohmann::json before = Snapshot(context);
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		CHECK(Near(drag->GetCenter(), glm::vec3(1.0f, 2.0f, 3.0f)));

		TransformDelta delta;
		delta.Translation = glm::vec3(0.0f, 0.0f, -1.0f);
		delta.Rotation = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f));
		delta.Scale = glm::vec3(0.5f, 1.0f, 1.0f);
		CHECK_FALSE(delta.IsIdentity());
		std::string error;
		REQUIRE_MESSAGE(drag->Apply(context, delta, &error), error);
		CHECK(Near(WorldPosition(scene, entity), glm::vec3(1.0f, 2.0f, 2.0f)));
		const TransformComponent& transform = entity.GetComponent<TransformComponent>();
		CHECK(Near(transform.Scale, glm::vec3(1.0f, 2.0f, 2.0f)));
		CHECK(Near(transform.Rotation * glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f)));

		const nlohmann::json moved = Snapshot(context);
		delta.Translation.x = std::numeric_limits<float>::quiet_NaN();
		CHECK_FALSE(drag->Apply(context, delta, &error));
		CHECK(error == "The transform change is not finite");
		CHECK(Snapshot(context) == moved);

		// An identity change is the start, exactly.
		CHECK(TransformDelta().IsIdentity());
		REQUIRE(drag->Apply(context, TransformDelta()));
		drag->End(context);
		CHECK(Snapshot(context) == before);
		CHECK(context.GetUndoStack().GetHistory().empty());
	}

	TEST_CASE("Cancelling a drag puts every dragged entity back exactly and leaves the undo stack as it was")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity parent = CreateEntity(scene, "Parent", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(10.0f, 70.0f, -20.0f), glm::vec3(2.0f, 1.5f, 1.0f));
		Entity child = CreateEntity(scene, "Child", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 0.0f, 30.0f), glm::vec3(1.0f, -0.5f, 1.0f), parent);
		Entity other = CreateEntity(scene, "Other", glm::vec3(-3.0f, 0.5f, 2.0f), glm::vec3(5.0f, 0.0f, 45.0f), glm::vec3(0.3f));
		// An earlier step, which the cancelled drags must neither change nor merge with.
		context.Select(other.GetUUID());
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f)) * drag->GetStartTransform()));
		drag->End(context);
		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(history.size() == 1);

		const nlohmann::json before = Snapshot(context);
		const TransformComponent childStart = child.GetComponent<TransformComponent>();
		const TransformComponent otherStart = other.GetComponent<TransformComponent>();
		context.SetSelection({ child.GetUUID(), other.GetUUID() });
		for (const GizmoOperation operation : { GizmoOperation::Translate, GizmoOperation::Rotate, GizmoOperation::Scale })
		{
			INFO("operation ", static_cast<int>(operation));
			drag = TransformDrag::Begin(context, operation);
			REQUIRE(drag);
			for (int frame = 1; frame <= 3; frame++)
			{
				const float t = static_cast<float>(frame) / 3.0f;
				const glm::mat4 gizmo = Compose(glm::vec3(0.5f, -1.0f, 2.0f) * t, glm::vec3(20.0f, 33.0f, -7.0f) * t, glm::mix(glm::vec3(1.0f), glm::vec3(1.3f, 0.8f, 1.1f), t))
					* drag->GetStartTransform();
				REQUIRE(drag->Update(context, gizmo));
			}
			REQUIRE(Snapshot(context) != before);
			std::string error;
			CHECK_MESSAGE(drag->Cancel(context, &error), error);
			// Exactly as before (no matrix round trip), with the same undo and redo steps.
			const TransformComponent& childNow = child.GetComponent<TransformComponent>();
			const TransformComponent& otherNow = other.GetComponent<TransformComponent>();
			CHECK(childNow.Translation == childStart.Translation);
			CHECK(childNow.Rotation == childStart.Rotation);
			CHECK(childNow.Scale == childStart.Scale);
			CHECK(otherNow.Translation == otherStart.Translation);
			CHECK(otherNow.Rotation == otherStart.Rotation);
			CHECK(otherNow.Scale == otherStart.Scale);
			CHECK(Snapshot(context) == before);
			CHECK(context.GetUndoStack().GetHistory() == history);
		}

		// A drag cancelled before it changed anything records nothing either.
		drag = TransformDrag::Begin(context, GizmoOperation::Rotate);
		REQUIRE(drag);
		CHECK(drag->Cancel(context));
		CHECK(Snapshot(context) == before);
		CHECK(context.GetUndoStack().GetHistory() == history);

		// Undo still takes back the earlier step, and only it.
		REQUIRE(context.Undo());
		CHECK(other.GetComponent<TransformComponent>().Translation == otherStart.Translation - glm::vec3(0.0f, 1.0f, 0.0f));
		CHECK(child.GetComponent<TransformComponent>().Translation == childStart.Translation);
		CHECK_FALSE(context.GetUndoStack().CanUndo());
	}

	TEST_CASE("A drag cancelled after a save during it restores exactly, as an undo step of its own; while playing, with none")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity box = CreateEntity(scene, "Box", glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(0.0f, 40.0f, 0.0f), glm::vec3(1.5f));
		const TransformComponent start = box.GetComponent<TransformComponent>();
		context.Select(box.GetUUID());

		// A save during the drag ends its step's merging (UndoStack::Record never merges into a saved step): the restore
		// cannot be absorbed, so it is recorded after the drag's step and the scene is back exactly.
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Rotate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, Compose(glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 25.0f), glm::vec3(1.0f)) * drag->GetStartTransform()));
		context.GetUndoStack().MarkSaved();
		REQUIRE(drag->Cancel(context));
		const TransformComponent& now = box.GetComponent<TransformComponent>();
		CHECK(now.Translation == start.Translation);
		CHECK(now.Rotation == start.Rotation);
		CHECK(now.Scale == start.Scale);
		CHECK(context.GetUndoStack().GetHistory().size() == 2);
		// Undo takes back the restore, then the drag.
		REQUIRE(context.Undo());
		CHECK(box.GetComponent<TransformComponent>().Rotation != start.Rotation);
		REQUIRE(context.Undo());
		CHECK(box.GetComponent<TransformComponent>().Rotation == start.Rotation);

		// While playing: the running copy goes back exactly, the edited scene and the history stay as they were.
		const nlohmann::json edited = Snapshot(context);
		const std::vector<std::string> history = context.GetUndoStack().GetHistory();
		REQUIRE(context.Play());
		Entity running = context.GetActiveScene()->GetEntityByUUID(box.GetUUID());
		REQUIRE(running);
		const TransformComponent runningStart = running.GetComponent<TransformComponent>();
		drag = TransformDrag::Begin(context, GizmoOperation::Scale);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, Compose(glm::vec3(0.0f), glm::vec3(0.0f), glm::vec3(2.0f, 1.0f, 1.0f)) * drag->GetStartTransform()));
		REQUIRE(running.GetComponent<TransformComponent>().Scale != runningStart.Scale);
		REQUIRE(drag->Cancel(context));
		CHECK(running.GetComponent<TransformComponent>().Translation == runningStart.Translation);
		CHECK(running.GetComponent<TransformComponent>().Rotation == runningStart.Rotation);
		CHECK(running.GetComponent<TransformComponent>().Scale == runningStart.Scale);
		CHECK(context.GetUndoStack().GetHistory() == history);
		context.Stop();
		CHECK(Snapshot(context) == edited);
	}

	TEST_CASE("Selected entities follow the primary one; selected descendants are not moved twice")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity a = CreateEntity(scene, "A", glm::vec3(0.0f));
		Entity b = CreateEntity(scene, "B", glm::vec3(4.0f, 0.0f, 0.0f), glm::vec3(0.0f, 30.0f, 0.0f), glm::vec3(2.0f, 1.0f, 1.0f));
		Entity bChild = CreateEntity(scene, "BChild", glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), b);
		context.SetSelection({ b.GetUUID(), bChild.GetUUID(), a.GetUUID() }); // A is primary
		const glm::vec3 bStart = WorldPosition(scene, b);
		const glm::vec3 childStart = WorldPosition(scene, bChild);

		SUBCASE("Translate")
		{
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
			REQUIRE(drag);
			const std::vector<UUID> dragged = drag->GetEntities();
			CHECK(dragged.size() == 2);
			CHECK(std::find(dragged.begin(), dragged.end(), bChild.GetUUID()) == dragged.end());
			REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f))));
			drag->End(context);
			CHECK(Near(WorldPosition(scene, a), glm::vec3(1.0f, 2.0f, 3.0f)));
			CHECK(Near(WorldPosition(scene, b), bStart + glm::vec3(1.0f, 2.0f, 3.0f)));
			CHECK(Near(WorldPosition(scene, bChild), childStart + glm::vec3(1.0f, 2.0f, 3.0f)));
			CHECK(context.GetUndoStack().GetHistory() == std::vector<std::string> { "Move Entities" });
		}

		SUBCASE("Rotate around the primary entity's origin")
		{
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Rotate);
			REQUIRE(drag);
			const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			REQUIRE(drag->Update(context, glm::mat4_cast(turn)));
			CHECK(Near(WorldPosition(scene, a), glm::vec3(0.0f)));
			CHECK(Math::IsNearlyEqual(a.GetComponent<TransformComponent>().Rotation, turn));
			// B orbits A: +X becomes -Z after 90 degrees around +Y; its own turn adds up and its scale is kept.
			CHECK(Near(WorldPosition(scene, b), glm::vec3(0.0f, 0.0f, -4.0f), 1e-3f));
			CHECK(Math::IsNearlyEqual(b.GetComponent<TransformComponent>().Rotation, turn * Math::EulerDegreesToQuat(glm::vec3(0.0f, 30.0f, 0.0f)), 1e-4f));
			CHECK(b.GetComponent<TransformComponent>().Scale == glm::vec3(2.0f, 1.0f, 1.0f));
			drag->End(context);
			CHECK(context.GetUndoStack().GetHistory() == std::vector<std::string> { "Rotate Entities" });
		}

		SUBCASE("Scale by the primary entity's factor, positions from its origin")
		{
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Scale);
			REQUIRE(drag);
			REQUIRE(drag->Update(context, glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 3.0f, 0.5f))));
			drag->End(context);
			CHECK(Near(a.GetComponent<TransformComponent>().Scale, glm::vec3(2.0f, 3.0f, 0.5f)));
			CHECK(Near(b.GetComponent<TransformComponent>().Scale, glm::vec3(4.0f, 3.0f, 0.5f)));
			CHECK(Near(WorldPosition(scene, b), bStart * 2.0f)); // Twice as far from A along X
			CHECK(bChild.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f));
		}
	}

	TEST_CASE("Rotating and scaling keep mirrored entities mirrored the same way")
	{
		// Every sign pattern of the scale, under parents that are plain, rotated and scaled, or mirrored themselves.
		const glm::vec3 signs[] = {
			{ 1.0f, 1.0f, -1.0f }, { -1.0f, -1.0f, 1.0f }, { -1.0f, -1.0f, -1.0f }, { -1.0f, 1.0f, 1.0f }, { 1.0f, -1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }
		};
		const glm::mat4 parents[] = {
			glm::mat4(1.0f),
			Compose(glm::vec3(1.0f, -2.0f, 0.5f), glm::vec3(0.0f, 30.0f, 10.0f), glm::vec3(2.0f)),
			Compose(glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(20.0f, 0.0f, 0.0f), glm::vec3(-1.5f, 1.5f, 1.5f))
		};
		const glm::quat turn = glm::angleAxis(glm::radians(25.0f), glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f)));
		for (size_t parentIndex = 0; parentIndex < std::size(parents); parentIndex++)
		{
			for (size_t signIndex = 0; signIndex < std::size(signs); signIndex++)
			{
				CAPTURE(parentIndex);
				CAPTURE(signIndex);
				const glm::vec3& sign = signs[signIndex];
				EditorContext context(EditorContextSpecification { false });
				Scene& scene = *context.GetEditScene();
				glm::vec3 parentTranslation;
				glm::quat parentRotation;
				glm::vec3 parentScale;
				REQUIRE(Math::DecomposeTransform(parents[parentIndex], parentTranslation, parentRotation, parentScale));
				Entity parent = CreateEntity(scene, "Parent", parentTranslation, Math::QuatToEulerDegrees(parentRotation), parentScale);
				Entity entity = CreateEntity(scene, "Mirrored", glm::vec3(0.5f, 1.0f, -1.0f), glm::vec3(10.0f, 20.0f, 30.0f), glm::vec3(1.5f, 0.5f, 2.0f) * sign, parent);
				const TransformComponent startLocal = entity.GetComponent<TransformComponent>();
				const glm::mat4 start = scene.GetWorldTransform(entity);
				context.Select(entity.GetUUID());

				// Rotation turns the entity around its origin; nothing else may change, in particular no axis may flip.
				std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Rotate);
				REQUIRE(drag);
				const glm::vec3 origin(start[3]);
				const glm::mat4 rotated = glm::translate(glm::mat4(1.0f), origin) * glm::mat4_cast(turn) * glm::translate(glm::mat4(1.0f), -origin) * start;
				REQUIRE(drag->Update(context, rotated));
				drag->End(context);
				CHECK(Near(scene.GetWorldTransform(entity), rotated, 1e-4f));
				CHECK(entity.GetComponent<TransformComponent>().Scale == startLocal.Scale);
				REQUIRE(context.Undo());

				// Scaling multiplies the scale along the entity's own axes, whatever their signs.
				drag = TransformDrag::Begin(context, GizmoOperation::Scale);
				REQUIRE(drag);
				const glm::mat4 scaled = start * glm::scale(glm::mat4(1.0f), glm::vec3(2.0f, 0.5f, 1.5f));
				REQUIRE(drag->Update(context, scaled));
				drag->End(context);
				CHECK(Near(scene.GetWorldTransform(entity), scaled, 1e-4f));
				CHECK(Math::IsNearlyEqual(entity.GetComponent<TransformComponent>().Rotation, startLocal.Rotation));
			}
		}
	}

	TEST_CASE("Drag edits notify systems, skip deleted entities and stop when the scene changes")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity a = CreateEntity(scene, "A", glm::vec3(0.0f));
		Entity b = CreateEntity(scene, "B", glm::vec3(2.0f, 0.0f, 0.0f));
		context.SetSelection({ b.GetUUID(), a.GetUUID() });

		TransformSignalCounter counter;
		scene.GetRegistry().on_update<TransformComponent>().connect<&TransformSignalCounter::OnUpdate>(counter);
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 0.0f))));
		CHECK(counter.Count == 2);

		// A degenerate gizmo matrix changes nothing.
		std::string error;
		CHECK_FALSE(drag->Update(context, glm::mat4(0.0f), &error));
		CHECK_FALSE(error.empty());
		CHECK(Near(WorldPosition(scene, a), glm::vec3(1.0f, 0.0f, 0.0f)));

		// Entities deleted during the drag are skipped; without the primary entity the drag fails.
		scene.DestroyEntity(b);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(2.0f, 0.0f, 0.0f))));
		CHECK(Near(WorldPosition(scene, a), glm::vec3(2.0f, 0.0f, 0.0f)));
		scene.DestroyEntity(a);
		CHECK_FALSE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(3.0f, 0.0f, 0.0f)), &error));
		scene.GetRegistry().on_update<TransformComponent>().disconnect(&counter);

		// Another selection during a drag ends it: the gizmo's matrix belongs to the new primary entity.
		Entity d = CreateEntity(scene, "D", glm::vec3(0.0f));
		Entity e = CreateEntity(scene, "E", glm::vec3(5.0f, 0.0f, 0.0f));
		context.Select(d.GetUUID());
		drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		CHECK(drag->IsForSelection(context));
		context.Select(e.GetUUID());
		CHECK_FALSE(drag->IsForSelection(context));
		CHECK_FALSE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 1.0f, 0.0f)), &error));
		CHECK(error.find("selection changed") != std::string::npos);
		CHECK(Near(WorldPosition(scene, d), glm::vec3(0.0f)));
		CHECK(Near(WorldPosition(scene, e), glm::vec3(5.0f, 0.0f, 0.0f)));
		context.Select(d.GetUUID(), true); // Back as the primary selection: the drag continues
		CHECK(drag->IsForSelection(context));

		// Without a selection there is nothing to drag.
		context.ClearSelection();
		CHECK_FALSE(TransformDrag::Begin(context, GizmoOperation::Translate));

		// Starting or stopping play mode replaces the active scene: the drag cannot continue.
		Entity c = CreateEntity(scene, "C", glm::vec3(0.0f));
		context.Select(c.GetUUID());
		drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(context.Play());
		CHECK_FALSE(drag->Update(context, glm::mat4(1.0f), &error));
		CHECK(error.find("scene changed") != std::string::npos);
		context.Stop();
	}

	TEST_CASE("While playing, drags move the running scene without undo and physics follows")
	{
		EditorContext context(EditorContextSpecification { false });
		Entity wall = CreateEntity(*context.GetEditScene(), "Wall", glm::vec3(0.0f, 0.0f, -5.0f));
		wall.AddComponent<BoxColliderComponent>().HalfExtents = glm::vec3(1.0f);
		const nlohmann::json edited = Snapshot(context);
		REQUIRE(context.Play());
		Scene& running = *context.GetActiveScene();
		Entity runningWall = running.GetEntityByUUID(wall.GetUUID());
		REQUIRE(runningWall);
		context.Select(wall.GetUUID());

		PhysicsSystem* physics = running.GetSystem<PhysicsSystem>();
		REQUIRE(physics);
		const glm::vec3 down(0.0f, -1.0f, 0.0f);
		CHECK(physics->Raycast(glm::vec3(0.0f, 10.0f, -5.0f), down, 20.0f));

		// The static collider only follows signalled edits; the drag signals them.
		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, glm::translate(glm::mat4(1.0f), glm::vec3(10.0f, 0.0f, 0.0f)) * drag->GetStartTransform()));
		drag->End(context);
		running.OnUpdateRuntime(running.GetSettings().FixedTimestep);
		CHECK_FALSE(physics->Raycast(glm::vec3(0.0f, 10.0f, -5.0f), down, 20.0f));
		const std::optional<RaycastHit> hit = physics->Raycast(glm::vec3(10.0f, 10.0f, -5.0f), down, 20.0f);
		REQUIRE(hit);
		CHECK(hit->HitEntity == runningWall);

		CHECK(context.GetUndoStack().GetHistory().empty());
		context.Stop();
		CHECK(Snapshot(context) == edited);
	}

	TEST_CASE("Pivot names parse back")
	{
		for (TransformPivot pivot : { TransformPivot::Median, TransformPivot::BoundingBoxCenter, TransformPivot::ActiveElement, TransformPivot::IndividualOrigins })
			CHECK(TransformPivotFromString(TransformPivotToString(pivot)) == pivot);
		CHECK_FALSE(TransformPivotFromString("median").has_value());
		CHECK_FALSE(TransformPivotFromString("").has_value());
	}

	TEST_CASE("Each pivot is where the selection turns and scales around; moving ignores it; one undo step each")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		// Origins at 0, 2 and 7 along X; C is B's child (selected, so it follows B and counts for nothing).
		Entity a = CreateEntity(scene, "A", glm::vec3(0.0f));
		Entity b = CreateEntity(scene, "B", glm::vec3(2.0f, 0.0f, 0.0f));
		Entity c = CreateEntity(scene, "C", glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f), b);
		Entity d = CreateEntity(scene, "D", glm::vec3(7.0f, 0.0f, 0.0f));
		context.SetSelection({ b.GetUUID(), c.GetUUID(), d.GetUUID(), a.GetUUID() }); // A is primary

		CHECK(TransformEdit::GetMovedEntities(context) == std::vector<Entity> { b, d, a });
		CHECK(Near(*TransformEdit::ComputePivot(context, TransformPivot::Median), glm::vec3(3.0f, 0.0f, 0.0f)));
		CHECK(Near(*TransformEdit::ComputePivot(context, TransformPivot::BoundingBoxCenter), glm::vec3(3.5f, 0.0f, 0.0f)));
		CHECK(Near(*TransformEdit::ComputePivot(context, TransformPivot::ActiveElement), glm::vec3(0.0f)));
		CHECK(Near(*TransformEdit::ComputePivot(context, TransformPivot::IndividualOrigins), glm::vec3(3.0f, 0.0f, 0.0f)));

		const glm::quat turn = glm::angleAxis(glm::radians(90.0f), glm::vec3(0.0f, 0.0f, 1.0f)); // +X becomes +Y
		struct Expected
		{
			TransformPivot Pivot;
			float Center;
		};
		for (const Expected& expected : { Expected { TransformPivot::Median, 3.0f }, Expected { TransformPivot::BoundingBoxCenter, 3.5f },
			Expected { TransformPivot::ActiveElement, 0.0f } })
		{
			CAPTURE(TransformPivotToString(expected.Pivot));
			const nlohmann::json before = Snapshot(context);
			const glm::vec3 center(expected.Center, 0.0f, 0.0f);

			// Rotate: every origin turns around the pivot; the gizmo starts there with A's axes.
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Rotate, expected.Pivot);
			REQUIRE(drag);
			CHECK(Near(drag->GetCenter(), center));
			CHECK(Near(drag->GetGizmoStart(), glm::translate(glm::mat4(1.0f), center)));
			glm::mat4 gizmo = drag->GetGizmoStart() * glm::mat4_cast(turn);
			REQUIRE(drag->Update(context, gizmo));
			drag->End(context);
			for (const auto& [entity, x] : { std::pair { a, 0.0f }, std::pair { b, 2.0f }, std::pair { d, 7.0f } })
				CHECK(Near(WorldPosition(scene, entity), glm::vec3(expected.Center, x - expected.Center, 0.0f)));
			CHECK(Near(WorldPosition(scene, c), glm::vec3(expected.Center, 3.0f - expected.Center, 0.0f)));
			CHECK(context.GetUndoStack().GetHistory().back() == "Rotate Entities");
			REQUIRE(context.Undo());
			CHECK(Snapshot(context) == before);

			// Scale: twice as far from the pivot, each twice as large.
			drag = TransformDrag::Begin(context, GizmoOperation::Scale, expected.Pivot);
			REQUIRE(drag);
			REQUIRE(drag->Update(context, glm::scale(drag->GetGizmoStart(), glm::vec3(2.0f))));
			drag->End(context);
			for (const auto& [entity, x] : { std::pair { a, 0.0f }, std::pair { b, 2.0f }, std::pair { d, 7.0f } })
			{
				CHECK(Near(WorldPosition(scene, entity), glm::vec3(expected.Center + (x - expected.Center) * 2.0f, 0.0f, 0.0f)));
				CHECK(Near(entity.GetComponent<TransformComponent>().Scale, glm::vec3(2.0f)));
			}
			CHECK(c.GetComponent<TransformComponent>().Translation == glm::vec3(1.0f, 0.0f, 0.0f)); // Follows B, unchanged itself
			REQUIRE(context.Undo());
			CHECK(Snapshot(context) == before);

			// Move: everything by the gizmo's offset, wherever the pivot is.
			drag = TransformDrag::Begin(context, GizmoOperation::Translate, expected.Pivot);
			REQUIRE(drag);
			REQUIRE(drag->Update(context, glm::translate(drag->GetGizmoStart(), glm::vec3(0.0f, 0.0f, 1.0f))));
			drag->End(context);
			CHECK(Near(WorldPosition(scene, d), glm::vec3(7.0f, 0.0f, 1.0f)));
			CHECK(Near(WorldPosition(scene, a), glm::vec3(0.0f, 0.0f, 1.0f)));
			REQUIRE(context.Undo());
			CHECK(Snapshot(context) == before);
		}

		SUBCASE("Individual origins turn and scale each entity where it is")
		{
			const nlohmann::json before = Snapshot(context);
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Rotate, TransformPivot::IndividualOrigins);
			REQUIRE(drag);
			CHECK(Near(drag->GetCenter(), glm::vec3(3.0f, 0.0f, 0.0f))); // The gizmo sits at the median
			REQUIRE(drag->Update(context, drag->GetGizmoStart() * glm::mat4_cast(turn)));
			drag->End(context);
			CHECK(Near(WorldPosition(scene, a), glm::vec3(0.0f)));
			CHECK(Near(WorldPosition(scene, b), glm::vec3(2.0f, 0.0f, 0.0f)));
			CHECK(Near(WorldPosition(scene, d), glm::vec3(7.0f, 0.0f, 0.0f)));
			CHECK(Near(WorldPosition(scene, c), glm::vec3(2.0f, 1.0f, 0.0f))); // B's child turns with B
			CHECK(Math::IsNearlyEqual(d.GetComponent<TransformComponent>().Rotation, turn, 1e-4f));

			drag = TransformDrag::Begin(context, GizmoOperation::Scale, TransformPivot::IndividualOrigins);
			REQUIRE(drag);
			REQUIRE(drag->Update(context, glm::scale(drag->GetGizmoStart(), glm::vec3(3.0f))));
			drag->End(context);
			CHECK(Near(WorldPosition(scene, d), glm::vec3(7.0f, 0.0f, 0.0f)));
			CHECK(Near(d.GetComponent<TransformComponent>().Scale, glm::vec3(3.0f)));
			CHECK(context.GetUndoStack().GetHistory().size() == 2);
			REQUIRE(context.Undo());
			REQUIRE(context.Undo());
			CHECK(Snapshot(context) == before);
		}

		SUBCASE("A given point wins over the setting (a 3D cursor)")
		{
			std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Scale, TransformPivot::Median, glm::vec3(0.0f, 5.0f, 0.0f));
			REQUIRE(drag);
			CHECK(Near(drag->GetCenter(), glm::vec3(0.0f, 5.0f, 0.0f)));
			REQUIRE(drag->Update(context, glm::scale(drag->GetGizmoStart(), glm::vec3(2.0f))));
			drag->End(context);
			CHECK(Near(WorldPosition(scene, d), glm::vec3(14.0f, -5.0f, 0.0f)));
		}
	}

	TEST_CASE("The idle pivot is computed again only when the selection, its transforms or the setting change")
	{
		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity a = CreateEntity(scene, "A", glm::vec3(0.0f));
		Entity b = CreateEntity(scene, "B", glm::vec3(4.0f, 0.0f, 0.0f));
		PivotCache cache;
		CHECK_FALSE(cache.Get(context, TransformPivot::Median).has_value());
		context.SetSelection({ a.GetUUID(), b.GetUUID() });
		scene.UpdateWorldTransforms();
		CHECK(Near(*cache.Get(context, TransformPivot::Median), glm::vec3(2.0f, 0.0f, 0.0f)));
		CHECK(Near(*cache.Get(context, TransformPivot::ActiveElement), glm::vec3(4.0f, 0.0f, 0.0f)));

		// A write the scene was not told of is not seen (the transform contract); a signalled one is.
		b.GetComponent<TransformComponent>().Translation.x = 8.0f;
		CHECK(Near(*cache.Get(context, TransformPivot::Median), glm::vec3(2.0f, 0.0f, 0.0f)));
		b.MarkModified<TransformComponent>();
		scene.UpdateWorldTransforms();
		CHECK(Near(*cache.Get(context, TransformPivot::Median), glm::vec3(4.0f, 0.0f, 0.0f)));

		context.SetSelection({ a.GetUUID() });
		CHECK(Near(*cache.Get(context, TransformPivot::Median), glm::vec3(0.0f)));
		context.ClearSelection();
		CHECK_FALSE(cache.Get(context, TransformPivot::Median).has_value());
	}

	TEST_CASE("Grid snapping puts a move's end on the grid along the axes it moves along; without it the move is as given")
	{
		CHECK(TransformEdit::SnapOffsetToGrid(0.37f, 0.1f, 0.5f) == doctest::Approx(0.13f));
		CHECK(TransformEdit::SnapOffsetToGrid(0.37f, -0.3f, 0.5f) == doctest::Approx(-0.37f));
		CHECK(TransformEdit::SnapOffsetToGrid(0.37f, 0.0f, 0.5f) == 0.0f);   // Not moved along: stays off the grid
		CHECK(TransformEdit::SnapOffsetToGrid(0.37f, 0.1f, 0.0f) == 0.1f);   // No step: no snapping
		CHECK(Near(TransformEdit::SnapOffsetToGrid(glm::vec3(0.37f, 0.12f, -1.3f), glm::vec3(0.2f, 0.0f, 0.1f), 0.5f), glm::vec3(0.13f, 0.0f, 0.3f)));

		EditorContext context(EditorContextSpecification { false });
		Scene& scene = *context.GetEditScene();
		Entity entity = CreateEntity(scene, "Box", glm::vec3(0.37f, 0.12f, 0.0f));
		context.Select(entity.GetUUID());
		const glm::mat4 start = scene.GetWorldTransform(entity);
		const auto movedBy = [&start](float x) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, 0.0f, 0.0f)) * start; };

		std::optional<TransformDrag> drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		drag->SetGridStep(0.5f);
		REQUIRE(drag->Update(context, movedBy(0.1f)));
		CHECK(entity.GetComponent<TransformComponent>().Translation.x == doctest::Approx(0.5f));
		CHECK(entity.GetComponent<TransformComponent>().Translation.y == 0.12f);
		CHECK(Near(drag->GetLastDelta().Translation, glm::vec3(0.13f, 0.0f, 0.0f)));
		REQUIRE(drag->Update(context, movedBy(0.7f)));
		CHECK(entity.GetComponent<TransformComponent>().Translation.x == doctest::Approx(1.0f));
		CHECK(entity.GetComponent<TransformComponent>().Translation.y == 0.12f);
		drag->End(context);
		CHECK(context.GetUndoStack().GetHistory() == std::vector<std::string> { "Move Entity" });
		REQUIRE(context.Undo());

		// Increments are ImGuizmo's (or the modal transform's): the drag moves by what it is given.
		drag = TransformDrag::Begin(context, GizmoOperation::Translate);
		REQUIRE(drag);
		REQUIRE(drag->Update(context, movedBy(0.1f)));
		CHECK(entity.GetComponent<TransformComponent>().Translation.x == doctest::Approx(0.47f));
		drag->End(context);
	}

	TEST_CASE("A snapped drag shows its step: grid moves say so, turns in degrees, scales as a factor")
	{
		ViewportToolSettings settings;
		settings.TranslateSnap = 0.25f;
		settings.RotateSnap = 15.0f;
		settings.ScaleSnap = 0.1f;
		CHECK(settings.GetSnapStepText(GizmoOperation::Translate) == "0.25 m");
		settings.SnapTo = { SnapTarget::Grid };
		CHECK(settings.GetSnapStepText(GizmoOperation::Translate) == "Grid 0.25 m");
		CHECK(settings.GetSnapStepText(GizmoOperation::Rotate) == "15\xc2\xb0");
		CHECK(settings.GetSnapStepText(GizmoOperation::Scale) == "0.1");
		CHECK(settings.GetSnapStepText(GizmoOperation::None).empty());
		CHECK(SnapTargetFromString(SnapTargetToString(SnapTarget::Grid)) == SnapTarget::Grid);
		CHECK(SnapTargetFromString(SnapTargetToString(SnapTarget::Increment)) == SnapTarget::Increment);
		CHECK_FALSE(SnapTargetFromString("grid").has_value());
	}
}
