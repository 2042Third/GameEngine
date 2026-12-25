#pragma once

#include "Strata/Core/Base64.h"
#include "Strata/Core/JsonUtils.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Strata::Tests
{

	// A static figure of five parts as a glTF document, a triangle each, of which every one is larger than the one before (so
	// that a mesh can be told by its bounds): the node "Figure" holds "Torso" (with "Arm.L", which holds "Hand.L", and "Arm.R")
	// and "Foot". Each node is named like its mesh and stands elsewhere. Materials: "Grey" for the arms, else "Main".
	inline nlohmann::json CreatePartsDocument()
	{
		const std::vector<std::string> names = { "Torso", "Arm.L", "Arm.R", "Hand.L", "Foot" };
		std::vector<float> positions;
		nlohmann::json accessors = nlohmann::json::array();
		nlohmann::json meshes = nlohmann::json::array();
		for (size_t part = 0; part < names.size(); part++)
		{
			const float size = static_cast<float>(part + 1);
			positions.insert(positions.end(), { 0.0f, 0.0f, 0.0f, size, 0.0f, 0.0f, 0.0f, size, 0.0f });
			accessors.push_back({ { "bufferView", 0 }, { "byteOffset", part * 36 }, { "componentType", 5126 }, { "count", 3 }, { "type", "VEC3" },
				{ "min", { 0, 0, 0 } }, { "max", { size, size, 0 } } });
			meshes.push_back({ { "name", names[part] }, { "primitives", { { { "attributes", { { "POSITION", part } } }, { "material", part == 1 || part == 2 ? 0 : 1 } } } } });
		}
		const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(positions.data()), positions.size() * sizeof(float));
		nlohmann::json document = {
			{ "asset", { { "version", "2.0" }, { "generator", "FBX2glTF" } } },
			{ "scene", 0 },
			{ "scenes", { { { "nodes", { 0 } } } } },
			{ "nodes", {
				{ { "name", "Figure" }, { "children", { 1, 5 } } },
				{ { "name", "Torso" }, { "mesh", 0 }, { "translation", { 0, 2, 0 } }, { "children", { 2, 4 } } },
				{ { "name", "Arm.L" }, { "mesh", 1 }, { "translation", { 3, 0, 0 } }, { "children", { 3 } } },
				{ { "name", "Hand.L" }, { "mesh", 3 }, { "translation", { 0, -1, 0.5 } } },
				{ { "name", "Arm.R" }, { "mesh", 2 }, { "translation", { -3, 0, 0 } } },
				{ { "name", "Foot" }, { "mesh", 4 }, { "translation", { 0, 0, 1 } } } } },
			{ "materials", { { { "name", "Grey" } }, { { "name", "Main" }, { "doubleSided", true } } } },
			{ "bufferViews", { { { "buffer", 0 }, { "byteLength", bytes.size() } } } },
			{ "buffers", { { { "byteLength", bytes.size() }, { "uri", "data:application/octet-stream;base64," + Base64::Encode(bytes) } } } } };
		document["accessors"] = std::move(accessors);
		document["meshes"] = std::move(meshes);
		return document;
	}

	// The document with one of its lists ("nodes", "meshes", "materials", "images", "animations") in another order: entry i is the
	// old entry order[i], and what names entries by index follows. The same model, as another exporter writes it.
	inline nlohmann::json ReorderList(nlohmann::json document, const std::string& list, const std::vector<size_t>& order)
	{
		nlohmann::json entries = nlohmann::json::array();
		for (const size_t index : order)
			entries.push_back(document[list].at(index));
		document[list] = std::move(entries);
		const auto turn = [&order](nlohmann::json& index)
		{
			index = static_cast<size_t>(std::distance(order.begin(), std::find(order.begin(), order.end(), index.get<size_t>())));
		};
		const auto each = [](nlohmann::json& owner, const char* key, const auto& visit)
		{
			if (!owner.contains(key))
				return;
			for (nlohmann::json& entry : owner[key])
				visit(entry);
		};
		if (list == "nodes")
		{
			each(document, "nodes", [&](nlohmann::json& node) { each(node, "children", turn); });
			each(document, "scenes", [&](nlohmann::json& scene) { each(scene, "nodes", turn); });
			each(document, "skins", [&](nlohmann::json& skin)
			{
				each(skin, "joints", turn);
				if (skin.contains("skeleton"))
					turn(skin["skeleton"]);
			});
			each(document, "animations", [&](nlohmann::json& animation)
			{
				each(animation, "channels", [&](nlohmann::json& channel) { turn(channel["target"]["node"]); });
			});
		}
		else if (list == "meshes")
		{
			each(document, "nodes", [&](nlohmann::json& node)
			{
				if (node.contains("mesh"))
					turn(node["mesh"]);
			});
		}
		else if (list == "materials")
		{
			each(document, "meshes", [&](nlohmann::json& mesh)
			{
				each(mesh, "primitives", [&](nlohmann::json& primitive)
				{
					if (primitive.contains("material"))
						turn(primitive["material"]);
				});
			});
		}
		else if (list == "images")
		{
			each(document, "textures", [&](nlohmann::json& texture) { turn(texture["source"]); });
		}
		return document;
	}

	// Every list the other way round, with the name Blender's exporter gives as the writer.
	inline nlohmann::json ReverseParts(nlohmann::json document, std::string_view generator = "Khronos glTF Blender I/O v5.3.43")
	{
		for (const char* list : { "nodes", "meshes", "materials", "images", "animations" })
		{
			if (!document.contains(list))
				continue;
			std::vector<size_t> order(document[list].size());
			std::iota(order.rbegin(), order.rend(), size_t(0));
			document = ReorderList(std::move(document), list, order);
		}
		document["asset"]["generator"] = generator;
		return document;
	}

	inline std::vector<uint8_t> ToGltfBytes(const nlohmann::json& document)
	{
		const std::string text = JsonUtils::Dump(document);
		return std::vector<uint8_t>(text.begin(), text.end());
	}

}
