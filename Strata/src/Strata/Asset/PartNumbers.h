#pragma once

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata
{

	// The kinds of parts a model file lists, each numbered on its own.
	enum class ModelPartKind : uint8_t
	{
		Mesh = 0,
		Material,
		Image,
		Node,
		Animation,
		Count
	};

	const char* ModelPartKindToString(ModelPartKind kind); // "Meshes": the key of its list in a .meta and an import record

	// The numbers a model's parts are known by: "Mesh/3" and "Node/3" are what scenes, prefabs and overrides refer to, through the
	// handles derived from them. A part's number is its place in the file it was first imported from. A program that writes the model
	// again (Blender does) may list the same parts in another order: then each part keeps its number by its name.
	//
	// A model whose .meta has no list of its parts is numbered in its file's order, on every machine. So once a later version of the
	// file has other parts, or the same in another order, the names by number go into the .meta, also of parts that are gone: a machine
	// that did not import every version numbers them alike. The list stays from then on, whatever the file's order is.
	class PartNumbers
	{
	public:
		struct Sources
		{
			const nlohmann::json& Last;  // What GetDetails returned at the last import on this machine (null: nothing is known of it)
			bool FirstImport = false;    // There was none
			const nlohmann::json& Table; // The lists in use: the .meta's, or the last import's where the .meta could not take them (null: none)
			// The .meta's lists are others than the last import left there: version control brought them, or took them away.
			bool Pulled = false;
			std::string_view Generator; // The program that wrote the file ("asset.generator")
		};

		// Without `keep` every part has its place in the file as its number.
		PartNumbers(const Sources& sources, bool keep);

		// Numbers the parts of a kind: their names in the file's order, empty for parts without one. A node's name follows what it is
		// ("Mesh Foot.L", "Joint Foot.L"): a joint and the mesh on it are often named alike.
		void Assign(ModelPartKind kind, std::vector<std::string> names);
		uint32_t Get(ModelPartKind kind, size_t index) const { return m_Parts[static_cast<size_t>(kind)].Numbers[index]; }
		// The parts of a kind (their places in the file) in the order of their numbers.
		std::vector<size_t> GetOrder(ModelPartKind kind) const;

		// The lists for the .meta: every kind's names by number. Null when the file's order says it all.
		nlohmann::json GetTable() const;
		// What a person should hear about the numbers: that they started over and known parts are others now. Empty: nothing.
		std::string GetWarning() const;
		// What the next import needs to know.
		nlohmann::json GetDetails() const;

		// The numbers of parts named `names`: those `known` has by the same name, or by the name Blender gives the copies of one
		// ("Leaf.001" for the second of three parts named "Leaf"); the others continue after the known ones.
		static std::vector<uint32_t> FindNumbers(std::span<const std::string> names, const std::map<uint32_t, std::string>& known, bool nodes);
		// Whether a file by `generator` cannot be a later version of one that Blender wrote as `origin`: it is by another program, or by
		// an older Blender exporter.
		static bool IsBefore(std::string_view generator, std::string_view origin);
	private:
		struct PartList
		{
			std::vector<std::string> Names; // In the file's order
			std::vector<uint32_t> Numbers;  // As many
			std::map<uint32_t, std::string> Known; // Names by number, also of parts the file lacks
		};

		static constexpr size_t c_KindCount = static_cast<size_t>(ModelPartKind::Count);
		// Of numbers in a .meta or a record: beyond any file's.
		static constexpr uint32_t c_MaxNumber = 1u << 20;

		static PartList ReadLast(const nlohmann::json& last, ModelPartKind kind);
		static PartList Number(const PartList& last, std::vector<std::string> names, bool nodes);
	private:
		bool m_Keep = true;
		bool m_Listed = false; // The .meta gets the lists
		// Why the numbers start over with this file, which nothing says while they go on; and whether known parts have others for it.
		const char* m_StartOverReason = nullptr;
		bool m_KnownPartsChanged = false;
		// The Blender exporter that wrote the file the numbers began with, when that may have been a file already written over another
		// one: an import before the numbers were kept did not note the names. A file from before it starts the numbers over.
		std::string m_Origin;
		std::array<PartList, c_KindCount> m_Last;  // The last import's: what the numbers go on from
		std::array<PartList, c_KindCount> m_Dropped; // The same of numbers that started over
		std::array<PartList, c_KindCount> m_Parts; // This import's
	};

}
