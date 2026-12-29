#pragma once

#include "Editor/SceneQuery.h"

#include <Strata/Core/Base.h>
#include <Strata/Core/Timestep.h>
#include <Strata/Core/UUID.h>
#include <Strata/Renderer/RoomList.h>
#include <Strata/Scene/Entity.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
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
			Loading   // Only the meshes still loading decide it: ask again
		};

		// A probe's box and what is drawn around it: what judging it needs, on any thread. Holds meshes: gather and release it on
		// the main thread.
		struct Surroundings
		{
			ReflectionProbeBox Box;
			std::vector<SceneSurface> Surfaces;
		};

		// Null for no probe, or a box without a finite place and size. Main thread.
		std::optional<Surroundings> GatherSurroundings(Scene& scene, Entity probe);

		struct Judgement
		{
			Enclosure Result = Enclosure::Open;
			uint32_t Rays = 0; // Cast to tell: 30 to 54 in a closed room, 5 under an open sky
		};

		// Whether the box is a closed room: from its center, most of the 9 rays to a grid of points on each face meet a drawn
		// surface before they leave the box (a window, a doorway or an open door takes a few). A mesh that is missing, or failed to
		// load, is no wall: nothing says where its surfaces are. Any thread; ends early, Open, once `cancel` is set.
		Judgement JudgeEnclosure(const Surroundings& surroundings, const std::atomic<bool>* cancel = nullptr);
		// Both at once, on the main thread.
		Enclosure JudgeEnclosure(Scene& scene, Entity probe);

		// Looks for the active probes of closed rooms with Room off, over the next frames: a ray through a dense mesh takes
		// milliseconds, so each probe is judged on a background thread, and what stands around one is gathered a frame. Main
		// thread. The scene must not change meanwhile: who polls it compares what they know of it (UndoStack::GetRecordCount and
		// GetPosition).
		class Search
		{
		public:
			// Nothing to look for in clear air.
			explicit Search(Scene& scene);
			~Search();
			Search(const Search&) = delete;
			Search& operator=(const Search&) = delete;

			// Once a frame, with the scene it was made for. True once every probe is judged.
			bool Update(Scene& scene);
			const std::vector<UUID>& GetRooms() const { return m_Rooms; }
			// Whether a mesh around another probe was still loading, so that nobody can say whether it stands in a room.
			bool IsUndecided() const { return m_Undecided; }
		private:
			struct Judging;

			std::vector<UUID> m_Pending; // The next one last
			std::vector<UUID> m_Rooms;
			Scope<Judging> m_Judging;
			bool m_Undecided = false;
		};

		// "Outdoor haze still fills Crypt", "Outdoor haze and fog still fill 3 rooms: Crypt, Hall, Vault"; rooms of one name are only
		// counted ("... fill 4 rooms"). Empty without rooms.
		std::string Describe(const OutdoorAir& air, const std::vector<std::string>& rooms);

	}

	// Keeps the edited scene's closed rooms with Room off up to date for the editor's UI: those the outdoor haze fills, and, in
	// clear air too, those whose bake has no light by place (ProbeBake::IsLitByMiddle). Once the edits rest, a look gathers what
	// stands around one probe a frame and judges it on a background thread, since a ray through a dense mesh takes milliseconds.
	// Idle, it compares a few numbers. Main thread.
	class RoomHazeWatch
	{
	public:
		// How long the scene stays unchanged before it is looked at (a drag changes it every frame), and between looks at meshes that
		// are still loading.
		static constexpr float c_RestSeconds = 0.5f;

		RoomHazeWatch();
		~RoomHazeWatch();
		RoomHazeWatch(const RoomHazeWatch&) = delete;
		RoomHazeWatch& operator=(const RoomHazeWatch&) = delete;

		// Once a frame in edit mode, with the scene's world transforms up to date. `editVersion` changes with every edit
		// (UndoStack::GetVersion).
		void Update(const Ref<Scene>& scene, uint64_t editVersion, Timestep timestep);

		// The probes FindHazyRooms names, as of the last complete look at this scene, less those an edit has settled since (Room
		// turned on, the probe deleted, the air cleared).
		const std::vector<UUID>& GetProbes() const { return m_Probes; }
		const RoomHaze::OutdoorAir& GetAir() const { return m_Key.Air; }
		bool Contains(UUID probe) const;
		// Whether the last look found the probe in a closed room with Room off, whatever the weather. In clear air it looks only at
		// probes whose bake has no light by place, which need Room for one.
		bool IsClosedRoom(UUID probe) const;
		// RoomHaze::Describe for them, with their names now.
		const std::string& GetText() const { return m_Text; }
		// Changes whenever the probes or the text do.
		uint64_t GetVersion() const { return m_Version; }
		// Whether the scene has changed since the last complete look: GetProbes may lack rooms, or name one that was opened.
		bool IsLooking() const { return m_Looking; }
		// How many looks have begun.
		uint64_t GetLookCount() const { return m_LookCount; }
	private:
		struct SceneKey
		{
			uint64_t EditVersion = 0;
			size_t Meshes = 0; // Cells that stream in bring walls without an edit
			size_t Probes = 0;
			RoomHaze::OutdoorAir Air;

			bool operator==(const SceneKey&) const = default;
		};

		// The probe being judged on a background thread, which reads it by address: it lives until its job is done.
		struct Judging;

		void BeginLook(Scene& scene);
		// Takes the finished judgement in. False while it still runs.
		bool FinishJudging();
		void Show(Scene& scene, std::vector<UUID> closed);
	private:
		std::weak_ptr<Scene> m_Scene;
		SceneKey m_Key;
		std::vector<UUID> m_Pending; // Still to be judged in this look, the next one last
		std::vector<UUID> m_Loading; // Judged Loading: asked again after a rest
		std::vector<UUID> m_Found;
		Scope<Judging> m_Judging;
		float m_Rest = 0.0f; // Seconds until the next look begins
		bool m_Looking = false;
		uint64_t m_LookCount = 0;
		std::vector<UUID> m_Closed; // Every one found
		std::vector<UUID> m_Probes; // Those the haze fills: all of them, or none in clear air
		std::string m_Text;
		uint64_t m_Version = 1;
	};

}
