#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Strata
{

	// A measurement in the Scene view (the Measure tool, viewport.addRuler): a line between two points of the world, drawn
	// with its length, its rise, its run and its slope, for jump gaps, door heights and corridor widths. Rulers belong
	// to the editor's view of a scene, not to the scene's document: each scene keeps its own until they are cleared, in the
	// project's EditorViewport.json (EditorViewport::GetRulers), and the Game view and the game's captures never show them.
	struct ViewportRuler
	{
		// A scene keeps at most this many: a further one replaces the oldest.
		static constexpr size_t c_MaxPerScene = 64;

		glm::vec3 Start { 0.0f };
		glm::vec3 End { 0.0f };

		float GetLength() const { return glm::length(End - Start); }
		// The slope from the horizontal in degrees: 0 for a level ruler, 90 for a vertical one (0 for one of zero length).
		float GetSlopeDegrees() const;
		// "4.00 m": the length as the view shows it.
		std::string GetLengthText() const;
		// "rise 0.00  run 4.00 (x 4.00, z 0.00)  slope 0.0°": the height from Start to End (signed; Strata's Y, the vertical), the
		// horizontal distance and its parts along the world's X and Z (signed), and the slope.
		std::string GetDetailText() const;

		// {"start": [x, y, z], "end": [x, y, z]}.
		nlohmann::json ToJson() const;
		// nullopt with the reason when a field is missing or is not three finite numbers.
		static std::optional<ViewportRuler> FromJson(const nlohmann::json& json, std::string* outError = nullptr);
		// What viewport.getRulers and viewport.addRuler return of a ruler: ToJson with its length, delta ([dx, dy, dz]) and slope.
		nlohmann::json Describe() const;

		bool operator==(const ViewportRuler&) const = default;
	};

	// An array of rulers in ToJson's form, and back (nullopt with the reason for a value that is not one, or more than
	// ViewportRuler::c_MaxPerScene).
	nlohmann::json RulersToJson(const std::vector<ViewportRuler>& rulers);
	std::optional<std::vector<ViewportRuler>> RulersFromJson(const nlohmann::json& json, std::string* outError = nullptr);

}
