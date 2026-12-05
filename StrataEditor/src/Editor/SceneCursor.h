#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace Strata
{

	// The Scene view's 3D cursor (Blender's): a point and an orientation in the world where the person wants things to go.
	// Shift and a right click put it on the surface under the mouse; Shift+S's menu moves it to the selection, the active
	// entity or the world's origin and moves the selection to it (viewport.setCursor, entity.moveTo). It belongs to the
	// editor's view of a scene, not to the scene's document: hidden until it is placed, each scene keeps its own in the
	// project's EditorViewport.json (EditorViewport::GetCursor), and the pivot can be it (TransformPivot::Cursor).
	struct SceneCursor
	{
		glm::vec3 Position { 0.0f };
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		// Drawn in the Scene view: placed at least once.
		bool Visible = false;

		// {"position": [x, y, z], "rotation": [x, y, z] (Euler angles in degrees, as transforms give them), "visible": bool}.
		nlohmann::json ToJson() const;
		// The cursor `base` with what the object gives of those fields (each optional); nullopt with the reason for a field
		// that is not three finite numbers or a boolean.
		static std::optional<SceneCursor> FromJson(const nlohmann::json& json, const SceneCursor& base, std::string* outError = nullptr);
	};

}
