#include <doctest/doctest.h>

#include "Editor/BoxModel.h"
#include "Strata/Asset/AssetTypes.h"
#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Asset/GltfImporter.h"
#include "Strata/Core/Base64.h"
#include "Strata/Core/FileSystem.h"
#include "Strata/Core/Hash.h"
#include "Strata/Core/JsonUtils.h"
#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Renderer/Texture.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Prefab.h"
#include "Strata/Scene/Scene.h"
#include "TestHelpers.h"

#if ST_WITH_ANIMATION
	#include "Animation/SkinnedGltf.h"
#endif

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <meshoptimizer.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using namespace Strata;

namespace
{

	template<typename T>
	void Append(std::vector<uint8_t>& buffer, const std::vector<T>& values)
	{
		const auto* bytes = reinterpret_cast<const uint8_t*>(values.data());
		buffer.insert(buffer.end(), bytes, bytes + values.size() * sizeof(T));
	}

	std::string EncodeBase64(const std::vector<uint8_t>& data)
	{
		static constexpr char c_Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		std::string result;
		for (size_t index = 0; index < data.size(); index += 3)
		{
			const uint32_t chunk = (static_cast<uint32_t>(data[index]) << 16) | (index + 1 < data.size() ? data[index + 1] << 8 : 0)
				| (index + 2 < data.size() ? data[index + 2] : 0);
			result += c_Alphabet[(chunk >> 18) & 63];
			result += c_Alphabet[(chunk >> 12) & 63];
			result += index + 1 < data.size() ? c_Alphabet[(chunk >> 6) & 63] : '=';
			result += index + 2 < data.size() ? c_Alphabet[chunk & 63] : '=';
		}
		return result;
	}

	// Geometry shared by every test model: a unit quad facing +Z (indexed list) and the same quad as a strip.
	std::vector<uint8_t> CreateGeometryBuffer()
	{
		std::vector<uint8_t> buffer;
		Append(buffer, std::vector<float> { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 });      // Positions, offset 0
		Append(buffer, std::vector<float> { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 });      // Normals, offset 48
		Append(buffer, std::vector<float> { 0, 1, 1, 1, 1, 0, 0, 0 });                  // UVs, offset 96
		Append(buffer, std::vector<uint16_t> { 0, 1, 2, 0, 2, 3 });                     // List indices, offset 128
		Append(buffer, std::vector<uint16_t> { 0, 1, 3, 2 });                           // Strip indices, offset 140
		return buffer;                                                                   // 148 bytes
	}

	struct ModelOptions
	{
		std::string ImageUri;          // Empty: no image; "embedded": image in the binary buffer (GLB) or data URI
		std::vector<std::string> ExtensionsRequired;
		std::string BufferUri;         // Overrides the buffer URI (.gltf only)
	};

	nlohmann::json CreateDocument(const ModelOptions& options, size_t bufferLength, const std::string& bufferUri, std::optional<size_t> imageView)
	{
		nlohmann::json document = {
			{ "asset", { { "version", "2.0" } } },
			{ "scene", 0 },
			{ "scenes", nlohmann::json::array({ { { "nodes", { 0, 2, 3 } } } }) },
			{ "nodes", nlohmann::json::array({
				{ { "name", "Body" }, { "mesh", 0 }, { "translation", { 1.0, 2.0, 3.0 } }, { "children", { 1 } } },
				{ { "name", "Lamp" }, { "extensions", { { "KHR_lights_punctual", { { "light", 0 } } } } } },
				{ { "name", "Cam" }, { "camera", 0 }, { "rotation", { 0.0, 0.7071068, 0.0, 0.7071068 } } },
				{ { "name", "Strip" }, { "mesh", 1 }, { "matrix", { 2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 5, 0, 0, 1 } } } }) },
			{ "meshes", nlohmann::json::array({
				{ { "name", "Quad" }, { "primitives", nlohmann::json::array({ { { "attributes", { { "POSITION", 0 }, { "NORMAL", 1 }, { "TEXCOORD_0", 2 } } }, { "indices", 3 }, { "material", 0 } } }) } },
				{ { "name", "StripQuad" }, { "primitives", nlohmann::json::array({ { { "attributes", { { "POSITION", 0 } } }, { "indices", 4 }, { "mode", 5 } } }) } } }) },
			{ "materials", nlohmann::json::array({ {
				{ "name", "Painted" },
				{ "pbrMetallicRoughness", { { "baseColorFactor", { 0.5, 0.25, 1.0, 0.75 } }, { "metallicFactor", 0.2 }, { "roughnessFactor", 0.6 } } },
				{ "emissiveFactor", { 1.0, 0.5, 0.0 } },
				{ "alphaMode", "MASK" },
				{ "alphaCutoff", 0.3 },
				{ "doubleSided", true },
				{ "extensions", { { "KHR_materials_emissive_strength", { { "emissiveStrength", 4.0 } } } } } } }) },
			{ "cameras", nlohmann::json::array({ { { "type", "perspective" }, { "perspective", { { "yfov", 0.8 }, { "znear", 0.05 }, { "zfar", 500.0 } } } } }) },
			{ "extensions", { { "KHR_lights_punctual", { { "lights", nlohmann::json::array({ { { "type", "point" }, { "color", { 1.0, 0.5, 0.25 } }, { "intensity", 4.0 } } }) } } } } },
			{ "extensionsUsed", { "KHR_lights_punctual", "KHR_materials_emissive_strength" } },
			{ "buffers", nlohmann::json::array({ { { "byteLength", bufferLength } } }) },
			{ "bufferViews", nlohmann::json::array({
				{ { "buffer", 0 }, { "byteOffset", 0 }, { "byteLength", 48 }, { "target", 34962 } },
				{ { "buffer", 0 }, { "byteOffset", 48 }, { "byteLength", 48 }, { "target", 34962 } },
				{ { "buffer", 0 }, { "byteOffset", 96 }, { "byteLength", 32 }, { "target", 34962 } },
				{ { "buffer", 0 }, { "byteOffset", 128 }, { "byteLength", 12 }, { "target", 34963 } },
				{ { "buffer", 0 }, { "byteOffset", 140 }, { "byteLength", 8 }, { "target", 34963 } } }) },
			{ "accessors", nlohmann::json::array({
				{ { "bufferView", 0 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" }, { "min", { 0, 0, 0 } }, { "max", { 1, 1, 0 } } },
				{ { "bufferView", 1 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" } },
				{ { "bufferView", 2 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC2" } },
				{ { "bufferView", 3 }, { "componentType", 5123 }, { "count", 6 }, { "type", "SCALAR" } },
				{ { "bufferView", 4 }, { "componentType", 5123 }, { "count", 4 }, { "type", "SCALAR" } } }) }
		};
		if (!bufferUri.empty())
			document["buffers"][0]["uri"] = bufferUri;

		if (!options.ImageUri.empty())
		{
			nlohmann::json image = nlohmann::json::object();
			if (imageView)
			{
				image["bufferView"] = *imageView;
				image["mimeType"] = "image/png";
			}
			else
			{
				image["uri"] = options.ImageUri;
			}
			document["images"] = nlohmann::json::array({ image });
			document["samplers"] = nlohmann::json::array({ { { "magFilter", 9728 }, { "wrapS", 33071 }, { "wrapT", 33071 } } });
			document["textures"] = nlohmann::json::array({ { { "source", 0 }, { "sampler", 0 } } });
			document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"] = { { "index", 0 } };
			document["materials"][0]["pbrMetallicRoughness"]["metallicRoughnessTexture"] = { { "index", 0 } };
		}
		if (!options.ExtensionsRequired.empty())
		{
			document["extensionsRequired"] = options.ExtensionsRequired;
			for (const std::string& extension : options.ExtensionsRequired)
				document["extensionsUsed"].push_back(extension);
		}
		return document;
	}

	std::vector<uint8_t> CreateGltf(const ModelOptions& options)
	{
		const std::vector<uint8_t> buffer = CreateGeometryBuffer();
		const std::string bufferUri = options.BufferUri.empty() ? "data:application/octet-stream;base64," + EncodeBase64(buffer) : options.BufferUri;
		ModelOptions resolved = options;
		if (resolved.ImageUri == "embedded")
			resolved.ImageUri = "data:image/png;base64," + EncodeBase64(Tests::CreateSolidPNG(4, 4, 200, 100, 50));
		const std::string text = JsonUtils::Dump(CreateDocument(resolved, buffer.size(), bufferUri, std::nullopt));
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	// A .glb of a JSON document and its binary chunk.
	std::vector<uint8_t> MakeGlb(const nlohmann::json& document, const std::vector<uint8_t>& binary)
	{
		std::string json = JsonUtils::Dump(document);
		while (json.size() % 4 != 0)
			json.push_back(' ');

		std::vector<uint8_t> glb;
		auto writeU32 = [&glb](uint32_t value) { Append(glb, std::vector<uint32_t> { value }); };
		writeU32(0x46546C67); // "glTF"
		writeU32(2);
		writeU32(static_cast<uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
		writeU32(static_cast<uint32_t>(json.size()));
		writeU32(0x4E4F534A); // "JSON"
		glb.insert(glb.end(), json.begin(), json.end());
		writeU32(static_cast<uint32_t>(binary.size()));
		writeU32(0x004E4942); // "BIN"
		glb.insert(glb.end(), binary.begin(), binary.end());
		return glb;
	}

	std::vector<uint8_t> CreateGlb(const ModelOptions& options)
	{
		std::vector<uint8_t> binary = CreateGeometryBuffer();
		std::optional<size_t> imageView;
		nlohmann::json extraView;
		if (!options.ImageUri.empty())
		{
			const std::vector<uint8_t> png = Tests::CreateSolidPNG(4, 4, 200, 100, 50);
			extraView = { { "buffer", 0 }, { "byteOffset", binary.size() }, { "byteLength", png.size() } };
			binary.insert(binary.end(), png.begin(), png.end());
			imageView = 5;
		}
		while (binary.size() % 4 != 0)
			binary.push_back(0);

		nlohmann::json document = CreateDocument(options, binary.size(), {}, imageView);
		if (imageView)
			document["bufferViews"].push_back(extraView);
		return MakeGlb(document, binary);
	}

	// The binary chunk and buffer views of EXT_meshopt_compression data: the compressed bytes in buffer 0, the views over
	// buffer 1 (the fallback, which has no data).
	struct MeshoptViews
	{
		std::vector<uint8_t> Binary;
		nlohmann::json Views = nlohmann::json::array();
		size_t UncompressedSize = 0;

		void Add(const std::vector<uint8_t>& encoded, size_t uncompressedSize, size_t stride, size_t count, const char* mode, const char* filter, bool vertices)
		{
			nlohmann::json compression = { { "buffer", 0 }, { "byteOffset", Binary.size() }, { "byteLength", encoded.size() }, { "byteStride", stride },
				{ "mode", mode }, { "count", count } };
			if (filter)
				compression["filter"] = filter;
			nlohmann::json view = { { "buffer", 1 }, { "byteOffset", UncompressedSize }, { "byteLength", uncompressedSize }, { "target", vertices ? 34962 : 34963 },
				{ "extensions", { { "EXT_meshopt_compression", std::move(compression) } } } };
			if (vertices)
				view["byteStride"] = stride;
			Views.push_back(std::move(view));
			Binary.insert(Binary.end(), encoded.begin(), encoded.end());
			while (Binary.size() % 4 != 0)
				Binary.push_back(0);
			UncompressedSize += (uncompressedSize + 3) / 4 * 4;
		}
	};

	// Vertex data (`count` elements of `stride` bytes) as meshopt_encodeVertexBuffer stores it.
	std::vector<uint8_t> EncodeMeshoptVertices(const void* data, size_t count, size_t stride)
	{
		std::vector<uint8_t> encoded(meshopt_encodeVertexBufferBound(count, stride));
		encoded.resize(meshopt_encodeVertexBuffer(encoded.data(), encoded.size(), data, count, stride));
		return encoded;
	}

	// The quad of CreateGlb compressed the way gltfpack stores models: positions and texture coordinates through the
	// EXPONENTIAL filter, normals as octahedral 8- or 16-bit normalized integers (OCTAHEDRAL filter, KHR_mesh_quantization),
	// the indices in INDICES mode. With `forbiddenFilter`, the normals' view declares the OCTAHEDRAL filter for 12-byte
	// elements, which the extension does not allow.
	std::vector<uint8_t> CreateFilteredMeshoptGlb(uint32_t normalStride, bool forbiddenFilter = false)
	{
		const std::vector<float> positions { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
		const std::vector<float> normals { 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0 }; // x, y, z, w per vertex
		const std::vector<float> texCoords { 0, 1, 1, 1, 1, 0, 0, 0 };
		const std::vector<uint32_t> indices { 0, 1, 2, 0, 2, 3 };
		MeshoptViews views;

		std::vector<uint32_t> filteredPositions(positions.size());
		meshopt_encodeFilterExp(filteredPositions.data(), 4, 12, 16, positions.data(), meshopt_EncodeExpSeparate);
		views.Add(EncodeMeshoptVertices(filteredPositions.data(), 4, 12), 48, 12, 4, "ATTRIBUTES", "EXPONENTIAL", true);

		if (forbiddenFilter)
		{
			const std::vector<float> plain { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
			views.Add(EncodeMeshoptVertices(plain.data(), 4, 12), 48, 12, 4, "ATTRIBUTES", "OCTAHEDRAL", true);
		}
		else
		{
			std::vector<uint8_t> filteredNormals(normalStride * 4);
			meshopt_encodeFilterOct(filteredNormals.data(), 4, normalStride, normalStride == 4 ? 8 : 16, normals.data());
			views.Add(EncodeMeshoptVertices(filteredNormals.data(), 4, normalStride), normalStride * 4, normalStride, 4, "ATTRIBUTES", "OCTAHEDRAL", true);
		}

		std::vector<uint32_t> filteredTexCoords(texCoords.size());
		meshopt_encodeFilterExp(filteredTexCoords.data(), 4, 8, 16, texCoords.data(), meshopt_EncodeExpSeparate);
		views.Add(EncodeMeshoptVertices(filteredTexCoords.data(), 4, 8), 32, 8, 4, "ATTRIBUTES", "EXPONENTIAL", true);

		std::vector<uint8_t> encodedIndices(meshopt_encodeIndexSequenceBound(indices.size(), 4));
		encodedIndices.resize(meshopt_encodeIndexSequence(encodedIndices.data(), encodedIndices.size(), indices.data(), indices.size()));
		views.Add(encodedIndices, 24, 4, 6, "INDICES", nullptr, false);

		const nlohmann::json normalAccessor = forbiddenFilter ? nlohmann::json { { "bufferView", 1 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" } }
			: nlohmann::json { { "bufferView", 1 }, { "componentType", normalStride == 4 ? 5120 : 5122 }, { "normalized", true }, { "count", 4 }, { "type", "VEC3" } };
		const nlohmann::json document = {
			{ "asset", { { "version", "2.0" } } },
			{ "extensionsUsed", { "EXT_meshopt_compression", "KHR_mesh_quantization" } },
			{ "extensionsRequired", { "EXT_meshopt_compression", "KHR_mesh_quantization" } },
			{ "scenes", nlohmann::json::array({ { { "nodes", { 0 } } } }) },
			{ "nodes", nlohmann::json::array({ { { "name", "Body" }, { "mesh", 0 } } }) },
			{ "meshes", nlohmann::json::array({ { { "name", "Quad" }, { "primitives", nlohmann::json::array({ {
				{ "attributes", { { "POSITION", 0 }, { "NORMAL", 1 }, { "TEXCOORD_0", 2 } } }, { "indices", 3 } } }) } } }) },
			{ "buffers", nlohmann::json::array({ { { "byteLength", views.Binary.size() } },
				{ { "byteLength", views.UncompressedSize }, { "extensions", { { "EXT_meshopt_compression", { { "fallback", true } } } } } } }) },
			{ "bufferViews", views.Views },
			{ "accessors", nlohmann::json::array({
				{ { "bufferView", 0 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" }, { "min", { 0, 0, 0 } }, { "max", { 1, 1, 0 } } },
				normalAccessor,
				{ { "bufferView", 2 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC2" } },
				{ { "bufferView", 3 }, { "componentType", 5125 }, { "count", 6 }, { "type", "SCALAR" } } }) }
		};
		return MakeGlb(document, views.Binary);
	}

	// A .glb of one node with the test quad (positions, normals, texture coordinates and list indices, as CreateGlb's first
	// mesh) whose buffer views are compressed with EXT_meshopt_compression by meshoptimizer's encoders into the binary chunk;
	// the views' own buffer is the extension's fallback, without data. `corrupt` damages the compressed positions' header,
	// and an `indexStride` other than 2 or 4 makes the index view one the extension does not allow.
	std::vector<uint8_t> CreateMeshoptGlb(bool corrupt, uint32_t indexStride = 2)
	{
		const std::vector<float> positions { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
		const std::vector<float> normals { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
		const std::vector<float> texCoords { 0, 1, 1, 1, 1, 0, 0, 0 };
		const std::vector<uint32_t> indices { 0, 1, 2, 0, 2, 3 };

		std::vector<uint8_t> binary;
		nlohmann::json views = nlohmann::json::array();
		size_t uncompressedOffset = 0;
		auto addView = [&](const std::vector<uint8_t>& encoded, size_t uncompressedSize, size_t stride, size_t count, const char* mode, bool vertices)
		{
			nlohmann::json view = { { "buffer", 1 }, { "byteOffset", uncompressedOffset }, { "byteLength", uncompressedSize },
				{ "target", vertices ? 34962 : 34963 },
				{ "extensions", { { "EXT_meshopt_compression", { { "buffer", 0 }, { "byteOffset", binary.size() }, { "byteLength", encoded.size() },
					{ "byteStride", stride }, { "mode", mode }, { "count", count } } } } } };
			if (vertices)
				view["byteStride"] = stride;
			views.push_back(std::move(view));
			binary.insert(binary.end(), encoded.begin(), encoded.end());
			while (binary.size() % 4 != 0)
				binary.push_back(0);
			uncompressedOffset += (uncompressedSize + 3) / 4 * 4;
		};
		auto encodeVertices = [](const std::vector<float>& values, size_t stride)
		{
			const size_t count = values.size() * sizeof(float) / stride;
			std::vector<uint8_t> encoded(meshopt_encodeVertexBufferBound(count, stride));
			encoded.resize(meshopt_encodeVertexBuffer(encoded.data(), encoded.size(), values.data(), count, stride));
			return encoded;
		};

		std::vector<uint8_t> encodedPositions = encodeVertices(positions, 12);
		if (corrupt)
			encodedPositions[0] = 0; // No codec version: the decoder refuses it
		addView(encodedPositions, 48, 12, 4, "ATTRIBUTES", true);
		addView(encodeVertices(normals, 12), 48, 12, 4, "ATTRIBUTES", true);
		addView(encodeVertices(texCoords, 8), 32, 8, 4, "ATTRIBUTES", true);
		std::vector<uint8_t> encodedIndices(meshopt_encodeIndexBufferBound(indices.size(), 4));
		encodedIndices.resize(meshopt_encodeIndexBuffer(encodedIndices.data(), encodedIndices.size(), indices.data(), indices.size()));
		addView(encodedIndices, 12, indexStride, 12 / indexStride, "TRIANGLES", false);

		const nlohmann::json document = {
			{ "asset", { { "version", "2.0" } } },
			{ "extensionsUsed", { "EXT_meshopt_compression" } },
			{ "extensionsRequired", { "EXT_meshopt_compression" } },
			{ "scenes", nlohmann::json::array({ { { "nodes", { 0 } } } }) },
			{ "nodes", nlohmann::json::array({ { { "name", "Body" }, { "mesh", 0 } } }) },
			{ "meshes", nlohmann::json::array({ { { "name", "Quad" }, { "primitives", nlohmann::json::array({ {
				{ "attributes", { { "POSITION", 0 }, { "NORMAL", 1 }, { "TEXCOORD_0", 2 } } }, { "indices", 3 } } }) } } }) },
			{ "buffers", nlohmann::json::array({ { { "byteLength", binary.size() } },
				{ { "byteLength", uncompressedOffset }, { "extensions", { { "EXT_meshopt_compression", { { "fallback", true } } } } } } }) },
			{ "bufferViews", views },
			{ "accessors", nlohmann::json::array({
				{ { "bufferView", 0 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" }, { "min", { 0, 0, 0 } }, { "max", { 1, 1, 0 } } },
				{ { "bufferView", 1 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC3" } },
				{ { "bufferView", 2 }, { "componentType", 5126 }, { "count", 4 }, { "type", "VEC2" } },
				{ { "bufferView", 3 }, { "componentType", 5123 }, { "count", 6 }, { "type", "SCALAR" } } }) }
		};
		return MakeGlb(document, binary);
	}

	struct ImportOutput
	{
		bool Success = false;
		std::string Error;
		ImportResult Result;
		AssetHandle Handle = UUID(0xABCDEF12345ull);

		const ImportedSubAsset* Find(std::string_view keyPrefix) const
		{
			for (const ImportedSubAsset& subAsset : Result.SubAssets)
			{
				if (subAsset.Key.rfind(keyPrefix, 0) == 0)
					return &subAsset;
			}
			return nullptr;
		}

		AssetHandle HandleOf(std::string_view keyPrefix) const
		{
			const ImportedSubAsset* subAsset = Find(keyPrefix);
			return subAsset ? DeriveSubAssetHandle(Handle, subAsset->Key) : UUID::Null();
		}
	};

	ImportOutput RunImport(const std::filesystem::path& assetDirectory, const std::string& relativePath, const std::vector<uint8_t>& file, nlohmann::json settings = {})
	{
		const std::filesystem::path path = assetDirectory / FileSystem::FromUTF8(relativePath);
		REQUIRE(FileSystem::WriteBytes(path, file));

		GltfImporter importer;
		nlohmann::json effectiveSettings = importer.GetDefaultSettings(path);
		for (const auto& [key, value] : settings.items())
			effectiveSettings[key] = value;

		ImportOutput output;
		ImportContext context;
		context.Handle = output.Handle;
		context.SourcePath = path;
		context.AssetDirectory = assetDirectory;
		context.Settings = effectiveSettings;
		output.Success = importer.Import(context, output.Result, &output.Error);
		return output;
	}

	Ref<Scene> InstantiateModel(const ImportOutput& output, Entity& outRoot)
	{
		std::string error;
		Ref<Model> model = Model::Deserialize(output.Result.Data, &error);
		REQUIRE_MESSAGE(model, error);
		Ref<Scene> scene = CreateRef<Scene>();
		std::vector<Entity> roots = model->Instantiate(*scene);
		REQUIRE(roots.size() == 1);
		outRoot = roots[0];
		return scene;
	}

	Entity FindChild(Entity parent, const std::string& name)
	{
		for (Entity child : parent.GetChildren())
		{
			if (child.GetName() == name)
				return child;
		}
		return {};
	}

	nlohmann::json ParseDocument(const std::vector<uint8_t>& file)
	{
		std::optional<nlohmann::json> document = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(file.data()), file.size()));
		REQUIRE(document);
		return *document;
	}

	std::vector<uint8_t> ToBytes(const nlohmann::json& document)
	{
		const std::string text = JsonUtils::Dump(document);
		return std::vector<uint8_t>(text.begin(), text.end());
	}

	bool HasWarningContaining(const ImportResult& result, std::string_view text)
	{
		return std::any_of(result.Warnings.begin(), result.Warnings.end(), [text](const std::string& warning) { return warning.find(text) != std::string::npos; });
	}

	// A model with one node and one triangle-list primitive built from the given float streams.
	std::vector<uint8_t> CreatePrimitiveModel(const std::vector<glm::vec3>& positions, const std::vector<glm::vec3>& normals, const std::vector<glm::vec2>& texCoords,
		const std::vector<uint16_t>& indices)
	{
		std::vector<uint8_t> buffer;
		nlohmann::json views = nlohmann::json::array();
		nlohmann::json accessors = nlohmann::json::array();
		nlohmann::json attributes = nlohmann::json::object();
		auto addStream = [&](const void* data, size_t size, size_t count, const char* type, int componentType)
		{
			views.push_back({ { "buffer", 0 }, { "byteOffset", buffer.size() }, { "byteLength", size } });
			const auto* bytes = static_cast<const uint8_t*>(data);
			buffer.insert(buffer.end(), bytes, bytes + size);
			while (buffer.size() % 4 != 0)
				buffer.push_back(0);
			accessors.push_back({ { "bufferView", views.size() - 1 }, { "componentType", componentType }, { "count", count }, { "type", type } });
			return accessors.size() - 1;
		};

		attributes["POSITION"] = addStream(positions.data(), positions.size() * sizeof(glm::vec3), positions.size(), "VEC3", 5126);
		if (!normals.empty())
			attributes["NORMAL"] = addStream(normals.data(), normals.size() * sizeof(glm::vec3), normals.size(), "VEC3", 5126);
		if (!texCoords.empty())
			attributes["TEXCOORD_0"] = addStream(texCoords.data(), texCoords.size() * sizeof(glm::vec2), texCoords.size(), "VEC2", 5126);
		const size_t indexAccessor = addStream(indices.data(), indices.size() * sizeof(uint16_t), indices.size(), "SCALAR", 5123);

		const nlohmann::json document = {
			{ "asset", { { "version", "2.0" } } },
			{ "scenes", nlohmann::json::array({ { { "nodes", { 0 } } } }) },
			{ "nodes", nlohmann::json::array({ { { "mesh", 0 } } }) },
			{ "meshes", nlohmann::json::array({ { { "primitives", nlohmann::json::array({ { { "attributes", attributes }, { "indices", indexAccessor } } }) } } }) },
			{ "buffers", nlohmann::json::array({ { { "byteLength", buffer.size() }, { "uri", "data:application/octet-stream;base64," + EncodeBase64(buffer) } } }) },
			{ "bufferViews", views },
			{ "accessors", accessors }
		};
		return ToBytes(document);
	}

	glm::vec3 FaceNormal(const Mesh& mesh, size_t corner)
	{
		const std::vector<glm::vec3>& positions = mesh.GetPositions();
		const std::vector<uint32_t>& indices = mesh.GetIndices();
		return glm::normalize(glm::cross(positions[indices[corner + 1]] - positions[indices[corner]], positions[indices[corner + 2]] - positions[indices[corner]]));
	}

#if ST_WITH_ANIMATION
	// The bytes of a document's only buffer, taken out of its data URI (the buffer then has none).
	std::vector<uint8_t> TakeEmbeddedBuffer(nlohmann::json& document)
	{
		constexpr std::string_view c_Prefix = "data:application/octet-stream;base64,";
		REQUIRE(document["buffers"].size() == 1);
		const std::string uri = document["buffers"][0]["uri"].get<std::string>();
		REQUIRE(uri.starts_with(c_Prefix));
		std::optional<std::vector<uint8_t>> bytes = Base64::Decode(std::string_view(uri).substr(c_Prefix.size()));
		REQUIRE(bytes);
		document["buffers"][0].erase("uri");
		return std::move(*bytes);
	}

	// The document as a .glb whose every buffer view is compressed with EXT_meshopt_compression (vertex attributes, skin
	// influences, inverse bind matrices and animation keys as ATTRIBUTES of their element's size, the indices as
	// INDICES), its data in the binary chunk and the views over a fallback buffer without data.
	std::vector<uint8_t> CompressWithMeshopt(nlohmann::json document)
	{
		const std::vector<uint8_t> buffer = TakeEmbeddedBuffer(document);
		std::set<size_t> indexViews;
		for (const nlohmann::json& mesh : document["meshes"])
		{
			for (const nlohmann::json& primitive : mesh["primitives"])
			{
				if (primitive.contains("indices"))
					indexViews.insert(document["accessors"][primitive["indices"].get<size_t>()]["bufferView"].get<size_t>());
			}
		}
		std::map<size_t, size_t> elementSizes; // Per view: the size of its accessor's elements
		for (const nlohmann::json& accessor : document["accessors"])
		{
			const int componentType = accessor["componentType"].get<int>();
			const size_t componentSize = componentType == 5120 || componentType == 5121 ? 1 : (componentType == 5122 || componentType == 5123 ? 2 : 4);
			const std::string type = accessor["type"].get<std::string>();
			const size_t components = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : type == "MAT4" ? 16 : 0;
			REQUIRE(components != 0);
			elementSizes[accessor["bufferView"].get<size_t>()] = componentSize * components;
		}

		std::vector<uint8_t> binary;
		for (size_t index = 0; index < document["bufferViews"].size(); index++)
		{
			nlohmann::json& view = document["bufferViews"][index];
			const size_t offset = view["byteOffset"].get<size_t>();
			const size_t length = view["byteLength"].get<size_t>();
			REQUIRE(offset + length <= buffer.size());
			std::vector<uint8_t> encoded;
			nlohmann::json extension;
			if (indexViews.contains(index))
			{
				// Unsigned short indices in INDICES mode, which keeps them as they are: TRIANGLES mode may start a triangle at another
				// of its corners (the same triangle, other bytes; CreateMeshoptGlb's models test that mode).
				std::vector<uint32_t> indices(length / 2);
				for (size_t position = 0; position < indices.size(); position++)
					indices[position] = static_cast<uint32_t>(buffer[offset + position * 2]) | (static_cast<uint32_t>(buffer[offset + position * 2 + 1]) << 8);
				REQUIRE_FALSE(indices.empty());
				const size_t vertexCount = *std::max_element(indices.begin(), indices.end()) + 1;
				encoded.resize(meshopt_encodeIndexSequenceBound(indices.size(), vertexCount));
				encoded.resize(meshopt_encodeIndexSequence(encoded.data(), encoded.size(), indices.data(), indices.size()));
				extension = { { "byteStride", 2 }, { "mode", "INDICES" }, { "count", indices.size() } };
			}
			else
			{
				const size_t stride = elementSizes.at(index);
				REQUIRE(stride % 4 == 0);
				REQUIRE(length % stride == 0);
				const size_t count = length / stride;
				encoded.resize(meshopt_encodeVertexBufferBound(count, stride));
				encoded.resize(meshopt_encodeVertexBuffer(encoded.data(), encoded.size(), buffer.data() + offset, count, stride));
				extension = { { "byteStride", stride }, { "mode", "ATTRIBUTES" }, { "count", count } };
			}
			REQUIRE_FALSE(encoded.empty());
			extension["buffer"] = 0;
			extension["byteOffset"] = binary.size();
			extension["byteLength"] = encoded.size();
			view["buffer"] = 1;
			view["extensions"] = { { "EXT_meshopt_compression", extension } };
			binary.insert(binary.end(), encoded.begin(), encoded.end());
			while (binary.size() % 4 != 0)
				binary.push_back(0);
		}
		document["buffers"] = nlohmann::json::array({ { { "byteLength", binary.size() } },
			{ { "byteLength", buffer.size() }, { "extensions", { { "EXT_meshopt_compression", { { "fallback", true } } } } } } });
		document["extensionsUsed"] = { "EXT_meshopt_compression" };
		document["extensionsRequired"] = { "EXT_meshopt_compression" };
		return MakeGlb(document, binary);
	}
#endif

#if ST_WITH_ANIMATION
	// Two imports made the same assets: the model and every sub-asset, key, type and stored bytes.
	void CheckSameImport(const ImportOutput& expected, const ImportOutput& actual)
	{
		CHECK(actual.Result.Data == expected.Result.Data);
		REQUIRE(actual.Result.SubAssets.size() == expected.Result.SubAssets.size());
		for (size_t index = 0; index < expected.Result.SubAssets.size(); index++)
		{
			const ImportedSubAsset& wanted = expected.Result.SubAssets[index];
			const ImportedSubAsset& found = actual.Result.SubAssets[index];
			CAPTURE(wanted.Key);
			CHECK(found.Key == wanted.Key);
			CHECK(found.Type == wanted.Type);
			CHECK(found.Data == wanted.Data);
		}
	}
#endif

}

TEST_SUITE("Asset.Gltf")
{
	TEST_CASE("glTF models import meshes, materials, textures and the node hierarchy")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfImport");
		const ImportOutput output = RunImport(assets, "Models/Sample.gltf", CreateGltf({ .ImageUri = "embedded" }));
		REQUIRE_MESSAGE(output.Success, output.Error);

		// Meshes
		const ImportedSubAsset* quadData = output.Find("Mesh/0");
		REQUIRE(quadData);
		CHECK(quadData->Name == "Quad");
		Ref<Mesh> quad = Mesh::Deserialize(quadData->Data);
		REQUIRE(quad);
		REQUIRE(quad->GetSubmeshes().size() == 1);
		const Submesh& submesh = quad->GetSubmeshes()[0];
		CHECK(submesh.VertexCount == 4);
		CHECK(submesh.LODs[0].IndexCount == 6);
		CHECK(submesh.Material == output.HandleOf("Material/0"));
		for (const MeshVertexAttributes& attribute : quad->GetAttributes())
		{
			CHECK(attribute.Normal == glm::vec3(0, 0, 1));
			CHECK(glm::length(glm::vec3(attribute.Tangent)) == doctest::Approx(1.0f));
		}

		Ref<Mesh> strip = Mesh::Deserialize(output.Find("Mesh/1")->Data);
		REQUIRE(strip);
		CHECK(strip->GetSubmeshes()[0].Material == BuiltinAssets::DefaultMaterial);
		REQUIRE(strip->GetSubmeshes()[0].LODs[0].IndexCount == 6);
		const std::vector<uint32_t>& indices = strip->GetIndices();
		const std::vector<glm::vec3>& positions = strip->GetPositions();
		for (size_t triangle = 0; triangle < 6; triangle += 3)
		{
			// Strip triangles keep the counter-clockwise winding of the first triangle.
			const glm::vec3 normal = glm::cross(positions[indices[triangle + 1]] - positions[indices[triangle]], positions[indices[triangle + 2]] - positions[indices[triangle]]);
			CHECK(normal.z > 0.0f);
		}
		for (const MeshVertexAttributes& attribute : strip->GetAttributes())
			CHECK(attribute.Normal.z == doctest::Approx(1.0f)); // Generated

		// Material
		const ImportedSubAsset* materialData = output.Find("Material/0");
		REQUIRE(materialData);
		CHECK(materialData->Name == "Painted");
		Ref<Material> material = Material::Deserialize(materialData->Data);
		REQUIRE(material);
		const MaterialProperties& properties = material->GetProperties();
		CHECK(properties.BaseColor == glm::vec4(0.5f, 0.25f, 1.0f, 0.75f));
		CHECK(properties.Metallic == doctest::Approx(0.2f));
		CHECK(properties.Roughness == doctest::Approx(0.6f));
		CHECK(properties.EmissiveColor == glm::vec3(1.0f, 0.5f, 0.0f));
		CHECK(properties.EmissiveIntensity == doctest::Approx(4.0f));
		CHECK(properties.AlphaMode == MaterialAlphaMode::Mask);
		CHECK(properties.AlphaCutoff == doctest::Approx(0.3f));
		CHECK(properties.DoubleSided);

		// The same image is imported once per color space.
		const ImportedSubAsset* colorTexture = output.Find("Texture/0/Color");
		const ImportedSubAsset* dataTexture = output.Find("Texture/0/Data");
		REQUIRE(colorTexture);
		REQUIRE(dataTexture);
		CHECK(properties.BaseColorMap == output.HandleOf("Texture/0/Color"));
		// glTF's packed metallic-roughness map: one texture in both maps, roughness in green and metallic in blue.
		CHECK(properties.RoughnessMap == output.HandleOf("Texture/0/Data"));
		CHECK(properties.MetallicMap == output.HandleOf("Texture/0/Data"));
		CHECK(properties.RoughnessChannel == MaterialChannel::G);
		CHECK(properties.MetallicChannel == MaterialChannel::B);
		Ref<Texture> color = Texture::Deserialize(colorTexture->Data);
		Ref<Texture> data = Texture::Deserialize(dataTexture->Data);
		REQUIRE(color);
		REQUIRE(data);
		CHECK(color->GetSpecification().Format == TextureFormat::BC7SRGB);
		CHECK(data->GetSpecification().Format == TextureFormat::BC7); // Metallic-roughness: linear, channels kept apart
		CHECK(color->GetSpecification().Wrap == TextureWrap::Clamp);
		CHECK(color->GetSpecification().Filter == TextureFilter::Nearest);
		CHECK(color->GetWidth() == 4);

		// Hierarchy
		Entity root;
		Ref<Scene> scene = InstantiateModel(output, root);
		CHECK(root.GetName() == "Sample");
		Entity body = FindChild(root, "Body");
		REQUIRE(body);
		CHECK(body.GetComponent<TransformComponent>().Translation == glm::vec3(1, 2, 3));
		REQUIRE(body.HasComponent<MeshRendererComponent>());
		CHECK(body.GetComponent<MeshRendererComponent>().Mesh == output.HandleOf("Mesh/0"));

		Entity lamp = FindChild(body, "Lamp");
		REQUIRE(lamp);
		REQUIRE(lamp.HasComponent<PointLightComponent>());
		const PointLightComponent& light = lamp.GetComponent<PointLightComponent>();
		CHECK(light.Intensity == doctest::Approx(4.0f));
		CHECK(light.Color == glm::vec3(1.0f, 0.5f, 0.25f));
		CHECK(light.Range == doctest::Approx(20.0f)); // No glTF range: where intensity drops below 1%

		Entity camera = FindChild(root, "Cam");
		REQUIRE(camera);
		REQUIRE(camera.HasComponent<CameraComponent>());
		const CameraComponent& cameraComponent = camera.GetComponent<CameraComponent>();
		CHECK_FALSE(cameraComponent.Primary);
		CHECK(cameraComponent.PerspectiveFOV == doctest::Approx(glm::degrees(0.8f)));
		CHECK(cameraComponent.PerspectiveNear == doctest::Approx(0.05f));
		CHECK(cameraComponent.PerspectiveFar == doctest::Approx(500.0f));
		CHECK(std::abs(glm::dot(camera.GetComponent<TransformComponent>().Rotation, glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0)))) == doctest::Approx(1.0f).epsilon(1e-4));

		Entity stripEntity = FindChild(root, "Strip");
		REQUIRE(stripEntity);
		const TransformComponent& stripTransform = stripEntity.GetComponent<TransformComponent>();
		CHECK(stripTransform.Translation.x == doctest::Approx(5.0f));
		CHECK(stripTransform.Scale.x == doctest::Approx(2.0f));
		CHECK(stripEntity.GetComponent<MeshRendererComponent>().Mesh == output.HandleOf("Mesh/1"));
	}

	TEST_CASE("BaseColorFactorsAreSRGB converts the base color factors from sRGB")
	{
		// Some exporters write sRGB-encoded bytes into the linear factors: the setting decodes them, the alpha unchanged.
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfSRGBFactors");
		const auto baseColor = [&](bool srgb)
		{
			const ImportOutput output = RunImport(assets, "Sample.gltf", CreateGltf({}), { { "BaseColorFactorsAreSRGB", srgb } });
			REQUIRE_MESSAGE(output.Success, output.Error);
			const ImportedSubAsset* materialData = output.Find("Material/0");
			REQUIRE(materialData);
			Ref<Material> material = Material::Deserialize(materialData->Data);
			REQUIRE(material);
			return material->GetProperties().BaseColor;
		};
		const glm::vec4 converted = baseColor(true);
		const auto decode = [](float encoded) { return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f); };
		CHECK(converted.r == doctest::Approx(decode(0.5f)).epsilon(1e-4));
		CHECK(converted.g == doctest::Approx(decode(0.25f)).epsilon(1e-4));
		CHECK(converted.b == doctest::Approx(1.0f));
		CHECK(converted.a == doctest::Approx(0.75f));
		CHECK(converted.r == doctest::Approx(0.2140f).epsilon(1e-3));
		CHECK(baseColor(false) == glm::vec4(0.5f, 0.25f, 1.0f, 0.75f));
	}

	TEST_CASE("Binary glTF files import like text files and imports are deterministic")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfBinary");
		const ImportOutput first = RunImport(assets, "Sample.glb", CreateGlb({ .ImageUri = "embedded" }));
		REQUIRE_MESSAGE(first.Success, first.Error);
		CHECK(first.Find("Mesh/0"));
		CHECK(first.Find("Texture/0/Color"));

		const ImportOutput second = RunImport(assets, "Sample.glb", CreateGlb({ .ImageUri = "embedded" }));
		REQUIRE(second.Success);
		CHECK(second.Result.Data == first.Result.Data);
		REQUIRE(second.Result.SubAssets.size() == first.Result.SubAssets.size());
		for (size_t index = 0; index < first.Result.SubAssets.size(); index++)
		{
			CHECK(second.Result.SubAssets[index].Key == first.Result.SubAssets[index].Key);
			CHECK(second.Result.SubAssets[index].Data == first.Result.SubAssets[index].Data);
		}
	}

	TEST_CASE("glTF import settings control scale, LODs, cameras and lights")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfSettings");
		const ImportOutput output = RunImport(assets, "Sample.gltf", CreateGltf({}),
			{ { "Scale", 0.01 }, { "GenerateLODs", false }, { "ImportCameras", false }, { "ImportLights", false }, { "ImportMaterials", false } });
		REQUIRE_MESSAGE(output.Success, output.Error);
		CHECK_FALSE(output.Find("Material/"));

		Ref<Mesh> quad = Mesh::Deserialize(output.Find("Mesh/0")->Data);
		REQUIRE(quad);
		CHECK(quad->GetSubmeshes()[0].LODs.size() == 1);
		CHECK(quad->GetSubmeshes()[0].Material == BuiltinAssets::DefaultMaterial);

		// The scale is baked into the content: the root keeps scale 1, the quad is a hundredth of its size at Scale 1.
		Entity root;
		Ref<Scene> scene = InstantiateModel(output, root);
		CHECK(root.GetComponent<TransformComponent>().Scale == glm::vec3(1.0f));
		const ImportOutput unscaled = RunImport(assets, "Sample.gltf", CreateGltf({}), { { "GenerateLODs", false } });
		REQUIRE_MESSAGE(unscaled.Success, unscaled.Error);
		Ref<Mesh> unscaledQuad = Mesh::Deserialize(unscaled.Find("Mesh/0")->Data);
		REQUIRE(unscaledQuad);
		for (int axis = 0; axis < 3; axis++)
		{
			CHECK(quad->GetBounds().Min[axis] == doctest::Approx(unscaledQuad->GetBounds().Min[axis] * 0.01f));
			CHECK(quad->GetBounds().Max[axis] == doctest::Approx(unscaledQuad->GetBounds().Max[axis] * 0.01f));
		}
		CHECK_FALSE(FindChild(root, "Cam").HasComponent<CameraComponent>());
		CHECK_FALSE(FindChild(FindChild(root, "Body"), "Lamp").HasComponent<PointLightComponent>());

		const ImportOutput badScale = RunImport(assets, "Sample.gltf", CreateGltf({}), { { "Scale", -2.0 } });
		REQUIRE(badScale.Success);
		CHECK_FALSE(badScale.Result.Warnings.empty());
	}

	TEST_CASE("Models imported before their levels of detail kept their errors are imported again")
	{
		// The editor reuses an import whose record names the importer's current version. Version 8 was published with the
		// import scale alone: its cooked meshes (version 2) have levels without errors, which choose the old way, by halving
		// their screen fraction, and simplified without their normals and texture coordinates.
		CHECK(Mesh::c_CookedVersion == 3);
		CHECK(GltfImporter().GetVersion() >= 9);
	}

	TEST_CASE("glTF texture settings reach the model's textures")
	{
		// A smooth gradient as base color and metallic-roughness: its color is stored in other formats at High and Fast.
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfTextureSettings");
		constexpr uint32_t c_Size = 64;
		std::vector<uint8_t> pixels;
		for (uint32_t y = 0; y < c_Size; y++)
		{
			for (uint32_t x = 0; x < c_Size; x++)
				Tests::AppendPixel(pixels, static_cast<uint8_t>(x * 255 / (c_Size - 1)), static_cast<uint8_t>(y * 255 / (c_Size - 1)),
					static_cast<uint8_t>((x + y) * 255 / (2 * (c_Size - 1))), 255);
		}
		REQUIRE(FileSystem::WriteBytes(assets / "Gradient.png", Tests::EncodePNG(c_Size, c_Size, pixels)));
		const std::vector<uint8_t> model = CreateGltf({ .ImageUri = "Gradient.png" });

		struct CookedTextures
		{
			Ref<Texture> Color;
			Ref<Texture> Data;
		};
		auto cook = [&](const nlohmann::json& settings, ImportOutput& outOutput)
		{
			outOutput = RunImport(assets, "Model.gltf", model, settings);
			REQUIRE_MESSAGE(outOutput.Success, outOutput.Error);
			const ImportedSubAsset* color = outOutput.Find("Texture/0/Color");
			const ImportedSubAsset* data = outOutput.Find("Texture/0/Data");
			REQUIRE(color);
			REQUIRE(data);
			CookedTextures textures { Texture::Deserialize(color->Data), Texture::Deserialize(data->Data) };
			REQUIRE(textures.Color);
			REQUIRE(textures.Data);
			return textures;
		};

		// Defaults: color and metallic-roughness as BC7.
		ImportOutput defaults;
		const CookedTextures high = cook({}, defaults);
		CHECK(high.Color->GetSpecification().Format == TextureFormat::BC7SRGB);
		CHECK(high.Data->GetSpecification().Format == TextureFormat::BC7);

		ImportOutput output;
		const CookedTextures uncompressed = cook({ { "TextureCompression", "Uncompressed" } }, output);
		CHECK(output.Result.Warnings.size() == defaults.Result.Warnings.size());
		CHECK(uncompressed.Color->GetSpecification().Format == TextureFormat::RGBA8SRGB);
		CHECK(uncompressed.Data->GetSpecification().Format == TextureFormat::RGBA8);
		CHECK(std::ranges::equal(uncompressed.Color->GetMipData(0), pixels));

		const CookedTextures fast = cook({ { "TextureQuality", "Fast" } }, output);
		CHECK(output.Result.Warnings.size() == defaults.Result.Warnings.size());
		CHECK(fast.Color->GetSpecification().Format == TextureFormat::BC1SRGB);
		CHECK(fast.Data->GetSpecification().Format == TextureFormat::BC7);
		// Data is searched in full at either quality: Fast's BC7 modes would merge its independent channels (see
		// "Data channels stay apart").
		CHECK(fast.Data->Serialize() == high.Data->Serialize());

		// Unknown values warn once each and keep the defaults.
		const CookedTextures unknownCompression = cook({ { "TextureCompression", "Zip" } }, output);
		CHECK(output.Result.Warnings.size() == defaults.Result.Warnings.size() + 1);
		CHECK(HasWarningContaining(output.Result, "TextureCompression"));
		CHECK(unknownCompression.Color->GetSpecification().Format == TextureFormat::BC7SRGB);
		const CookedTextures unknownQuality = cook({ { "TextureQuality", 3 } }, output);
		CHECK(output.Result.Warnings.size() == defaults.Result.Warnings.size() + 1);
		CHECK(HasWarningContaining(output.Result, "TextureQuality"));
		CHECK(unknownQuality.Color->Serialize() == high.Color->Serialize());
	}

	TEST_CASE("Referenced files must be inside the asset directory")
	{
		const std::filesystem::path root = Tests::CreateTemporaryDirectory("GltfFiles");
		const std::filesystem::path assets = root / "Assets";
		REQUIRE(FileSystem::WriteBytes(assets / "Models" / "Textures" / "Albedo.png", Tests::CreateSolidPNG(2, 2, 10, 20, 30)));
		REQUIRE(FileSystem::WriteBytes(root / "Outside.png", Tests::CreateSolidPNG(2, 2, 10, 20, 30)));
		REQUIRE(FileSystem::WriteBytes(assets / "Models" / "Geometry.bin", CreateGeometryBuffer()));
		REQUIRE(FileSystem::WriteBytes(root / "Outside.bin", CreateGeometryBuffer()));

		// External buffer and image next to the model.
		const ImportOutput external = RunImport(assets, "Models/External.gltf", CreateGltf({ .ImageUri = "Textures/Albedo.png", .BufferUri = "Geometry.bin" }));
		REQUIRE_MESSAGE(external.Success, external.Error);
		CHECK(external.Find("Texture/0/Color"));

		// An image outside the asset directory is skipped with a warning; the model still imports.
		const ImportOutput outsideImage = RunImport(assets, "Models/OutsideImage.gltf", CreateGltf({ .ImageUri = "../../Outside.png" }));
		REQUIRE_MESSAGE(outsideImage.Success, outsideImage.Error);
		CHECK_FALSE(outsideImage.Find("Texture/"));
		CHECK_FALSE(outsideImage.Result.Warnings.empty());

		// A buffer outside the asset directory fails the import.
		const ImportOutput outsideBuffer = RunImport(assets, "Models/OutsideBuffer.gltf", CreateGltf({ .BufferUri = "../../Outside.bin" }));
		CHECK_FALSE(outsideBuffer.Success);
		CHECK(outsideBuffer.Error.find("OutsideBuffer.gltf") != std::string::npos);
	}

	TEST_CASE("Invalid and unsupported glTF files are rejected")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfInvalid");

		const ImportOutput draco = RunImport(assets, "Draco.gltf", CreateGltf({ .ExtensionsRequired = { "KHR_draco_mesh_compression" } }));
		CHECK_FALSE(draco.Success);
		CHECK(draco.Error.find("KHR_draco_mesh_compression") != std::string::npos);

		const std::string notJson = "{ \"asset\": ";
		CHECK_FALSE(RunImport(assets, "Broken.gltf", std::vector<uint8_t>(notJson.begin(), notJson.end())).Success);
		const std::string legacy = "{ \"asset\": { \"version\": \"1.0\" } }";
		CHECK_FALSE(RunImport(assets, "Legacy.gltf", std::vector<uint8_t>(legacy.begin(), legacy.end())).Success);

		const std::vector<uint8_t> glb = CreateGlb({});
		for (size_t length = 0; length < glb.size(); length += 13)
		{
			CAPTURE(length);
			const ImportOutput truncated = RunImport(assets, "Truncated.glb", std::vector<uint8_t>(glb.begin(), glb.begin() + static_cast<std::ptrdiff_t>(length)));
			CHECK_FALSE(truncated.Success);
		}

		// Out-of-range accessors are caught by validation.
		const std::vector<uint8_t> text = CreateGltf({});
		std::optional<nlohmann::json> parsed = JsonUtils::Parse(std::string_view(reinterpret_cast<const char*>(text.data()), text.size()));
		REQUIRE(parsed);
		nlohmann::json document = *parsed;
		document["accessors"][0]["count"] = 1000;
		const std::string tooShort = JsonUtils::Dump(document);
		CHECK_FALSE(RunImport(assets, "TooShort.gltf", std::vector<uint8_t>(tooShort.begin(), tooShort.end())).Success);
	}

	TEST_CASE("External buffers must hold their declared length and are reported as dependencies")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfExternal");
		std::vector<uint8_t> geometry = CreateGeometryBuffer();
		const std::vector<uint8_t> model = CreateGltf({ .ImageUri = "Albedo.png", .BufferUri = "Geometry.bin" });
		REQUIRE(FileSystem::WriteBytes(assets / "Albedo.png", Tests::CreateSolidPNG(2, 2, 10, 20, 30)));

		// Longer than declared: only the declared bytes are used.
		std::vector<uint8_t> padded = geometry;
		padded.resize(padded.size() + 64, 0xCD);
		REQUIRE(FileSystem::WriteBytes(assets / "Geometry.bin", padded));
		const ImportOutput valid = RunImport(assets, "Model.gltf", model);
		REQUIRE_MESSAGE(valid.Success, valid.Error);
		// The buffer, the image, and the clips that could lie beside the model (they would be reported, not imported).
		REQUIRE(valid.Result.Dependencies.size() == 3);
		CHECK(valid.Result.Dependencies[2].Companion == ".stkeys");
		CHECK_FALSE(valid.Result.Dependencies[2].Exists);
		const ImportDependency& buffer = valid.Result.Dependencies[0];
		CHECK(buffer.Path == (assets / "Geometry.bin").lexically_normal());
		CHECK(buffer.Exists);
		CHECK(buffer.Size == padded.size());
		CHECK(buffer.Hash == Hash::FNV1a(std::span<const uint8_t>(padded)));
		CHECK(valid.Result.Dependencies[1].Path == (assets / "Albedo.png").lexically_normal());

		// Shorter than declared: the import fails instead of reading past the data.
		geometry.resize(geometry.size() - 4);
		REQUIRE(FileSystem::WriteBytes(assets / "Geometry.bin", geometry));
		const ImportOutput truncated = RunImport(assets, "Model.gltf", model);
		CHECK_FALSE(truncated.Success);
		CHECK(truncated.Error.find("data too short") != std::string::npos);

		// A missing file is a dependency too: creating it must retry the import.
		REQUIRE(FileSystem::Remove(assets / "Geometry.bin"));
		const ImportOutput missing = RunImport(assets, "Model.gltf", model);
		CHECK_FALSE(missing.Success);
		REQUIRE(missing.Result.Dependencies.size() == 1);
		CHECK_FALSE(missing.Result.Dependencies[0].Exists);

		// A link leading out of the asset directory is not read, and never counts as current (retried).
		REQUIRE(FileSystem::WriteBytes(assets.parent_path() / "OutsideGeometry.bin", CreateGeometryBuffer()));
		std::error_code error;
		std::filesystem::create_symlink(assets.parent_path() / "OutsideGeometry.bin", assets / "Geometry.bin", error);
		if (!error)
		{
			const ImportOutput linked = RunImport(assets, "Model.gltf", model);
			CHECK_FALSE(linked.Success);
			REQUIRE(linked.Result.Dependencies.size() == 1);
			CHECK(linked.Result.Dependencies[0].Exists);
			CHECK(linked.Result.Dependencies[0].Size == ImportDependency::c_Unreadable);
		}
	}

	TEST_CASE("Accessor and buffer view layouts are validated without overflow")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfLayout");
		const nlohmann::json base = ParseDocument(CreateGltf({}));
		auto importModified = [&](const std::function<void(nlohmann::json&)>& modify)
		{
			nlohmann::json document = base;
			modify(document);
			return RunImport(assets, "Layout.gltf", ToBytes(document));
		};

		// Counts whose byte size wraps around 64 bits.
		ImportOutput result = importModified([](nlohmann::json& document) { document["accessors"][0]["count"] = 4611686018427387904ull; });
		CHECK_FALSE(result.Success);
		result = importModified([](nlohmann::json& document) { document["accessors"][0]["byteOffset"] = 4611686018427387904ull; });
		CHECK_FALSE(result.Success);
		result = importModified([](nlohmann::json& document) { document["bufferViews"][0]["byteOffset"] = 4611686018427387904ull; });
		CHECK_FALSE(result.Success);

		// Strides must be multiples of 4 between 4 and 252.
		result = importModified([](nlohmann::json& document) { document["bufferViews"][0]["byteStride"] = 6; });
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("stride") != std::string::npos);
		result = importModified([](nlohmann::json& document) { document["bufferViews"][0]["byteStride"] = 16; });
		CHECK_FALSE(result.Success); // 4 elements at stride 16 need 60 bytes of the 48-byte view

		// Accessors without a buffer view read as zeros: a few bytes of JSON could describe gigabytes of geometry.
		result = importModified([](nlohmann::json& document)
		{
			document["accessors"].push_back({ { "componentType", 5126 }, { "count", 1 << 23 }, { "type", "VEC3" } });
			document["meshes"][1]["primitives"][0]["attributes"]["POSITION"] = document["accessors"].size() - 1;
		});
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("more geometry") != std::string::npos);
		// Unused, they cost nothing and are fine.
		result = importModified([](nlohmann::json& document)
		{
			document["accessors"].push_back({ { "componentType", 5126 }, { "count", 1 << 23 }, { "type", "VEC3" } });
		});
		CHECK_MESSAGE(result.Success, result.Error);
		// Many primitives sharing one accessor expand it once each.
		result = importModified([](nlohmann::json& document)
		{
			document["accessors"].push_back({ { "componentType", 5126 }, { "count", 1 << 18 }, { "type", "VEC3" } });
			const size_t shared = document["accessors"].size() - 1;
			nlohmann::json primitives = nlohmann::json::array();
			for (int primitive = 0; primitive < 32; primitive++)
				primitives.push_back({ { "attributes", { { "POSITION", shared } } } });
			document["meshes"][1]["primitives"] = primitives;
		});
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("more geometry") != std::string::npos);

		// cgltf would read sparse values with the stride of an interleaved base view, past their data.
		result = importModified([](nlohmann::json& document)
		{
			document["bufferViews"].push_back({ { "buffer", 0 }, { "byteOffset", 0 }, { "byteLength", 48 }, { "byteStride", 16 } });
			document["accessors"].push_back({ { "bufferView", document["bufferViews"].size() - 1 }, { "componentType", 5126 }, { "count", 3 }, { "type", "VEC3" },
				{ "sparse", { { "count", 3 }, { "indices", { { "bufferView", 3 }, { "componentType", 5123 } } }, { "values", { { "bufferView", 1 } } } } } });
			document["meshes"][1]["primitives"][0]["attributes"]["POSITION"] = document["accessors"].size() - 1;
		});
		CHECK_FALSE(result.Success);
		CHECK(result.Error.find("interleaved") != std::string::npos);

		// Sparse accessors are bounded like dense ones.
		result = importModified([](nlohmann::json& document)
		{
			document["accessors"][1]["sparse"] = { { "count", 100 }, { "indices", { { "bufferView", 3 }, { "componentType", 5123 } } }, { "values", { { "bufferView", 1 } } } };
		});
		CHECK_FALSE(result.Success);
	}

	TEST_CASE("Node hierarchies are bounded, cycle-free and imported once per node")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfHierarchy");
		const nlohmann::json base = ParseDocument(CreateGltf({}));
		auto createChain = [&](size_t depth)
		{
			nlohmann::json document = base;
			document["scenes"][0]["nodes"] = { 0 };
			document["nodes"] = nlohmann::json::array();
			for (size_t index = 0; index < depth; index++)
			{
				nlohmann::json node = { { "name", "N" + std::to_string(index) } };
				if (index + 1 < depth)
					node["children"] = { index + 1 };
				document["nodes"].push_back(std::move(node));
			}
			return document;
		};

		// Deep files fail cleanly instead of exhausting the stack.
		const ImportOutput deep = RunImport(assets, "Deep.gltf", ToBytes(createChain(5000)));
		CHECK_FALSE(deep.Success);
		CHECK(deep.Error.find("deeper") != std::string::npos);

		const ImportOutput chain = RunImport(assets, "Chain.gltf", ToBytes(createChain(64)));
		REQUIRE_MESSAGE(chain.Success, chain.Error);
		Entity root;
		Ref<Scene> chainScene = InstantiateModel(chain, root);
		Entity node = root;
		for (size_t depth = 0; depth < 64; depth++)
		{
			REQUIRE(node.GetChildren().size() == 1);
			node = node.GetChildren()[0];
			CHECK(node.GetName() == "N" + std::to_string(depth));
		}

		nlohmann::json cyclic = base;
		cyclic["nodes"][1]["children"] = { 0 };
		const ImportOutput cycle = RunImport(assets, "Cycle.gltf", ToBytes(cyclic));
		CHECK_FALSE(cycle.Success);

		// A scene listing a root twice imports it once (cgltf rejects nodes with several parents itself).
		nlohmann::json repeated = base;
		repeated["scenes"][0]["nodes"] = { 0, 2, 3, 0 };
		const ImportOutput duplicates = RunImport(assets, "Repeated.gltf", ToBytes(repeated));
		REQUIRE_MESSAGE(duplicates.Success, duplicates.Error);
		CHECK(HasWarningContaining(duplicates.Result, "more than once"));
		Ref<Scene> scene = InstantiateModel(duplicates, root);
		CHECK(root.GetChildren().size() == 3);
		CHECK(FindChild(FindChild(root, "Body"), "Lamp"));
		CHECK_FALSE(FindChild(root, "Lamp"));
	}

	TEST_CASE("Files with more nodes than a scene holds are rejected")
	{
		// Empty nodes, all at the top level (without a scene every root node is part of the model): with the model's root
		// entity, one more entity than a scene holds.
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfNodeCount");
		std::string document = R"({"asset":{"version":"2.0"},"nodes":[{})";
		document.reserve(document.size() + Scene::c_MaxEntities * 3 + 2);
		for (size_t index = 1; index < Scene::c_MaxEntities; index++)
			document += ",{}";
		document += "]}";
		const ImportOutput output = RunImport(assets, "Crowd.gltf", std::vector<uint8_t>(document.begin(), document.end()));
		CHECK_FALSE(output.Success);
		CHECK(output.Error == "Crowd.gltf: the file has 1048575 nodes; a model holds at most 1048574");
	}

	TEST_CASE("Missing normals become flat normals and tangents follow UV seams")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfShading");

		// A folded quad without normals: both triangles get their own face normal.
		const std::vector<glm::vec3> folded = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 1 }, { 0, 1, 0 } };
		const std::vector<glm::vec2> uvs = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
		const std::vector<uint16_t> quadIndices = { 0, 1, 2, 0, 2, 3 };
		for (bool withTexCoords : { true, false })
		{
			CAPTURE(withTexCoords);
			const ImportOutput output = RunImport(assets, "Folded.gltf", CreatePrimitiveModel(folded, {}, withTexCoords ? uvs : std::vector<glm::vec2>(), quadIndices));
			REQUIRE_MESSAGE(output.Success, output.Error);
			Ref<Mesh> mesh = Mesh::Deserialize(output.Find("Mesh/0")->Data);
			REQUIRE(mesh);
			CHECK(mesh->GetPositions().size() == 6); // The shared edge is split
			const std::vector<uint32_t>& indices = mesh->GetIndices();
			for (size_t corner = 0; corner < mesh->GetSubmeshes()[0].LODs[0].IndexCount; corner++)
			{
				const MeshVertexAttributes& attribute = mesh->GetAttributes()[indices[corner]];
				CHECK(glm::dot(attribute.Normal, FaceNormal(*mesh, corner - corner % 3)) == doctest::Approx(1.0f));
				CHECK(glm::abs(glm::dot(glm::vec3(attribute.Tangent), attribute.Normal)) < 1e-4f);
			}
		}

		// Mirrored UVs: the second triangle's U runs along -X. Vertices on the mirror line need both tangents.
		const std::vector<glm::vec3> flat = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
		const std::vector<glm::vec3> normals(4, glm::vec3(0, 0, 1));
		const std::vector<glm::vec2> mirrored = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 2, 1 } };
		const ImportOutput output = RunImport(assets, "Mirrored.gltf", CreatePrimitiveModel(flat, normals, mirrored, quadIndices));
		REQUIRE_MESSAGE(output.Success, output.Error);
		Ref<Mesh> mesh = Mesh::Deserialize(output.Find("Mesh/0")->Data);
		REQUIRE(mesh);
		const std::vector<uint32_t>& indices = mesh->GetIndices();
		const std::vector<glm::vec3>& positions = mesh->GetPositions();
		for (size_t corner = 0; corner < 6; corner++)
		{
			CAPTURE(corner);
			const MeshVertexAttributes& attribute = mesh->GetAttributes()[indices[corner]];
			// The triangle containing (1, 0) has U along +X; the other one along -X with flipped handedness.
			const size_t first = corner - corner % 3;
			bool hasBottomRight = false;
			for (size_t vertex = first; vertex < first + 3; vertex++)
				hasBottomRight = hasBottomRight || positions[indices[vertex]] == glm::vec3(1, 0, 0);
			CHECK(attribute.Tangent.x == doctest::Approx(hasBottomRight ? 1.0f : -1.0f));
			CHECK(attribute.Tangent.w == doctest::Approx(hasBottomRight ? 1.0f : -1.0f));
		}
	}

	TEST_CASE("Only PNG and JPEG images on TEXCOORD_0 are imported")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfImages");

		// Other decodable formats are not exposed to model files.
		const std::vector<uint8_t> gif = { 'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0, 0, 0, ',', 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 'D', 1, 0, ';' };
		const ImportOutput other = RunImport(assets, "Gif.gltf", CreateGltf({ .ImageUri = "data:image/png;base64," + EncodeBase64(gif) }));
		REQUIRE_MESSAGE(other.Success, other.Error);
		CHECK_FALSE(other.Find("Texture/"));
		CHECK(HasWarningContaining(other.Result, "not PNG or JPEG"));

		// Textures on other coordinate sets are skipped with a warning; the rest of the material imports.
		nlohmann::json document = ParseDocument(CreateGltf({ .ImageUri = "embedded" }));
		document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["texCoord"] = 1;
		const ImportOutput secondSet = RunImport(assets, "TexCoord1.gltf", ToBytes(document));
		REQUIRE_MESSAGE(secondSet.Success, secondSet.Error);
		CHECK_FALSE(secondSet.Find("Texture/0/Color"));
		CHECK(secondSet.Find("Texture/0/Data"));
		CHECK(HasWarningContaining(secondSet.Result, "TEXCOORD_1"));

		// KHR_texture_transform can select the coordinate set instead.
		document = ParseDocument(CreateGltf({ .ImageUri = "embedded" }));
		document["extensionsUsed"].push_back("KHR_texture_transform");
		document["materials"][0]["pbrMetallicRoughness"]["baseColorTexture"]["extensions"] = { { "KHR_texture_transform", { { "texCoord", 2 } } } };
		const ImportOutput transformed = RunImport(assets, "TransformSet.gltf", ToBytes(document));
		REQUIRE_MESSAGE(transformed.Success, transformed.Error);
		CHECK_FALSE(transformed.Find("Texture/0/Color"));
		CHECK(HasWarningContaining(transformed.Result, "TEXCOORD_2"));
	}

	TEST_CASE("Clear coat, transmission, volume, index of refraction and specular import from their extensions")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfMaterialExtensions");
		// The test model's material with one extension's values (its textures name the model's one image).
		auto import = [&](const std::string& file, const std::string& extension, const nlohmann::json& values)
		{
			nlohmann::json document = ParseDocument(CreateGltf({ .ImageUri = "embedded" }));
			document["extensionsUsed"].push_back(extension);
			document["materials"][0]["extensions"][extension] = values;
			ImportOutput output = RunImport(assets, file, ToBytes(document));
			REQUIRE_MESSAGE(output.Success, output.Error);
			CHECK_FALSE(HasWarningContaining(output.Result, "extension " + extension));
			return output;
		};
		auto properties = [](const ImportOutput& output)
		{
			const ImportedSubAsset* material = output.Find("Material/0");
			REQUIRE(material);
			const Ref<Material> loaded = Material::Deserialize(material->Data);
			REQUIRE(loaded);
			return loaded->GetProperties();
		};

		const ImportOutput coated = import("Coated.gltf", "KHR_materials_clearcoat", { { "clearcoatFactor", 0.75 }, { "clearcoatRoughnessFactor", 0.25 },
			{ "clearcoatTexture", { { "index", 0 } } }, { "clearcoatRoughnessTexture", { { "index", 0 } } },
			{ "clearcoatNormalTexture", { { "index", 0 }, { "scale", 0.5 } } } });
		const MaterialProperties coat = properties(coated);
		CHECK(coat.Clearcoat == 0.75f);
		CHECK(coat.ClearcoatRoughness == 0.25f);
		CHECK(coat.ClearcoatMap.IsValid());
		CHECK(coat.ClearcoatMap == coated.HandleOf("Texture/0/Data"));
		CHECK(coat.ClearcoatRoughnessMap == coated.HandleOf("Texture/0/Data"));
		CHECK(coat.ClearcoatNormalMap.IsValid());
		CHECK(coat.ClearcoatNormalMap == coated.HandleOf("Texture/0/NormalMap"));
		CHECK(HasWarningContaining(coated.Result, "clearcoat normal texture scale"));

		const ImportOutput transmissive = import("Transmissive.gltf", "KHR_materials_transmission", { { "transmissionFactor", 0.9 },
			{ "transmissionTexture", { { "index", 0 } } } });
		const MaterialProperties transmission = properties(transmissive);
		CHECK(transmission.Transmission == doctest::Approx(0.9f));
		CHECK(transmission.TransmissionMap.IsValid());
		CHECK(transmission.TransmissionMap == transmissive.HandleOf("Texture/0/Data"));
		CHECK(transmission.Clearcoat == 0.0f);

		const ImportOutput thick = import("Volume.gltf", "KHR_materials_volume", { { "thicknessFactor", 0.4 }, { "attenuationColor", { 0.5, 0.6, 0.7 } },
			{ "attenuationDistance", 2.5 }, { "thicknessTexture", { { "index", 0 } } } });
		const MaterialProperties volume = properties(thick);
		CHECK(volume.Thickness == doctest::Approx(0.4f));
		CHECK(volume.AttenuationColor == glm::vec3(0.5f, 0.6f, 0.7f));
		CHECK(volume.AttenuationDistance == 2.5f);
		CHECK(HasWarningContaining(thick.Result, "thickness texture"));
		// glTF's default distance is infinite: nothing is absorbed.
		CHECK(properties(import("Clear.gltf", "KHR_materials_volume", { { "thicknessFactor", 1.0 } })).AttenuationDistance == 0.0f);

		CHECK(properties(import("Water.gltf", "KHR_materials_ior", { { "ior", 1.33 } })).IOR == doctest::Approx(1.33f));
		const ImportOutput dense = import("Dense.gltf", "KHR_materials_ior", { { "ior", 5.0 } });
		CHECK(properties(dense).IOR == 3.0f);
		CHECK(HasWarningContaining(dense.Result, "index of refraction 5"));
		const ImportOutput zero = import("ZeroIOR.gltf", "KHR_materials_ior", { { "ior", 0.0 } });
		CHECK(properties(zero).IOR == 1.5f);
		CHECK(HasWarningContaining(zero.Result, "index of refraction 0"));

		// KHR_materials_specular: its factor times its color's luminance scale the F0, without a warning for plain values.
		const ImportOutput dull = import("Dull.gltf", "KHR_materials_specular", { { "specularColorFactor", { 0.5, 0.5, 0.5 } } });
		CHECK(properties(dull).Specular == doctest::Approx(0.5f));
		CHECK_FALSE(HasWarningContaining(dull.Result, "KHR_materials_specular"));
		CHECK(properties(import("Default.gltf", "KHR_materials_specular", nlohmann::json::object())).Specular == 1.0f);
		const ImportOutput bright = import("Bright.gltf", "KHR_materials_specular", { { "specularColorFactor", { 2.0, 2.0, 2.0 } } });
		CHECK(properties(bright).Specular == doctest::Approx(2.0f));
		const ImportOutput tinted = import("Tinted.gltf", "KHR_materials_specular", { { "specularFactor", 0.5 },
			{ "specularColorFactor", { 1.0, 0.0, 0.0 } }, { "specularTexture", { { "index", 0 } } } });
		CHECK(properties(tinted).Specular == doctest::Approx(0.5f * 0.2126f));
		CHECK(HasWarningContaining(tinted.Result, "specular color tint"));
		CHECK(HasWarningContaining(tinted.Result, "specular textures"));
		// The factor alone (Blender's Specular IOR Level) comes through without a warning: grazing angles are not named.
		const ImportOutput level = import("Level.gltf", "KHR_materials_specular", { { "specularFactor", 0.25 } });
		CHECK(properties(level).Specular == doctest::Approx(0.25f));
		CHECK_FALSE(HasWarningContaining(level.Result, "KHR_materials_specular"));
		// At most 25; a color map alone is named.
		CHECK(properties(import("Hot.gltf", "KHR_materials_specular", { { "specularColorFactor", { 30.0, 30.0, 30.0 } } })).Specular == 25.0f);
		const ImportOutput colorMap = import("ColorMap.gltf", "KHR_materials_specular", { { "specularColorTexture", { { "index", 0 } } } });
		CHECK(properties(colorMap).Specular == 1.0f);
		CHECK(HasWarningContaining(colorMap.Result, "specular textures"));
		const ImportOutput negative = import("Negative.gltf", "KHR_materials_specular", { { "specularFactor", -1.0 } });
		CHECK(properties(negative).Specular == 1.0f);
		CHECK(HasWarningContaining(negative.Result, "not finite or negative"));

		// Material extensions the importer does not read still warn.
		nlohmann::json document = ParseDocument(CreateGltf({}));
		document["extensionsUsed"].push_back("KHR_materials_sheen");
		const ImportOutput sheen = RunImport(assets, "Sheen.gltf", ToBytes(document));
		REQUIRE_MESSAGE(sheen.Success, sheen.Error);
		CHECK(HasWarningContaining(sheen.Result, "extension KHR_materials_sheen"));
	}

	TEST_CASE("The import scale applies to camera clip planes and light ranges")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfScale");
		nlohmann::json document = ParseDocument(CreateGltf({}));
		document["cameras"].push_back({ { "type", "orthographic" }, { "orthographic", { { "xmag", 4.0 }, { "ymag", 3.0 }, { "znear", 0.5 }, { "zfar", 50.0 } } } });
		document["cameras"].push_back({ { "type", "perspective" }, { "perspective", { { "yfov", 1.0 }, { "znear", 0.25 } } } }); // Infinite
		document["nodes"].push_back({ { "name", "Ortho" }, { "camera", 1 } });
		document["nodes"].push_back({ { "name", "Infinite" }, { "camera", 2 } });
		document["scenes"][0]["nodes"].push_back(4);
		document["scenes"][0]["nodes"].push_back(5);
		document["extensions"]["KHR_lights_punctual"]["lights"][0]["range"] = 7.0;
		document["extensions"]["KHR_lights_punctual"]["lights"].push_back({ { "type", "point" }, { "intensity", 4.0 } }); // No range
		document["nodes"].push_back({ { "name", "Lamp2" }, { "extensions", { { "KHR_lights_punctual", { { "light", 1 } } } } } });
		document["scenes"][0]["nodes"].push_back(6);

		const ImportOutput output = RunImport(assets, "Scaled.gltf", ToBytes(document), { { "Scale", 2.0 } });
		REQUIRE_MESSAGE(output.Success, output.Error);
		Entity root;
		Ref<Scene> scene = InstantiateModel(output, root);

		const Entity perspectiveCamera = FindChild(root, "Cam");
		const CameraComponent& perspective = perspectiveCamera.GetComponent<CameraComponent>();
		CHECK(perspective.PerspectiveNear == doctest::Approx(0.1f));
		CHECK(perspective.PerspectiveFar == doctest::Approx(1000.0f));
		const Entity orthographicCamera = FindChild(root, "Ortho");
		const CameraComponent& orthographic = orthographicCamera.GetComponent<CameraComponent>();
		CHECK(orthographic.Projection == ProjectionType::Orthographic);
		CHECK(orthographic.OrthographicSize == doctest::Approx(12.0f));
		CHECK(orthographic.OrthographicNear == doctest::Approx(1.0f));
		CHECK(orthographic.OrthographicFar == doctest::Approx(100.0f));
		const Entity infiniteCamera = FindChild(root, "Infinite");
		const CameraComponent& infinite = infiniteCamera.GetComponent<CameraComponent>();
		CHECK(infinite.PerspectiveNear == doctest::Approx(0.5f));
		CHECK(infinite.PerspectiveFar >= 500.0f);
		CHECK(std::isfinite(infinite.PerspectiveFar));

		CHECK(FindChild(FindChild(root, "Body"), "Lamp").GetComponent<PointLightComponent>().Range == doctest::Approx(14.0f));
		// A derived range is where the unscaled intensity fades out: world units, not scaled.
		CHECK(FindChild(root, "Lamp2").GetComponent<PointLightComponent>().Range == doctest::Approx(20.0f));

		// Tiny scales keep the far plane beyond the clamped near plane.
		nlohmann::json tiny = ParseDocument(CreateGltf({}));
		tiny["cameras"][0]["perspective"]["znear"] = 0.05;
		tiny["cameras"][0]["perspective"]["zfar"] = 0.08;
		const ImportOutput tinyOutput = RunImport(assets, "Tiny.gltf", ToBytes(tiny), { { "Scale", 0.01 } });
		REQUIRE_MESSAGE(tinyOutput.Success, tinyOutput.Error);
		Ref<Scene> tinyScene = InstantiateModel(tinyOutput, root);
		const Entity tinyCameraEntity = FindChild(root, "Cam");
		const CameraComponent& tinyCamera = tinyCameraEntity.GetComponent<CameraComponent>();
		CHECK(tinyCamera.PerspectiveFar > tinyCamera.PerspectiveNear);
	}

	TEST_CASE("Draco-compressed primitives import their uncompressed fallback")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfDraco");
		nlohmann::json document = ParseDocument(CreateGltf({}));
		document["extensionsUsed"].push_back("KHR_draco_mesh_compression");
		document["meshes"][0]["primitives"][0]["extensions"] = { { "KHR_draco_mesh_compression", { { "bufferView", 2 }, { "attributes", { { "POSITION", 0 } } } } } };

		const ImportOutput fallback = RunImport(assets, "Fallback.gltf", ToBytes(document));
		REQUIRE_MESSAGE(fallback.Success, fallback.Error);
		CHECK(fallback.Find("Mesh/0"));
		CHECK(HasWarningContaining(fallback.Result, "KHR_draco_mesh_compression"));

		// Without fallback data (no buffer view on the positions) the primitive is skipped.
		document["accessors"][0].erase("bufferView");
		const ImportOutput compressedOnly = RunImport(assets, "Compressed.gltf", ToBytes(document));
		REQUIRE_MESSAGE(compressedOnly.Success, compressedOnly.Error);
		CHECK(HasWarningContaining(compressedOnly.Result, "Draco"));
		CHECK(compressedOnly.Find("Mesh/1")); // The other mesh is unaffected
	}

	TEST_CASE("Models compressed with EXT_meshopt_compression import like uncompressed ones")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfMeshopt");
		const ImportOutput plain = RunImport(assets, "Plain.glb", CreateGlb({}));
		REQUIRE_MESSAGE(plain.Success, plain.Error);
		const ImportOutput compressed = RunImport(assets, "Compressed.glb", CreateMeshoptGlb(false));
		REQUIRE_MESSAGE(compressed.Success, compressed.Error);
		CHECK_FALSE(HasWarningContaining(compressed.Result, "EXT_meshopt_compression"));

		// The same geometry as the uncompressed model.
		const ImportedSubAsset* plainMesh = plain.Find("Mesh/0");
		const ImportedSubAsset* compressedMesh = compressed.Find("Mesh/0");
		REQUIRE(plainMesh);
		REQUIRE(compressedMesh);
		std::string error;
		const Ref<Mesh> expected = Mesh::Deserialize(plainMesh->Data, &error);
		const Ref<Mesh> decoded = Mesh::Deserialize(compressedMesh->Data, &error);
		REQUIRE_MESSAGE(expected, error);
		REQUIRE_MESSAGE(decoded, error);
		CHECK(decoded->GetPositions() == expected->GetPositions());
		CHECK(decoded->GetIndices() == expected->GetIndices());
		CHECK(GltfImporter().GetVersion() >= 5);

		// Corrupt compressed data and views the extension does not allow fail with an error, never a crash.
		std::vector<uint8_t> corrupt = CreateMeshoptGlb(true);
		const ImportOutput broken = RunImport(assets, "Corrupt.glb", corrupt);
		CHECK_FALSE(broken.Success);
		CHECK(broken.Error.find("could not be decoded") != std::string::npos);
		const ImportOutput badStride = RunImport(assets, "BadStride.glb", CreateMeshoptGlb(false, 6));
		CHECK_FALSE(badStride.Success);
		CHECK(badStride.Error.find("does not allow") != std::string::npos);
	}

	TEST_CASE("EXT_meshopt_compression's filters and index sequences decode: octahedral normals, exponential positions and UVs")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfMeshoptFilters");
		const ImportOutput plain = RunImport(assets, "Plain.glb", CreateGlb({}));
		REQUIRE_MESSAGE(plain.Success, plain.Error);
		std::string error;
		const Ref<Mesh> expected = Mesh::Deserialize(plain.Find("Mesh/0")->Data, &error);
		REQUIRE_MESSAGE(expected, error);

		// Normals as 8-bit and as 16-bit octahedral vectors (KHR_mesh_quantization's normalized integers).
		for (const uint32_t normalStride : { 4u, 8u })
		{
			CAPTURE(normalStride);
			const ImportOutput compressed = RunImport(assets, fmt::format("Filtered{}.glb", normalStride), CreateFilteredMeshoptGlb(normalStride));
			REQUIRE_MESSAGE(compressed.Success, compressed.Error);
			CHECK_FALSE(HasWarningContaining(compressed.Result, "EXT_meshopt_compression"));
			const ImportedSubAsset* mesh = compressed.Find("Mesh/0");
			REQUIRE(mesh);
			const Ref<Mesh> decoded = Mesh::Deserialize(mesh->Data, &error);
			REQUIRE_MESSAGE(decoded, error);
			// The indices exactly (INDICES mode), positions and UVs within the 16-bit mantissa, normals within the quantization.
			CHECK(decoded->GetIndices() == expected->GetIndices());
			REQUIRE(decoded->GetPositions().size() == expected->GetPositions().size());
			REQUIRE(decoded->GetAttributes().size() == expected->GetAttributes().size());
			for (size_t vertex = 0; vertex < expected->GetPositions().size(); vertex++)
			{
				CAPTURE(vertex);
				CHECK(glm::length(decoded->GetPositions()[vertex] - expected->GetPositions()[vertex]) < 1e-4f);
				CHECK(glm::length(decoded->GetAttributes()[vertex].Normal - expected->GetAttributes()[vertex].Normal) < 0.02f);
				CHECK(glm::length(decoded->GetAttributes()[vertex].TexCoord - expected->GetAttributes()[vertex].TexCoord) < 1e-4f);
			}
		}

		// A filter on elements of a size it does not allow fails with an error.
		const ImportOutput forbidden = RunImport(assets, "ForbiddenFilter.glb", CreateFilteredMeshoptGlb(4, true));
		CHECK_FALSE(forbidden.Success);
		CHECK(forbidden.Error.find("does not allow") != std::string::npos);
	}

#if ST_WITH_ANIMATION
	TEST_CASE("Skinned, animated models import alike from an external buffer and compressed with EXT_meshopt_compression")
	{
		// Each form in a project of its own under the same name: the model's root entity is named after the file.
		const ImportOutput embedded = RunImport(Tests::CreateTemporaryDirectory("GltfSkinEmbedded"), "Arm.gltf", Tests::CreateSkinnedArmGltf());
		REQUIRE_MESSAGE(embedded.Success, embedded.Error);
		CHECK(embedded.Result.Warnings.empty());
		const std::vector<AssetType> types = { AssetType::Skeleton, AssetType::AnimationClip, AssetType::Mesh };
		for (AssetType type : types)
		{
			CAPTURE(AssetTypeToString(type));
			CHECK(std::any_of(embedded.Result.SubAssets.begin(), embedded.Result.SubAssets.end(), [type](const ImportedSubAsset& subAsset) { return subAsset.Type == type; }));
		}

		// The buffer in a file beside the model: named as the file the model reads (an import from outside the project copies
		// it along), read as a dependency, and the skeleton, clips and skinned mesh are the embedded model's.
		nlohmann::json document = Tests::CreateSkinnedArmDocument();
		const std::vector<uint8_t> buffer = TakeEmbeddedBuffer(document);
		document["buffers"][0]["uri"] = "Arm%20Data.bin";
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfSkinExternal");
		REQUIRE(FileSystem::WriteBytes(assets / "Arm Data.bin", buffer));
		const std::vector<uint8_t> model = ToBytes(document);
		GltfImporter importer;
		std::vector<std::string> files;
		std::string error;
		REQUIRE_MESSAGE(importer.FindExternalFiles(model, files, &error), error);
		CHECK(files == std::vector<std::string> { "Arm Data.bin" });
		const ImportOutput external = RunImport(assets, "Arm.gltf", model);
		REQUIRE_MESSAGE(external.Success, external.Error);
		CHECK(external.Result.Warnings.empty());
		// And the clips beside it, which are not there: their appearing imports them.
		REQUIRE(external.Result.Dependencies.size() == 2);
		CHECK(external.Result.Dependencies[0].Path == (assets / "Arm Data.bin").lexically_normal());
		CHECK(external.Result.Dependencies[0].Companion.empty());
		CHECK(external.Result.Dependencies[1].Path == (assets / "Arm.gltf.stkeys").lexically_normal());
		CHECK(external.Result.Dependencies[1].Companion == ".stkeys");
		CHECK_FALSE(external.Result.Dependencies[1].Exists);
		CheckSameImport(embedded, external);

		// Every view compressed, the skin's influences, inverse bind matrices and the animations' keys included: decoded
		// before anything reads them, so the import is the same again, and a compressed file reads nothing besides itself.
		const std::vector<uint8_t> compressed = CompressWithMeshopt(Tests::CreateSkinnedArmDocument());
		files.clear();
		REQUIRE_MESSAGE(importer.FindExternalFiles(compressed, files, &error), error);
		CHECK(files.empty());
		const ImportOutput decoded = RunImport(Tests::CreateTemporaryDirectory("GltfSkinCompressed"), "Arm.glb", compressed);
		REQUIRE_MESSAGE(decoded.Success, decoded.Error);
		CHECK(decoded.Result.Warnings.empty());
		CHECK(std::all_of(decoded.Result.Dependencies.begin(), decoded.Result.Dependencies.end(), [](const ImportDependency& dependency) { return !dependency.Companion.empty(); }));
		CheckSameImport(embedded, decoded);
	}
#endif

	TEST_CASE("Models name the files they read besides themselves")
	{
		GltfImporter importer;
		std::vector<std::string> files;
		std::string error;
		REQUIRE(importer.FindExternalFiles(CreateGltf({ .ImageUri = "../Textures/My%20Albedo.png", .BufferUri = "Quad.bin" }), files, &error));
		CHECK(files == std::vector<std::string> { "Quad.bin", "../Textures/My Albedo.png" });
		files.clear();
		REQUIRE(importer.FindExternalFiles(CreateGlb({ .ImageUri = "embedded" }), files, &error));
		CHECK(files.empty());
		REQUIRE(importer.FindExternalFiles(CreateGltf({ .ImageUri = "embedded" }), files, &error));
		CHECK(files.empty());
		CHECK_FALSE(importer.FindExternalFiles(CreateGltf({ .BufferUri = "https://example.com/Quad.bin" }), files, &error));
		CHECK(error.find("URL") != std::string::npos);
		CHECK_FALSE(importer.FindExternalFiles(CreateGltf({ .BufferUri = "C:/Quad.bin" }), files, &error));
		CHECK_FALSE(importer.FindExternalFiles(CreateGltf({ .BufferUri = "/tmp/Quad.bin" }), files, &error));
		CHECK_FALSE(importer.FindExternalFiles(std::vector<uint8_t> { 'n', 'o' }, files, &error));
	}

	TEST_CASE("Node patterns match names with wildcards in either case and select the nodes under them")
	{
		CHECK(GltfImporter::MatchNodePattern("*shield", "Round_Shield"));
		CHECK(GltfImporter::MatchNodePattern("1H_Sword", "1h_sword"));
		CHECK_FALSE(GltfImporter::MatchNodePattern("1H_Sword", "1H_Sword_Offhand"));
		CHECK(GltfImporter::MatchNodePattern("1H_Sword*", "1H_Sword_Offhand"));
		CHECK(GltfImporter::MatchNodePattern("?H_*", "2H_Sword"));
		CHECK(GltfImporter::MatchNodePattern("*", ""));
		CHECK_FALSE(GltfImporter::MatchNodePattern("", "a"));
		CHECK(GltfImporter::MatchNodePattern("a*b*c", "aXbYbZc"));
		CHECK_FALSE(GltfImporter::MatchNodePattern("a*b*c", "aXbYbZ"));
		CHECK(GltfImporter::MatchNodePattern("**a**", "bab"));
		CHECK_FALSE(GltfImporter::MatchNodePattern("a?", "a"));

		CHECK(GltfImporter::ParseNodePatterns(" a, b ,,a,\tc*\n") == std::vector<std::string> { "a", "b", "c*" });
		CHECK(GltfImporter::ParseNodePatterns("").empty());
		CHECK(GltfImporter::ParseNodePatterns(" , ,").empty());
		bool ignored = true;
		CHECK(GltfImporter::ParseNodePatterns("Sword", &ignored).size() == 1);
		CHECK_FALSE(ignored);
		std::string many;
		for (int index = 0; index < 300; index++)
			many += fmt::format("Node{},", index);
		CHECK(GltfImporter::ParseNodePatterns(many, &ignored).size() == GltfImporter::c_MaxNodePatterns);
		CHECK(ignored);
		CHECK(GltfImporter::ParseNodePatterns(std::string(GltfImporter::c_MaxNodePatternLength + 1, 'x') + ",Sword", &ignored) == std::vector<std::string> { "Sword" });
		CHECK(ignored);

		// Rig > Hand > (Sword, Round_Shield); Rig > Body.
		const std::vector<GltfNodeInfo> figure = {
			{ .Name = "Rig", .Index = 0, .Parent = GltfNodeInfo::c_NoParent, .Depth = 0 },
			{ .Name = "Hand", .Index = 1, .Parent = 0, .Depth = 1 },
			{ .Name = "Sword", .Index = 2, .Parent = 1, .Depth = 2, .Mesh = true },
			{ .Name = "Round_Shield", .Index = 3, .Parent = 1, .Depth = 2, .Mesh = true },
			{ .Name = "Body", .Index = 4, .Parent = 0, .Depth = 1, .Mesh = true } };
		using Selection = GltfNodeSelection;
		auto select = [&](std::vector<std::string> include, std::vector<std::string> exclude, std::vector<std::string> unmatched)
		{
			std::vector<GltfNodeInfo> nodes = figure;
			CHECK(GltfImporter::SelectNodes(nodes, include, exclude) == unmatched);
			std::vector<Selection> selections;
			for (const GltfNodeInfo& node : nodes)
				selections.push_back(node.Selection);
			return selections;
		};
		CHECK(select({}, {}, {}) == std::vector<Selection>(5, Selection::Imported));
		CHECK(select({}, { "*shield" }, {}) == std::vector<Selection> { Selection::Imported, Selection::Imported, Selection::Imported, Selection::LeftOut,
			Selection::Imported });
		// Included nodes keep what is under them; their ancestors only place them.
		CHECK(select({ "Sword" }, {}, {}) == std::vector<Selection> { Selection::Placed, Selection::Placed, Selection::Imported, Selection::LeftOut,
			Selection::LeftOut });
		CHECK(select({ "Hand" }, { "Sword", "Missing" }, { "Missing" }) == std::vector<Selection> { Selection::Placed, Selection::Imported,
			Selection::LeftOut, Selection::Imported, Selection::LeftOut });
		// Exclusion wins, also over what an included node holds.
		CHECK(select({ "Sword" }, { "Hand" }, {}) == std::vector<Selection>(5, Selection::LeftOut));
		CHECK(select({ "Nothing*" }, {}, { "Nothing*" }) == std::vector<Selection>(5, Selection::LeftOut));
		// As import settings: values that are no strings name nothing.
		std::vector<GltfNodeInfo> nodes = figure;
		CHECK(GltfImporter::SelectNodes(nodes, nlohmann::json { { "ExcludeNodes", "body, hand" }, { "IncludeNodes", 3 } }).empty());
		CHECK(nodes[0].Selection == Selection::Imported);
		CHECK(nodes[2].Selection == Selection::LeftOut);
		CHECK(nodes[4].Selection == Selection::LeftOut);
	}

	TEST_CASE("Include Nodes and Exclude Nodes leave parts of a model out at import, with what is under them")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfNodeFilters");
		const std::vector<uint8_t> file = CreateGltf({});
		// The file's nodes, as asset.modelNodes lists them: Body (with Lamp under it), Cam and Strip.
		std::vector<GltfNodeInfo> nodes;
		std::string error;
		REQUIRE_MESSAGE(GltfImporter::ReadNodes(file, nodes, &error), error);
		REQUIRE(nodes.size() == 4);
		CHECK(nodes[0].Name == "Body");
		CHECK(nodes[0].Mesh);
		CHECK(nodes[1].Name == "Lamp");
		CHECK(nodes[1].Parent == 0);
		CHECK(nodes[1].Depth == 1);
		CHECK(nodes[1].Light);
		CHECK(nodes[2].Name == "Cam");
		CHECK(nodes[2].Camera);
		CHECK(nodes[3].Name == "Strip");
		CHECK(nodes[3].Parent == GltfNodeInfo::c_NoParent);
		const std::vector<uint8_t> garbage = { 'n', 'o', 't', ' ', 'g', 'l', 'T', 'F' };
		CHECK_FALSE(GltfImporter::ReadNodes(garbage, nodes, &error));
		CHECK_FALSE(error.empty());

		Entity root;
		// The strip is left out, and its mesh is not imported.
		const ImportOutput noStrip = RunImport(assets, "NoStrip.gltf", file, { { "ExcludeNodes", "strip" } });
		REQUIRE_MESSAGE(noStrip.Success, noStrip.Error);
		CHECK(noStrip.Find("Mesh/0"));
		CHECK_FALSE(noStrip.Find("Mesh/1"));
		Ref<Scene> scene = InstantiateModel(noStrip, root);
		CHECK(FindChild(FindChild(root, "Body"), "Lamp"));
		CHECK(FindChild(root, "Cam"));
		CHECK_FALSE(FindChild(root, "Strip"));
		CHECK_FALSE(HasWarningContaining(noStrip.Result, "matches no node"));

		// A left-out node takes what is under it; a pattern that matches nothing warns.
		const ImportOutput noBody = RunImport(assets, "NoBody.gltf", file, { { "ExcludeNodes", " B*dy , nothing*" } });
		REQUIRE_MESSAGE(noBody.Success, noBody.Error);
		scene = InstantiateModel(noBody, root);
		CHECK_FALSE(FindChild(root, "Body"));
		CHECK(root.GetChildren().size() == 2);
		CHECK_FALSE(noBody.Find("Mesh/0"));
		CHECK(noBody.Find("Mesh/1"));
		CHECK(HasWarningContaining(noBody.Result, "\"nothing*\" matches no node"));

		// Only the lamp: its parent keeps its transform, not its mesh.
		const ImportOutput lampOnly = RunImport(assets, "LampOnly.gltf", file, { { "IncludeNodes", "Lamp" } });
		REQUIRE_MESSAGE(lampOnly.Success, lampOnly.Error);
		scene = InstantiateModel(lampOnly, root);
		REQUIRE(root.GetChildren().size() == 1);
		const Entity body = FindChild(root, "Body");
		REQUIRE(body);
		CHECK_FALSE(body.HasComponent<MeshRendererComponent>());
		CHECK(body.GetComponent<TransformComponent>().Translation == glm::vec3(1.0f, 2.0f, 3.0f));
		const Entity lamp = FindChild(body, "Lamp");
		REQUIRE(lamp);
		CHECK(lamp.HasComponent<PointLightComponent>());
		CHECK_FALSE(lampOnly.Find("Mesh/"));

		// Exclusion wins over inclusion.
		const ImportOutput bodyAlone = RunImport(assets, "BodyAlone.gltf", file, { { "IncludeNodes", "Body" }, { "ExcludeNodes", "Lamp" } });
		REQUIRE_MESSAGE(bodyAlone.Success, bodyAlone.Error);
		scene = InstantiateModel(bodyAlone, root);
		REQUIRE(FindChild(root, "Body"));
		CHECK(FindChild(root, "Body").HasComponent<MeshRendererComponent>());
		CHECK(FindChild(root, "Body").GetChildren().empty());
		CHECK(root.GetChildren().size() == 1);

		// Everything left out: an empty model, which says so.
		const ImportOutput empty = RunImport(assets, "Empty.gltf", file, { { "ExcludeNodes", "*" } });
		REQUIRE_MESSAGE(empty.Success, empty.Error);
		scene = InstantiateModel(empty, root);
		CHECK(root.GetChildren().empty());
		CHECK(HasWarningContaining(empty.Result, "leave out every node"));

		// A value that is no string is ignored, with a warning.
		const ImportOutput number = RunImport(assets, "Number.gltf", file, { { "ExcludeNodes", 5 } });
		REQUIRE_MESSAGE(number.Success, number.Error);
		scene = InstantiateModel(number, root);
		CHECK(root.GetChildren().size() == 3);
		CHECK(HasWarningContaining(number.Result, "ExcludeNodes must be node names"));

		// The settings are described for editors and agents.
		GltfImporter importer;
		const nlohmann::json defaults = importer.GetDefaultSettings("Model.gltf");
		CHECK(defaults["IncludeNodes"] == "");
		CHECK(defaults["ExcludeNodes"] == "");
		const std::vector<PropertyInfo> properties = importer.GetSettingsProperties();
		CHECK(std::count_if(properties.begin(), properties.end(), [](const PropertyInfo& property)
		{
			return (property.Name == "IncludeNodes" || property.Name == "ExcludeNodes") && property.Type == PropertyType::String;
		}) == 2);
	}

	TEST_CASE("Meshes are imported while any imported node draws them, and those no node draws still are")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfNodeFilterMeshes");
		// Knight > Hand > (Sword, Round_Shield), all four drawing nodes drawing mesh 0.
		const std::vector<uint8_t> figure = Tests::CreateArmedFigureGlb();
		Entity root;
		// Only the shield: the sword, which comes first, is left out, but the shield draws the same mesh.
		const ImportOutput shield = RunImport(assets, "Shield.glb", figure, { { "IncludeNodes", "Round*" } });
		REQUIRE_MESSAGE(shield.Success, shield.Error);
		CHECK(shield.Find("Mesh/0"));
		Ref<Scene> scene = InstantiateModel(shield, root);
		const Entity knight = FindChild(root, "Knight");
		REQUIRE(knight);
		CHECK_FALSE(knight.HasComponent<MeshRendererComponent>()); // Placed: only the shield's place
		const Entity hand = FindChild(knight, "Hand");
		REQUIRE(hand);
		CHECK_FALSE(FindChild(hand, "Sword"));
		REQUIRE(FindChild(hand, "Round_Shield"));
		CHECK(FindChild(hand, "Round_Shield").HasComponent<MeshRendererComponent>());
		// Every node that draws it left out: the mesh is not imported.
		const ImportOutput none = RunImport(assets, "None.glb", figure, { { "ExcludeNodes", "Knight" } });
		REQUIRE_MESSAGE(none.Success, none.Error);
		CHECK_FALSE(none.Find("Mesh/0"));
		// A mesh no node draws is imported as before (a placed instance may name it).
		const std::vector<uint8_t> undrawn = Tests::CreateBoxGlb(glm::vec3(1.0f), "Undrawn", nlohmann::json::array({ { { "name", "Empty" } } }),
			nlohmann::json::array({ 0 }));
		const ImportOutput unused = RunImport(assets, "Undrawn.glb", undrawn, { { "ExcludeNodes", "Nothing" } });
		REQUIRE_MESSAGE(unused.Success, unused.Error);
		CHECK(unused.Find("Mesh/0"));
	}

	TEST_CASE("A model's nodes are read from damaged hierarchies without loops, and from a .glb's JSON chunk alone")
	{
		// Each node once, after its parent, one level below it, no deeper than the import goes.
		auto checkNodes = [](const std::vector<GltfNodeInfo>& nodes, size_t nodeCount)
		{
			std::vector<uint8_t> seen(nodeCount, 0);
			for (size_t index = 0; index < nodes.size(); index++)
			{
				const GltfNodeInfo& node = nodes[index];
				REQUIRE(node.Index < nodeCount);
				CHECK(seen[node.Index] == 0);
				seen[node.Index] = 1;
				if (node.Parent == GltfNodeInfo::c_NoParent)
				{
					CHECK(node.Depth == 0);
					continue;
				}
				REQUIRE(node.Parent < index);
				CHECK(node.Depth == nodes[node.Parent].Depth + 1);
				CHECK(node.Depth < 1024);
			}
		};
		auto read = [&](const nlohmann::json& nodes, const nlohmann::json& roots, std::vector<GltfNodeInfo>& outNodes)
		{
			const nlohmann::json document = { { "asset", { { "version", "2.0" } } }, { "scene", 0 }, { "scenes", nlohmann::json::array({ { { "nodes", roots } } }) },
				{ "nodes", nodes } };
			const std::string text = document.dump();
			std::string error;
			const bool read = GltfImporter::ReadNodes(std::vector<uint8_t>(text.begin(), text.end()), outNodes, &error);
			if (read)
				checkNodes(outNodes, nodes.size());
			else
				CHECK_FALSE(error.empty());
			return read;
		};
		std::vector<GltfNodeInfo> nodes;
		// A root that is its own child, two nodes that are each other's through a root, a node with two parents: the parser
		// rejects them (a node has one parent, and a scene's roots none).
		CHECK_FALSE(read(nlohmann::json::array({ { { "name", "A" }, { "children", { 0 } } } }), nlohmann::json::array({ 0 }), nodes));
		CHECK_FALSE(read(nlohmann::json::array({ { { "name", "A" }, { "children", { 1 } } }, { { "name", "B" }, { "children", { 0 } } } }),
			nlohmann::json::array({ 0 }), nodes));
		CHECK_FALSE(read(nlohmann::json::array({ { { "name", "A" }, { "children", { 2 } } }, { { "name", "B" }, { "children", { 2 } } }, { { "name", "C" } } }),
			nlohmann::json::array({ 0, 1 }), nodes));
		// What it accepts: two nodes that are each other's child where no root reaches them, which are not listed (the import
		// walks from the roots too), and a root listed twice, listed once.
		REQUIRE(read(nlohmann::json::array({ { { "name", "A" } }, { { "name", "B" }, { "children", { 2 } } }, { { "name", "C" }, { "children", { 1 } } } }),
			nlohmann::json::array({ 0 }), nodes));
		REQUIRE(nodes.size() == 1);
		CHECK(nodes[0].Name == "A");
		REQUIRE(read(nlohmann::json::array({ { { "name", "A" } } }), nlohmann::json::array({ 0, 0 }), nodes));
		CHECK(nodes.size() == 1);
		// A child or a root out of range is no document.
		CHECK_FALSE(read(nlohmann::json::array({ { { "name", "A" }, { "children", { 5 } } } }), nlohmann::json::array({ 0 }), nodes));
		CHECK_FALSE(read(nlohmann::json::array({ { { "name", "A" } } }), nlohmann::json::array({ 3 }), nodes));
		// A chain deeper than an import goes is listed to that depth.
		nlohmann::json chain = nlohmann::json::array();
		for (int index = 0; index < 1100; index++)
			chain.push_back(index + 1 < 1100 ? nlohmann::json { { "children", { index + 1 } } } : nlohmann::json::object());
		REQUIRE(read(chain, nlohmann::json::array({ 0 }), nodes));
		CHECK(nodes.size() == 1024);
		// Many nodes are walked once each.
		nlohmann::json flat = nlohmann::json::array();
		nlohmann::json roots = nlohmann::json::array();
		for (int index = 0; index < 100000; index++)
		{
			flat.push_back(nlohmann::json::object());
			roots.push_back(index);
		}
		REQUIRE(read(flat, roots, nodes));
		CHECK(nodes.size() == 100000);
		CHECK(nodes.back().Name == "Node99999");

		// A .glb: only its header and JSON chunk are read, and they give the nodes the whole file gives.
		const std::vector<uint8_t> glb = Tests::CreateArmedFigureGlb();
		uint32_t jsonLength = 0;
		std::memcpy(&jsonLength, glb.data() + 12, sizeof(jsonLength));
		uint64_t furthest = 0;
		auto fromMemory = [&](const std::vector<uint8_t>& file)
		{
			return [&furthest, &file](uint64_t offset, uint64_t maxBytes) -> std::optional<std::vector<uint8_t>>
			{
				const uint64_t start = std::min<uint64_t>(offset, file.size());
				const uint64_t end = start + std::min<uint64_t>(maxBytes, file.size() - start);
				furthest = std::max(furthest, end);
				return std::vector<uint8_t>(file.begin() + static_cast<std::ptrdiff_t>(start), file.begin() + static_cast<std::ptrdiff_t>(end));
			};
		};
		const std::optional<std::vector<uint8_t>> document = GltfImporter::ReadNodeDocument(fromMemory(glb));
		REQUIRE(document);
		CHECK(document->size() == jsonLength);
		CHECK(furthest == 20 + jsonLength);
		CHECK(furthest < glb.size());
		std::vector<GltfNodeInfo> fromChunk;
		std::vector<GltfNodeInfo> fromFile;
		REQUIRE(GltfImporter::ReadNodes(*document, fromChunk));
		REQUIRE(GltfImporter::ReadNodes(glb, fromFile));
		REQUIRE(fromChunk.size() == 4);
		REQUIRE(fromChunk.size() == fromFile.size());
		for (size_t index = 0; index < fromChunk.size(); index++)
		{
			CHECK(fromChunk[index].Name == fromFile[index].Name);
			CHECK(fromChunk[index].Parent == fromFile[index].Parent);
			CHECK(fromChunk[index].Mesh == fromFile[index].Mesh);
		}
		// A .gltf is read whole; a .glb cut inside its JSON chunk gives what is there, which is no document; a file that
		// cannot be read gives nothing.
		const std::vector<uint8_t> gltf = CreateGltf({});
		CHECK(GltfImporter::ReadNodeDocument(fromMemory(gltf)) == gltf);
		const std::vector<uint8_t> cut(glb.begin(), glb.begin() + 40);
		const std::optional<std::vector<uint8_t>> partial = GltfImporter::ReadNodeDocument(fromMemory(cut));
		REQUIRE(partial);
		CHECK(partial->size() == 20);
		CHECK_FALSE(GltfImporter::ReadNodes(*partial, nodes));
		CHECK_FALSE(GltfImporter::ReadNodeDocument([](uint64_t, uint64_t) { return std::optional<std::vector<uint8_t>>(); }));

		// The invalid files an import rejects are rejected here too, or read safely.
		for (const std::string& text : { std::string(""), std::string("{"), std::string("{\"asset\": 1}"), std::string("glTF\x02\0\0\0") })
		{
			CAPTURE(text);
			nodes.clear();
			if (GltfImporter::ReadNodes(std::vector<uint8_t>(text.begin(), text.end()), nodes))
				checkNodes(nodes, nodes.size());
		}
	}

	TEST_CASE("A cancelled import stops at its next check and fails")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfCancel") / "Assets";
		REQUIRE(FileSystem::WriteBytes(assets / "Models" / "Textures" / "Albedo.png", Tests::CreateSolidPNG(64, 64, 10, 20, 30)));
		REQUIRE(FileSystem::WriteBytes(assets / "Models" / "Geometry.bin", CreateGeometryBuffer()));
		const std::filesystem::path path = assets / "Models" / "External.gltf";
		REQUIRE(FileSystem::WriteBytes(path, CreateGltf({ .ImageUri = "Textures/Albedo.png", .BufferUri = "Geometry.bin" })));

		GltfImporter importer;
		std::atomic<bool> cancel = false;
		ImportContext context;
		context.Handle = UUID(0x6A1F);
		context.SourcePath = path;
		context.AssetDirectory = assets;
		context.Settings = importer.GetDefaultSettings(path);
		context.Cancel = &cancel;
		std::vector<std::filesystem::path> reads;
		context.ReadFile = [&](const std::filesystem::path& file)
		{
			reads.push_back(file);
			return FileSystem::ReadBytes(file);
		};

		// Uncancelled, it imports, reading its files through the context.
		ImportResult imported;
		std::string error;
		REQUIRE_MESSAGE(importer.Import(context, imported, &error), error);
		CHECK(std::find(reads.begin(), reads.end(), path) != reads.end());
		CHECK(std::find(reads.begin(), reads.end(), assets / "Models" / "Textures" / "Albedo.png") != reads.end());

		// Cancelled before it starts, it fails before it imports anything.
		cancel = true;
		ImportResult cancelled;
		CHECK_FALSE(importer.Import(context, cancelled, &error));
		CHECK(error == "External.gltf: cancelled");
		CHECK(cancelled.SubAssets.empty());
		CHECK(cancelled.Data.empty());

		// Cancelled while it reads its image (between its materials' textures and its meshes): the texture is not cooked and
		// the import fails instead of going on with its meshes.
		cancel = false;
		context.ReadFile = [&](const std::filesystem::path& file)
		{
			if (file.filename() == "Albedo.png")
				cancel = true;
			return FileSystem::ReadBytes(file);
		};
		ImportResult stopped;
		CHECK_FALSE(importer.Import(context, stopped, &error));
		CHECK(error == "External.gltf: cancelled");
		CHECK(std::none_of(stopped.SubAssets.begin(), stopped.SubAssets.end(), [](const ImportedSubAsset& subAsset)
		{
			return subAsset.Type == AssetType::Texture || subAsset.Type == AssetType::Mesh;
		}));
		CHECK(stopped.Data.empty());
	}
}

TEST_SUITE("Asset.Gltf.Sweep")
{
	TEST_CASE("Damaged model files list their nodes or fail, never crash or loop")
	{
		const std::vector<std::vector<uint8_t>> files = { CreateGltf({}), Tests::CreateArmedFigureGlb() };
		uint64_t state = 0xD1B54A32D192ED03ull;
		auto next = [&state]()
		{
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			return state;
		};
		const uint32_t iterations = Tests::SelectSweepIterations(64, 2048);
		for (uint32_t iteration = 0; iteration < iterations; iteration++)
		{
			CAPTURE(iteration);
			std::vector<uint8_t> file = files[iteration % files.size()];
			switch (next() % 3)
			{
			case 0: // Cut short
				file.resize(static_cast<size_t>(next() % file.size()));
				break;
			case 1: // Bytes changed
				for (uint64_t flips = 1 + next() % 8; flips > 0; flips--)
					file[static_cast<size_t>(next() % file.size())] = static_cast<uint8_t>(next());
				break;
			default: // Digits changed (lengths, indices) where the document has them
				for (uint64_t changes = 1 + next() % 4; changes > 0; changes--)
				{
					const size_t at = static_cast<size_t>(next() % file.size());
					if (file[at] >= '0' && file[at] <= '9')
						file[at] = static_cast<uint8_t>('0' + next() % 10);
				}
				break;
			}
			std::vector<GltfNodeInfo> nodes;
			std::string error;
			// Whole, and as the editor reads it (a .glb's JSON chunk only).
			const std::optional<std::vector<uint8_t>> document = GltfImporter::ReadNodeDocument([&file](uint64_t offset, uint64_t maxBytes)
			{
				const uint64_t start = std::min<uint64_t>(offset, file.size());
				const uint64_t end = start + std::min<uint64_t>(maxBytes, file.size() - start);
				return std::optional<std::vector<uint8_t>>(std::vector<uint8_t>(file.begin() + static_cast<std::ptrdiff_t>(start),
					file.begin() + static_cast<std::ptrdiff_t>(end)));
			});
			REQUIRE(document);
			const std::vector<uint8_t>* candidates[] = { &file, &*document };
			for (const std::vector<uint8_t>* bytes : candidates)
			{
				nodes.clear();
				if (!GltfImporter::ReadNodes(*bytes, nodes, &error))
					continue;
				for (size_t index = 0; index < nodes.size(); index++)
				{
					REQUIRE((nodes[index].Parent == GltfNodeInfo::c_NoParent || nodes[index].Parent < index));
					REQUIRE(nodes[index].Depth < 1024);
				}
			}
		}
	}

	TEST_CASE("Damaged node lists in a model's settings import it, never fail or crash")
	{
		const std::filesystem::path assets = Tests::CreateTemporaryDirectory("GltfNodeFilterSweep");
		const std::vector<uint8_t> file = CreateGltf({});
		std::vector<GltfNodeInfo> listed;
		REQUIRE(GltfImporter::ReadNodes(file, listed));
		// Random lists of the characters that mean something (separators, wildcards, spaces) and of others (control bytes,
		// broken UTF-8, the nodes' letters), some long; and values that are no strings.
		const std::string alphabet = std::string("*?,, \t\nBodyLampCamStrip") + '\0' + "\x80\xC3\xFF";
		uint64_t state = 0x9E3779B97F4A7C15ull;
		auto next = [&state]()
		{
			state ^= state << 13;
			state ^= state >> 7;
			state ^= state << 17;
			return state;
		};
		auto randomList = [&]()
		{
			std::string list;
			const size_t length = next() % 8 == 0 ? 4096 : next() % 40;
			for (size_t index = 0; index < length; index++)
				list.push_back(alphabet[next() % alphabet.size()]);
			return list;
		};
		const std::vector<nlohmann::json> notStrings = { nullptr, 5, -1.5, true, nlohmann::json::array({ "Body" }), nlohmann::json::object() };
		const uint32_t iterations = Tests::SelectSweepIterations(48, 1024);
		for (uint32_t iteration = 0; iteration < iterations; iteration++)
		{
			CAPTURE(iteration);
			nlohmann::json settings = { { "IncludeNodes", randomList() }, { "ExcludeNodes", randomList() } };
			if (iteration % 5 == 0)
				settings[iteration % 2 ? "IncludeNodes" : "ExcludeNodes"] = notStrings[(iteration / 5) % notStrings.size()];
			CAPTURE(settings.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace));
			const ImportOutput output = RunImport(assets, "Figure.gltf", file, settings);
			REQUIRE_MESSAGE(output.Success, output.Error);
			// The model holds what the selection keeps, never more.
			std::vector<GltfNodeInfo> nodes = listed;
			GltfImporter::SelectNodes(nodes, settings);
			size_t kept = 0;
			for (const GltfNodeInfo& node : nodes)
				kept += node.Selection != GltfNodeSelection::LeftOut ? 1 : 0;
			Entity root;
			Ref<Scene> scene = InstantiateModel(output, root);
			size_t entities = 0;
			std::vector<Entity> stack = root.GetChildren();
			while (!stack.empty())
			{
				const Entity entity = stack.back();
				stack.pop_back();
				entities++;
				for (Entity child : entity.GetChildren())
					stack.push_back(child);
			}
			CHECK(entities == kept);
		}
	}
}
