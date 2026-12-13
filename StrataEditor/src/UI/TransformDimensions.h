#pragma once

#include "Editor/BoxResize.h"

#include <Strata/Core/UUID.h>

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	class EditorContext;
	class Scene;
	struct EditorPanelContext;

	// The Inspector's Dimensions rows under the Transform: each selected entity's size in the world along its own X, Y and Z
	// (what it draws: BoxResize::GetLocalBounds), editable, and per axis the anchor, the face that stays when the size
	// changes (the axis's minimum face, the center, or its maximum face). A typed or dragged size resizes every selected
	// entity to it (entity.resize with individually, the UI's command: one undo step when the edit ends); sizes that differ
	// between the entities show as mixed ("--"). The sizes are measured again only when the selection, a transform, an undo
	// step or an asset's content changed (while playing, at most every c_PlayRemeasureSeconds for moved transforms), and now
	// and then while a mesh they need is still loading. The anchor chips start at the center and cycle to the minimum face,
	// then the maximum face. Main thread only.
	class TransformDimensions
	{
	public:
		// How often sizes that wait for a mesh still loading are measured again, and how often while the game plays the
		// selection's moved transforms are, in seconds.
		static constexpr double c_RemeasureSeconds = 0.25;
		static constexpr double c_PlayRemeasureSeconds = 0.1;

		enum class Anchor : uint8_t
		{
			Min = 0, // The axis's minimum face stays: the size grows toward +
			Center,  // Both faces move, the center stays
			Max      // The maximum face stays: the size grows toward -
		};
		// The side entity.resize moves for an anchor.
		static BoxResize::Side GetMovedSide(Anchor anchor);
		static const char* AnchorToString(Anchor anchor);

		// Draws the two rows (Dimensions and Anchor) into the property table the caller has open (UI::BeginPropertyTable),
		// the Inspector's Transform's. ItemProbe records the field under "Inspector.Dimensions" (its axis labels under
		// ".X" and so on) and the anchors under "Inspector.Dimensions.Anchor.X" and so on.
		void Draw(EditorPanelContext& panelContext);

		Anchor GetAnchor(int axis) const { return m_Anchors[static_cast<size_t>(axis)]; }
		void SetAnchor(int axis, Anchor anchor) { m_Anchors[static_cast<size_t>(axis)] = anchor; }
		// The sizes shown (the first entity's where they differ), which axes are mixed, and why nothing can be resized
		// (empty when the sizes are known), as the last Draw measured them.
		const glm::vec3& GetSizes() const { return m_Sizes; }
		const std::array<bool, 3>& GetMixed() const { return m_Mixed; }
		const std::string& GetProblem() const { return m_Problem; }
		// The one entity selected draws nothing itself, its descendants do: the sizes are theirs, shown read only, and the
		// problem (the field's tooltip) says to resize the parts or scale the group.
		bool IsGroup() const { return m_Group; }
		// How many times the sizes were measured: the cache's tests read it.
		uint64_t GetMeasureCount() const { return m_MeasureCount; }
	private:
		void Refresh(EditorContext& context);
		void Apply(EditorPanelContext& panelContext, int axis, float size);
	private:
		std::array<Anchor, 3> m_Anchors = { Anchor::Center, Anchor::Center, Anchor::Center };

		glm::vec3 m_Sizes { 0.0f };
		std::array<bool, 3> m_Mixed = {};
		std::string m_Problem;
		std::vector<UUID> m_Entities;
		const Scene* m_Scene = nullptr;
		uint64_t m_SelectionVersion = 0;
		uint64_t m_TransformsVersion = 0;
		uint64_t m_UndoVersion = 0;
		uint64_t m_ContentVersion = 0;
		double m_Time = 0.0;
		bool m_Valid = false;
		bool m_Pending = false; // The last measure waited for a mesh still loading
		bool m_Group = false;
		uint64_t m_MeasureCount = 0;
		// The axes a drag of the field changed since it began: resized when it ends.
		std::array<bool, 3> m_Changed = {};
	};

}
