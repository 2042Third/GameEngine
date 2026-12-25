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
	// again (Blender does) may list the same parts in another order: then each part keeps its number by its name, and a list of the
	// names by number goes into the model's .meta, so that every machine numbers them alike.
	//
	// A model whose parts are where their numbers say has no list. What is known of the numbers comes from the .meta's list, else from
	// the last import on this machine.
	class PartNumbers
	{
	public:
		// `last`: what GetDetails returned at the last import (null: nothing is known of it). `firstImport`: there was none. `table`:
		// the .meta's lists (null: none). `generator`: the program that wrote the file ("asset.generator").
		// Without `keep` every part has its place in the file as its number.
		PartNumbers(const nlohmann::json& last, bool firstImport, const nlohmann::json& table, std::string_view generator, bool keep);

		// Numbers the parts of a kind: their names in the file's order, empty for parts without one. A node's name follows what it is
		// ("Mesh Foot.L", "Joint Foot.L"): a joint and the mesh on it are often named alike.
		void Assign(ModelPartKind kind, std::vector<std::string> names);
		uint32_t Get(ModelPartKind kind, size_t index) const { return m_Parts[static_cast<size_t>(kind)].Numbers[index]; }
		// The parts of a kind (their places in the file) in the order of their numbers.
		std::vector<size_t> GetOrder(ModelPartKind kind) const;

		// The lists for the .meta: names by number, of the kinds whose parts are not where their numbers say. Null without any.
		nlohmann::json GetTable() const;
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
	private:
		bool m_Keep = true;
		// The Blender exporter that wrote the file the numbers began with, when that may have been a file already written over another
		// one: an import before the numbers were kept did not note the names. A file from before it starts the numbers over.
		std::string m_Origin;
		std::array<PartList, c_KindCount> m_Last;  // The last import's
		std::array<PartList, c_KindCount> m_Parts; // This import's
	};

}
