#pragma once

#include "UI/AnimationGraphEditor.h"

#include <Strata/Animation/AnimationPreview.h>
#include <Strata/Asset/Asset.h>
#include <Strata/Core/UUID.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;

	// The graph editor's preview (Esoterica's live graph preview): while the scene is edited, the selected animator whose
	// controller is the edited graph runs it live through the edited scene's AnimationPreview (Request::Live), with the
	// Parameters panel's preview values (AnimationGraphEditorState::GetPreviewValues). A changed value reaches the running
	// graph without starting it over (AnimationPreview::SetParameters), so transitions and blends answer it as they do in
	// play; an edit of the graph starts it over (the controller is replaced). A fired trigger stays set in the panel until
	// the running graph consumed it. Pause holds the graph, Step advances it by one frame of 60 per second, Restart plays it
	// from its start. The scene never changes. Main thread only.
	class AnimationGraphPreviewLink
	{
	public:
		// The step Step advances a paused graph by.
		static constexpr float c_StepSeconds = 1.0f / 60.0f;

		// Starts, follows or ends the preview for the controller the panels show (each frame the Parameters panel draws).
		void Update(EditorContext& context, AnimationGraphEditorState& state, AssetHandle controller);
		// Ends this link's own request (one an agent made since, animation.preview, stays).
		void Stop(EditorContext& context);
		// The toggle, Pause, Step and Restart, and why there is no preview when there is none.
		void DrawControls(EditorContext& context);

		bool IsEnabled() const { return m_Enabled; }
		void SetEnabled(bool enabled) { m_Enabled = enabled; }
		// The animator previewed now (none: UUID::Null()).
		UUID GetPreviewedEntity() const { return m_Previewed ? m_Previewed->EntityId : UUID::Null(); }
		// Why nothing is previewed, or what failed ("" while it runs).
		const std::string& GetNote() const { return m_Note; }

		// The preview values as the animation preview takes them (Target parameters: a transform target at the vector, in the
		// character's space).
		static std::vector<AnimationPreviewParameter> ToPreviewParameters(const std::vector<AnimationGraphPreviewValue>& values);
	private:
		struct Previewed
		{
			UUID EntityId = UUID::Null();
			AssetHandle Controller = UUID::Null();
			std::weak_ptr<Scene> EditScene;
		};

		// The previewed animator of the edited scene, if this link's live request is still the animator's.
		Entity FindOwnRequest(EditorContext& context) const;
		// Clears the triggers the running graph consumed (they show "Fire" again).
		void ReadConsumedTriggers(EditorContext& context, AnimationGraphEditorState& state, Entity animator);
	private:
		bool m_Enabled = true;
		std::optional<Previewed> m_Previewed;
		// What was sent last, and the versions of the state it was read from (nothing is converted while they stay).
		std::vector<AnimationPreviewParameter> m_Sent;
		uint64_t m_SentPreviewVersion = ~0ull;
		uint64_t m_SentDocumentVersion = ~0ull;
		std::string m_Note;
	};

}
