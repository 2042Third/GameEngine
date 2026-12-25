#include <doctest/doctest.h>

#include "Animation/SkinnedGltf.h"
#include "Asset/PartsGltf.h"
#include "TestHelpers.h"
#include "Strata/Asset/AssetManager.h"
#include "Strata/Asset/AssetRegistration.h"
#include "Strata/Asset/EditorAssetManager.h"
#include "Strata/Asset/GltfImporter.h"
#include "Strata/Asset/ImportRecordStore.h"
#include "Strata/Asset/PartNumbers.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/JobSystem.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Reflection/PropertyJson.h"
#include "Strata/Renderer/Mesh.h"

#if ST_WITH_ANIMATION
	#include "Strata/Asset/ModelClipFiles.h"
#endif

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace Strata;

namespace
{

	using Names = std::vector<std::string>;
	using Numbers = std::vector<uint32_t>;

	struct ScopedJobSystem
	{
		ScopedJobSystem()
		{
			JobSystemSpecification specification;
			specification.WorkerThreadCount = 2;
			specification.IOThreadCount = 1;
			JobSystem::Init(specification);
		}

		~ScopedJobSystem()
		{
			JobSystem::Shutdown();
		}
	};

	// A project whose one model is "Model.gltf".
	struct ModelProject
	{
		std::filesystem::path Root;
		std::filesystem::path Source;
		std::filesystem::path Meta;
		Ref<EditorAssetManager> Manager;
		AssetHandle Model = UUID::Null();

		ModelProject(const std::string& name, const nlohmann::json& document)
			: Root(Tests::CreateTemporaryDirectory(name)), Source(Root / "Assets" / "Model.gltf"), Meta(Root / "Assets" / "Model.gltf.meta")
		{
			Write(document);
			Open();
		}

		std::filesystem::path GetCache() const { return Root / ".strata" / "Cache"; }

		void Open(bool watch = false)
		{
			Manager.reset();
			EditorAssetManagerSpecification specification;
			specification.AssetDirectory = Root / "Assets";
			specification.CacheDirectory = GetCache();
			specification.TrashDirectory = Root / ".strata" / "Trash";
			specification.WatchFiles = watch;
			Manager = CreateRef<EditorAssetManager>(specification);
			Manager->Scan();
			Model = Manager->FindAssetByPath("Model.gltf");
			REQUIRE(Model.IsValid());
		}

		void Write(const nlohmann::json& document) const { REQUIRE(FileSystem::WriteBytes(Source, Tests::ToGltfBytes(document))); }

		// The file is replaced, and imported in the background as when the file watcher sees it.
		void Replace(const nlohmann::json& document)
		{
			Write(document);
			Refresh();
		}

		void Refresh(const nlohmann::json& settings = nlohmann::json::object())
		{
			std::string error;
			REQUIRE_MESSAGE(Manager->SetImportSettingsInBackground(Model, settings, &error), error);
			Manager->WaitForImports();
			Settle();
		}

		void Settle() const
		{
			CHECK(Tests::WaitUntil([&]()
			{
				Manager->Update();
				return !Manager->HasPendingImports() && !Manager->HasPendingLoads();
			}, std::chrono::milliseconds(15000)));
		}

		std::string ReadMeta() const { return FileSystem::ReadText(Meta).value(); }
		nlohmann::json GetTable() const { return ReadAssetMeta(Meta).PartNumbers; }

		// Everything by its handle: sub-assets with their names and what they are stored as, and the model's entities with all they
		// hold. Two versions of the file whose parts have the same numbers give the same.
		std::map<std::string, std::string> Describe() const
		{
			std::map<std::string, std::string> parts;
			for (const AssetHandle handle : Manager->GetImportInfo(Model).SubAssets)
			{
				const std::optional<AssetMetadata> metadata = Manager->GetMetadata(handle);
				REQUIRE(metadata);
				const std::optional<std::vector<uint8_t>> stored = FileSystem::ReadBytes(GetCache() / (handle.ToString() + ".bin"));
				REQUIRE(stored);
				parts[handle.ToString()] = fmt::format("{} {} {}", AssetTypeToString(metadata->Type), metadata->Name, std::string(stored->begin(), stored->end()));
			}
			for (const auto& [id, entity] : ReadEntities())
				parts[id] = entity.dump();
			return parts;
		}

		std::map<std::string, nlohmann::json> ReadEntities() const
		{
			const std::optional<std::string> text = FileSystem::ReadText(GetCache() / (Model.ToString() + ".bin"));
			REQUIRE(text);
			const std::optional<nlohmann::json> document = JsonUtils::Parse(*text);
			REQUIRE(document);
			std::map<std::string, nlohmann::json> entities;
			for (const nlohmann::json& entity : (*document)["Model"]["Entities"])
				entities.emplace(entity["ID"].get<std::string>(), entity);
			return entities;
		}

		// The name of the entity of node `number`; empty when there is none.
		std::string GetNodeName(uint32_t number) const
		{
			const std::map<std::string, nlohmann::json> entities = ReadEntities();
			const auto entity = entities.find(DeriveSubAssetHandle(Model, fmt::format("Node/{}", number)).ToString());
			return entity != entities.end() ? entity->second["Components"]["Name"]["Name"].get<std::string>() : std::string();
		}

		std::string GetName(std::string_view key) const
		{
			const std::optional<AssetMetadata> metadata = Manager->GetMetadata(DeriveSubAssetHandle(Model, key));
			return metadata ? metadata->Name : std::string();
		}

		bool HasWarning(std::string_view text) const
		{
			return std::ranges::any_of(Manager->GetImportInfo(Model).Warnings, [text](const std::string& warning) { return warning.find(text) != std::string::npos; });
		}

		// Changes the import record as another version of the importer would have left it; the project is open again afterwards.
		template<typename Function>
		void ChangeRecord(const Function& change)
		{
			Manager.reset();
			{
				ImportRecordStore records(GetCache());
				std::optional<nlohmann::json> record = records.FindRecord(Model);
				REQUIRE(record);
				change(*record);
				records.SetRecord(Model, *record);
			}
			Open();
		}
	};

	nlohmann::json Shuffle(const nlohmann::json& document)
	{
		return Tests::ReorderList(Tests::ReorderList(Tests::ReverseParts(document), "nodes", { 3, 0, 5, 1, 4, 2 }), "meshes", { 1, 4, 0, 2, 3 });
	}

}

TEST_SUITE("Asset.PartNumbers")
{
	TEST_CASE("Parts are numbered by their names, copies in their order, and new ones after all known ones")
	{
		const std::map<uint32_t, std::string> known = { { 0, "Torso" }, { 1, "Leaf" }, { 2, "Leaf" }, { 3, "Leaf" }, { 5, "Head" } };
		const auto find = [&known](const Names& names, bool nodes = false) { return PartNumbers::FindNumbers(names, known, nodes); };
		CHECK(find({ "Head", "Leaf", "Torso", "Leaf", "Leaf" }) == Numbers { 5, 1, 0, 2, 3 });
		// As Blender names them, in any order; the first keeps its name.
		CHECK(find({ "Leaf.002", "Head", "Leaf.001", "Leaf", "Torso" }) == Numbers { 3, 5, 2, 1, 0 });
		CHECK(find({ "Hat", "Torso", "Leaf.001", "Scarf" }) == Numbers { 6, 0, 1, 7 });
		// More copies than there were.
		CHECK(find({ "Leaf.003", "Leaf.002", "Leaf.001", "Leaf" }) == Numbers { 6, 3, 2, 1 });
		CHECK(find({}).empty());
		CHECK(PartNumbers::FindNumbers(Names { "", "" }, { { 0, "" }, { 1, "Torso" }, { 2, "" } }, false) == Numbers { 0, 2 });
		// No copies: too few digits, or a name of nothing else.
		CHECK(find({ "Leaf.01", "Torso.L" }) == Numbers { 6, 7 });
		CHECK(PartNumbers::FindNumbers(Names { "Torso", "Torso" }, {}, false) == Numbers { 0, 1 });
		// Back from Blender's names to the repeated ones.
		CHECK(PartNumbers::FindNumbers(Names { "Leaf", "Head", "Leaf" }, { { 0, "Head" }, { 1, "Leaf.001" }, { 2, "Leaf" } }, false) == Numbers { 2, 0, 1 });

		const std::map<uint32_t, std::string> nodes = { { 0, "Joint Foot.L" }, { 1, "Mesh Foot.L" }, { 2, "Node Arm" }, { 3, "Mesh Arm" } };
		CHECK(PartNumbers::FindNumbers(Names { "Mesh Arm.001", "Mesh Foot.L", "Joint Foot.L", "Node Arm" }, nodes, true) == Numbers { 3, 1, 0, 2 });
		// What a node is counts first, but a node that is something else now is still that node.
		CHECK(PartNumbers::FindNumbers(Names { "Mesh Foot.L", "Node Foot.L" }, nodes, true) == Numbers { 1, 0 });
		CHECK(PartNumbers::FindNumbers(Names { "Node Foot.L", "Mesh Foot.L" }, nodes, false) == Numbers { 4, 1 });
	}

	TEST_CASE("A file by another program or an older Blender exporter is older than one of Blender's")
	{
		constexpr std::string_view origin = "Khronos glTF Blender I/O v4.5.51";
		CHECK(PartNumbers::IsBefore("FBX2glTF", origin));
		CHECK(PartNumbers::IsBefore("", origin));
		CHECK(PartNumbers::IsBefore("Khronos glTF Blender I/O v3.6.27", origin));
		CHECK_FALSE(PartNumbers::IsBefore(origin, origin));
		CHECK_FALSE(PartNumbers::IsBefore("Khronos glTF Blender I/O v5.3.43", origin));
		CHECK_FALSE(PartNumbers::IsBefore("Khronos glTF Blender I/O v4.10.0", origin));
		CHECK(PartNumbers::IsBefore("Khronos glTF Blender I/O v", origin));
	}

	TEST_CASE("A model committed in two orders of its parts keeps every handle, and its first order needs no list")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersOrders", original);
		const std::map<std::string, std::string> before = project.Describe();
		REQUIRE(before.size() == 5 + 2 + 7); // Meshes, materials, entities
		const std::string meta = project.ReadMeta();
		CHECK(project.GetTable().is_null());

		project.Replace(Tests::ReverseParts(original));
		CHECK(project.Describe() == before);
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
		const nlohmann::json table = project.GetTable();
		CHECK(table["Meshes"] == nlohmann::json({ "Torso", "Arm.L", "Arm.R", "Hand.L", "Foot" }));
		CHECK(table["Materials"] == nlohmann::json({ "Grey", "Main" }));
		CHECK(table["Nodes"] == nlohmann::json({ "Node Figure", "Mesh Torso", "Mesh Arm.L", "Mesh Hand.L", "Mesh Arm.R", "Mesh Foot" }));
		CHECK_FALSE(table.contains("Animations"));
		const std::string reordered = project.ReadMeta();

		// Nothing is imported again without a reason, and a third order writes the same list.
		project.Open();
		CHECK(project.Describe() == before);
		project.Replace(Shuffle(original));
		CHECK(project.Describe() == before);
		CHECK(project.ReadMeta() == reordered);

		// Another machine, which has the file and its .meta and never imported it.
		project.Manager.reset();
		REQUIRE(FileSystem::Remove(project.GetCache()));
		project.Open();
		CHECK(project.Describe() == before);
		CHECK(project.ReadMeta() == reordered);

		project.Replace(original);
		CHECK(project.Describe() == before);
		CHECK(project.ReadMeta() == meta);
	}

	TEST_CASE("Parts with the same name keep their handles under the names Blender gives them")
	{
		ScopedJobSystem jobs;
		nlohmann::json original = Tests::CreatePartsDocument();
		for (const size_t part : { 1, 2, 4 })
			original["meshes"][part]["name"] = "Leaf";
		for (const size_t node : { 2, 4, 5 })
			original["nodes"][node]["name"] = "Leaf";
		ModelProject project("PartNumbersRepeated", original);
		// Every mesh by its size (PartsGltf.h) and every entity by its place: names do not tell these parts apart.
		const auto checkParts = [&project]()
		{
			for (uint32_t number = 0; number < 5; number++)
			{
				CAPTURE(number);
				const Ref<Asset> mesh = project.Manager->LoadAssetSync(DeriveSubAssetHandle(project.Model, fmt::format("Mesh/{}", number)));
				REQUIRE(mesh);
				REQUIRE(mesh->GetType() == AssetType::Mesh);
				CHECK(std::static_pointer_cast<Mesh>(mesh)->GetBounds().Max.x == doctest::Approx(static_cast<float>(number + 1)));
			}
			const std::map<std::string, nlohmann::json> entities = project.ReadEntities();
			const auto getX = [&](uint32_t number)
			{
				return entities.at(DeriveSubAssetHandle(project.Model, fmt::format("Node/{}", number)).ToString())["Components"]["Transform"]["Translation"][0].get<float>();
			};
			CHECK(getX(2) == 3.0f);
			CHECK(getX(4) == -3.0f);
			CHECK(getX(5) == 0.0f);
		};
		checkParts();
		const std::map<std::string, std::string> before = project.Describe();

		nlohmann::json exported = original;
		exported["meshes"][2]["name"] = "Leaf.001";
		exported["meshes"][4]["name"] = "Leaf.002";
		exported["nodes"][4]["name"] = "Leaf.001";
		exported["nodes"][5]["name"] = "Leaf.002";
		project.Replace(Shuffle(exported));
		checkParts();
		CHECK(project.GetTable()["Meshes"] == nlohmann::json({ "Torso", "Leaf", "Leaf.001", "Hand.L", "Leaf.002" }));
		project.Replace(original);
		CHECK(project.Describe() == before);
		CHECK(project.GetTable().is_null());
	}

	TEST_CASE("A part renamed where it is stays that part")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersChanges", original);
		nlohmann::json renamed = original;
		renamed["nodes"][3]["name"] = "Glove";
		renamed["meshes"][3]["name"] = "Glove";
		project.Replace(renamed);
		CHECK(project.GetNodeName(3) == "Glove");
		CHECK(project.GetTable().is_null());
		project.Replace(Tests::ReverseParts(renamed)); // Known by the new name from then on
		CHECK(project.GetNodeName(3) == "Glove");
		CHECK(project.GetName("Mesh/3") == "Glove");
	}

	TEST_CASE("A part that goes leaves the others their numbers, and a new one gets a new number")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersAdded", original);
		// Without the left arm and its hand: the right arm and the foot stay what they were.
		nlohmann::json fewer = original;
		fewer["nodes"] = { original["nodes"][0], original["nodes"][1], original["nodes"][4], original["nodes"][5] };
		fewer["nodes"][0]["children"] = { 1, 3 };
		fewer["nodes"][1]["children"] = { 2 };
		project.Replace(fewer);
		CHECK(project.GetNodeName(2).empty());
		CHECK(project.GetNodeName(4) == "Arm.R");
		CHECK(project.GetNodeName(5) == "Foot");

		// The hat takes the arm's place in the file, not its number.
		nlohmann::json more = fewer;
		const nlohmann::json hat = { { "name", "Hat" }, { "mesh", 0 } };
		more["nodes"].insert(more["nodes"].begin() + 2, hat);
		more["nodes"][0]["children"] = { 1, 4 };
		more["nodes"][1]["children"] = { 2, 3 };
		project.Replace(more);
		CHECK(project.GetNodeName(2).empty());
		CHECK(project.GetNodeName(6) == "Hat");
		CHECK(project.GetNodeName(4) == "Arm.R");
		CHECK(project.GetNodeName(5) == "Foot");

		// Everything is back, the left arm under its old number.
		project.Replace(original);
		CHECK(project.GetNodeName(2) == "Arm.L");
		CHECK(project.GetTable().is_null());

		// Another model altogether starts with its own order.
		nlohmann::json other = original;
		for (nlohmann::json& mesh : other["meshes"])
			mesh["name"] = "Chair " + mesh["name"].get<std::string>();
		project.Replace(Tests::ReverseParts(other));
		CHECK(project.GetName("Mesh/0") == "Chair Foot");
	}

	TEST_CASE("A damaged file in between, new settings and a .meta that is deleted or cannot be written keep the numbers")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersBetween", original);
		const std::map<std::string, std::string> before = project.Describe();
		REQUIRE(FileSystem::WriteText(project.Source, "half a file"));
		project.Refresh();
		REQUIRE_FALSE(project.Manager->GetImportInfo(project.Model).Error.empty());
		project.Replace(Tests::ReverseParts(original));
		CHECK(project.Describe() == before);
		const nlohmann::json table = project.GetTable();
		REQUIRE(table.is_object());

		project.Refresh({ { "GenerateLODs", false } });
		CHECK(project.GetTable() == table);
		CHECK(ReadAssetMeta(project.Meta).Settings["GenerateLODs"] == false);
		project.Refresh({ { "GenerateLODs", true } });
		CHECK(project.Describe() == before);

		// A merge conflict in the .meta: it is left alone, the parts keep their numbers here, and a warning says so.
		project.Replace(original);
		const std::string conflict = "<<<<<<< ours\n";
		const std::string meta = project.ReadMeta();
		REQUIRE(FileSystem::WriteText(project.Meta, conflict));
		project.Write(Tests::ReverseParts(original));
		REQUIRE(project.Manager->ReimportAsset(project.Model));
		CHECK(project.Describe() == before);
		CHECK(project.ReadMeta() == conflict);
		CHECK(project.HasWarning("could not be written to 'Model.gltf.meta'"));
		REQUIRE(FileSystem::WriteText(project.Meta, meta));
		project.Refresh();
		CHECK(project.GetTable() == table);
		CHECK(project.Describe() == before);
		CHECK(project.Manager->GetImportInfo(project.Model).Warnings.empty());
	}

	TEST_CASE("The watcher imports a model again when its .meta brings other numbers, and restores a deleted .meta with them")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersWatched", original);
		const std::map<std::string, std::string> before = project.Describe();
		const nlohmann::json reversed = Tests::ReverseParts(original);
		const auto waitFor = [&project](const auto& condition)
		{
			return Tests::WaitUntil([&]()
			{
				project.Manager->Update();
				return !project.Manager->HasPendingImports() && condition();
			}, std::chrono::milliseconds(15000));
		};

		project.Open(true);
		project.Write(reversed);
		CHECK(waitFor([&project]() { return project.GetTable().is_object(); }));
		CHECK(project.Describe() == before);
		const std::string meta = project.ReadMeta();

		REQUIRE(FileSystem::Remove(project.Meta));
		CHECK(waitFor([&project]() { return FileSystem::Exists(project.Meta); }));
		CHECK(project.ReadMeta() == meta);

		// Someone else numbered the parts the other way round, and version control brings the .meta.
		nlohmann::json table = project.GetTable();
		std::reverse(table["Meshes"].begin(), table["Meshes"].end());
		REQUIRE(WriteAssetMetaPartNumbers(project.Meta, table));
		CHECK(waitFor([&project]() { return project.GetName("Mesh/0") == "Foot"; }));
		CHECK(project.GetTable()["Nodes"] == table["Nodes"]);
		CHECK_FALSE(project.GetTable().contains("Meshes")); // It is the order of the file, which needs no list
	}

	TEST_CASE("With Keep Parts in Place off, a model takes the order of its file")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersOff", original);
		project.Replace(Tests::ReverseParts(original));
		REQUIRE(project.GetName("Mesh/0") == "Torso");
		project.Refresh({ { "KeepPartNumbers", false } });
		CHECK(project.GetName("Mesh/0") == "Foot");
		CHECK(project.GetTable().is_null());
		// On again: these are its numbers now.
		project.Refresh({ { "KeepPartNumbers", true } });
		CHECK(project.GetName("Mesh/0") == "Foot");
		project.Replace(original);
		CHECK(project.GetName("Mesh/0") == "Foot");
	}

	TEST_CASE("A model that was exported over before its numbers were kept is whole again when its original file is put back")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersEarlier", original);
		const std::map<std::string, std::string> before = project.Describe();
		const auto forget = [](nlohmann::json& record)
		{
			record["ImporterVersion"] = 19;
			record.erase("Details");
		};

		SUBCASE("The version before left the original")
		{
			project.ChangeRecord(forget);
			CHECK(project.Describe() == before);
			project.Replace(Tests::ReverseParts(original));
			CHECK(project.Describe() == before);
		}
		SUBCASE("It left Blender's file")
		{
			project.Manager.reset();
			project.Write(Tests::ReverseParts(original));
			project.Open(); // The version before had no names to go by: it numbered as the file does
			project.Refresh({ { "KeepPartNumbers", false } });
			project.Refresh({ { "KeepPartNumbers", true } });
			project.ChangeRecord(forget);
			REQUIRE(project.GetName("Mesh/0") == "Foot");
			// Exported once more, in yet another order: its parts stay where they are.
			project.Replace(Shuffle(original));
			CHECK(project.GetName("Mesh/0") == "Foot");
			project.Replace(original);
			CHECK(project.Describe() == before);
			CHECK(project.GetTable().is_null());
		}
	}

	TEST_CASE("Lists of parts that make no sense are ignored")
	{
		ScopedJobSystem jobs;
		const nlohmann::json original = Tests::CreatePartsDocument();
		ModelProject project("PartNumbersGarbage", original);
		const std::map<std::string, std::string> before = project.Describe();
		const nlohmann::json tables[] = { nullptr, 7, "Meshes", nlohmann::json::array({ 1 }), { { "Meshes", 3 } }, { { "Meshes", { 1, nullptr, { { "a", 1 } } } }, { "Nodes", "x" } },
			{ { "Meshes", nlohmann::json::array() }, { "Unknown", { "Torso" } } } };
		for (const nlohmann::json& table : tables)
		{
			CAPTURE(table.dump());
			std::optional<nlohmann::json> meta = JsonUtils::Parse(project.ReadMeta());
			REQUIRE(meta);
			(*meta)["PartNumbers"] = table;
			REQUIRE(FileSystem::WriteText(project.Meta, meta->dump()));
			project.Refresh();
			CHECK(project.Describe() == before);
			CHECK(project.Manager->GetImportInfo(project.Model).Error.empty());
		}
		const nlohmann::json details[] = { 5, { { "Parts", 1 } }, { { "Parts", { { "Meshes", 1 }, { "Nodes", { { "Names", { 1, 2 } } } } } } },
			{ { "Parts", { { "Meshes", { { "Names", { "Torso", "Foot" } }, { "Numbers", { 1, 1 } } } } } } },
			{ { "Parts", { { "Meshes", { { "Names", { "Torso", "Foot" } }, { "Numbers", { 4000000000u, -1 } } } } } } },
			{ { "Parts", { { "Meshes", { { "Names", { "Torso", "Foot" } }, { "Numbers", { 1 } } } } } }, { "Origin", 3 } } };
		for (const nlohmann::json& entry : details)
		{
			CAPTURE(entry.dump());
			project.ChangeRecord([&entry](nlohmann::json& record)
			{
				record["ImporterVersion"] = 19;
				record["Details"] = entry;
				record.erase("PartNumbers");
			});
			CHECK(project.Describe() == before);
		}
	}

#if ST_WITH_ANIMATION
	TEST_CASE("A skinned model in another order keeps its joints, its first clip and its clips' joints, also when only its clips are imported")
	{
		ScopedJobSystem jobs;
		// Two nodes named "Elbow": the second is the joint "Elbow_<number>", which clips find by name.
		nlohmann::json original = Tests::CreateSkinnedArmDocument();
		original["nodes"][4]["name"] = "Elbow";
		ModelProject project("PartNumbersSkinned", original);
		const std::map<std::string, std::string> before = project.Describe();
		REQUIRE(before.size() > 4);
		// Joints of one name are told apart by their order alone, which stays.
		project.Replace(Tests::ReorderList(Tests::ReorderList(original, "nodes", { 3, 1, 4, 0, 2 }), "animations", { 1, 0 }));
		CHECK(project.Describe() == before);
		CHECK(project.GetTable()["Animations"] == nlohmann::json({ "Wave", "Reach" }));

		// A clip beside the model: only the clips are imported, with the same joints.
		ModelClipFile clips;
		ModelClip clip;
		clip.Key = "Wave";
		clip.Name = "Hello";
		clip.Origin = ModelClipOrigin::Model;
		clips.Clips.push_back(clip);
		REQUIRE(FileSystem::WriteBytes(project.Root / "Assets" / "Model.gltf.stkeys", clips.Serialize()));
		project.Refresh();
		CHECK(project.GetName("Animation/Wave") == "Hello");
		CHECK(project.GetTable()["Animations"] == nlohmann::json({ "Wave", "Reach" }));
		REQUIRE(FileSystem::Remove(project.Root / "Assets" / "Model.gltf.stkeys"));
		project.Replace(original);
		CHECK(project.Describe() == before);
		CHECK(project.GetTable().is_null());
	}
#endif
}
