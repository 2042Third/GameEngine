#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Strata::Tests
{

	// A binary glTF (.glb) of a box `size` metres large around its origin with the given nodes ("nodes" of the document; a
	// node with "mesh": 0 draws the box) and the scene's root nodes.
	inline std::vector<uint8_t> CreateBoxGlb(const glm::vec3& size, const std::string& name, const nlohmann::json& nodes, const nlohmann::json& roots)
	{
		const glm::vec3 half = size * 0.5f;
		std::vector<float> positions;
		std::vector<float> normals;
		for (int corner = 0; corner < 8; corner++)
		{
			const glm::vec3 sign((corner & 1) ? 1.0f : -1.0f, (corner & 2) ? 1.0f : -1.0f, (corner & 4) ? 1.0f : -1.0f);
			const glm::vec3 position = sign * half;
			const glm::vec3 normal = glm::normalize(sign);
			positions.insert(positions.end(), { position.x, position.y, position.z });
			normals.insert(normals.end(), { normal.x, normal.y, normal.z });
		}
		// Two counter-clockwise triangles per face, seen from outside.
		const std::vector<uint16_t> indices = { 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5 };

		std::vector<uint8_t> binary;
		const auto append = [&binary](const void* data, size_t size)
		{
			const auto* bytes = static_cast<const uint8_t*>(data);
			binary.insert(binary.end(), bytes, bytes + size);
		};
		append(positions.data(), positions.size() * sizeof(float));
		append(normals.data(), normals.size() * sizeof(float));
		append(indices.data(), indices.size() * sizeof(uint16_t));
		while (binary.size() % 4 != 0)
			binary.push_back(0);
		const size_t vectorBytes = positions.size() * sizeof(float);

		const nlohmann::json document = {
			{ "asset", { { "version", "2.0" }, { "generator", "Khronos glTF Blender I/O" } } },
			{ "scene", 0 },
			{ "scenes", nlohmann::json::array({ { { "nodes", roots } } }) },
			{ "nodes", nodes },
			{ "meshes", nlohmann::json::array({ { { "name", name }, { "primitives", nlohmann::json::array({ { { "attributes", { { "POSITION", 0 }, { "NORMAL", 1 } } },
				{ "indices", 2 } } }) } } }) },
			{ "buffers", nlohmann::json::array({ { { "byteLength", binary.size() } } }) },
			{ "bufferViews", nlohmann::json::array({
				{ { "buffer", 0 }, { "byteOffset", 0 }, { "byteLength", vectorBytes } },
				{ { "buffer", 0 }, { "byteOffset", vectorBytes }, { "byteLength", vectorBytes } },
				{ { "buffer", 0 }, { "byteOffset", vectorBytes * 2 }, { "byteLength", indices.size() * sizeof(uint16_t) } } }) },
			{ "accessors", nlohmann::json::array({
				{ { "bufferView", 0 }, { "componentType", 5126 }, { "count", 8 }, { "type", "VEC3" }, { "min", { -half.x, -half.y, -half.z } },
					{ "max", { half.x, half.y, half.z } } },
				{ { "bufferView", 1 }, { "componentType", 5126 }, { "count", 8 }, { "type", "VEC3" } },
				{ { "bufferView", 2 }, { "componentType", 5123 }, { "count", indices.size() }, { "type", "SCALAR" } } }) } };
		std::string json = document.dump();
		while (json.size() % 4 != 0)
			json.push_back(' ');

		std::vector<uint8_t> glb;
		const auto write32 = [&glb](uint32_t value)
		{
			for (int shift = 0; shift < 32; shift += 8)
				glb.push_back(static_cast<uint8_t>(value >> shift));
		};
		write32(0x46546C67); // "glTF"
		write32(2);
		write32(static_cast<uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
		write32(static_cast<uint32_t>(json.size()));
		write32(0x4E4F534A); // "JSON"
		glb.insert(glb.end(), json.begin(), json.end());
		write32(static_cast<uint32_t>(binary.size()));
		write32(0x004E4942); // "BIN"
		glb.insert(glb.end(), binary.begin(), binary.end());
		return glb;
	}

	// A binary glTF (.glb) of a box `size` metres large around its origin, as Blender exports one: +Y up, metres, one mesh
	// with positions, normals and indices, and a node named `name`. Used by the import size and re-export tests.
	inline std::vector<uint8_t> CreateBoxGlb(const glm::vec3& size, const std::string& name = "Box")
	{
		return CreateBoxGlb(size, name, nlohmann::json::array({ { { "name", name }, { "mesh", 0 } } }), nlohmann::json::array({ 0 }));
	}

	// A figure of 1 x 2 x 1 m boxes, as character packs ship one with every weapon it can hold: "Knight" (a box) holds a
	// "Hand" (no mesh) whose "Sword" and "Round_Shield" (boxes) stand 3 m to either side, so that it is 7 m wide with
	// them, 4 m without the sword and 1 m without either.
	inline std::vector<uint8_t> CreateArmedFigureGlb()
	{
		const nlohmann::json nodes = nlohmann::json::array({
			{ { "name", "Knight" }, { "mesh", 0 }, { "children", { 1 } } },
			{ { "name", "Hand" }, { "children", { 2, 3 } } },
			{ { "name", "Sword" }, { "mesh", 0 }, { "translation", { 3.0, 0.0, 0.0 } } },
			{ { "name", "Round_Shield" }, { "mesh", 0 }, { "translation", { -3.0, 0.0, 0.0 } } } });
		return CreateBoxGlb(glm::vec3(1.0f, 2.0f, 1.0f), "Figure", nodes, nlohmann::json::array({ 0 }));
	}

}
