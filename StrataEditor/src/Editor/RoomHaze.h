#pragma once

#include <Strata/Core/UUID.h>
#include <Strata/Scene/Entity.h>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata
{

	class Scene;

	// Closed rooms the outdoor haze or fog still fills: reflection probes from before their Room field (0.10.0), or made by
	// hand, that stand in a closed room with Room off (ReflectionProbeComponent::Room, DeveloperGuide "Rooms"). The Problems
	// panel and the Inspector name them with Keep It Out (lighting.keepHazeOut), so nobody has to look for the field.
	namespace RoomHaze
	{

		// What the scene's weather puts before every surface: the haze of the atmosphere (aerial perspective) of the sky light
		// drawn, and the height fog drawn.
		struct OutdoorAir
		{
			bool Haze = false;
			bool Fog = false;

			bool IsClear() const { return !Haze && !Fog; }
			bool operator==(const OutdoorAir&) const = default;
		};

		OutdoorAir FindOutdoorAir(Scene& scene);

		enum class Enclosure : uint8_t
		{
			Open = 0, // Outdoors, a courtyard, a porch, or no box
			Closed,   // A room: every face of the box has a wall, a floor or a ceiling before most of it
			Loading   // A mesh a ray met is still loading: ask again
		};

		// Whether the box of `probe` is a closed room: from the probe, most of the rays to a grid of points on each face meet
		// something before they leave the box (a window, a doorway or an open door takes a few). At most 54 rays; an open sky
		// ends it after 9. Main thread (SceneRaycast).
		Enclosure JudgeEnclosure(Scene& scene, Entity probe);

		// The active probes of closed rooms with Room off, judged now, in no particular order; none in clear air. `outLoading`
		// says whether a mesh around another one was still loading.
		std::vector<Entity> FindHazyRooms(Scene& scene, bool& outLoading);

		// "Outdoor haze still fills Room Probe", "Outdoor haze and fog still fill 3 rooms: Crypt, Hall, Vault" (empty without rooms).
		std::string Describe(const OutdoorAir& air, const std::vector<std::string>& rooms);

	}

	// Keeps the edited scene's hazy rooms up to date for the editor's UI, a probe a frame after the scene changed, so that a
	// large scene's rays never add up in one frame. Idle, it compares a few numbers.
	class RoomHazeWatch
	{
	public:
		// Once a frame in edit mode, with the scene's world transforms up to date. `editVersion` changes with every edit
		// (UndoStack::GetVersion).
		void Update(Scene& scene, uint64_t editVersion);

		// The probes FindHazyRooms names, as of the last complete look at the scene, in the order the scene holds them.
		const std::vector<UUID>& GetProbes() const { return m_Probes; }
		const RoomHaze::OutdoorAir& GetAir() const { return m_Air; }
		bool Contains(UUID probe) const;
		// Changes whenever the probes or the air do.
		uint64_t GetVersion() const { return m_Version; }
		// Describe with the rooms' names in the scene now.
		std::string Describe(Scene& scene) const;
	private:
		struct SceneKey
		{
			const Scene* Source = nullptr;
			uint64_t EditVersion = 0;
			size_t Meshes = 0; // Cells that stream in bring walls without an edit
			size_t Probes = 0;
			RoomHaze::OutdoorAir Air;

			bool operator==(const SceneKey&) const = default;
		};
	private:
		SceneKey m_Key;
		std::vector<UUID> m_Pending; // Still to be judged for m_Key, the next one last
		std::vector<UUID> m_Loading; // Judged Loading: asked again after a while
		std::vector<UUID> m_Found;
		uint32_t m_FramesToRetry = 0;
		bool m_Looking = false;
		std::vector<UUID> m_Probes;
		RoomHaze::OutdoorAir m_Air;
		uint64_t m_Version = 0;
	};

}
