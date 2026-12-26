#pragma once

#include "Strata/Asset/Asset.h"
#include "Strata/Reflection/Property.h"

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <span>
#include <string>
#include <vector>

namespace Strata
{

	enum class MaterialAlphaMode : uint8_t
	{
		Opaque = 0,
		Mask,  // Alpha-tested against AlphaCutoff
		Blend  // Alpha-blended (rendered after opaque geometry, sorted back to front)
	};

	// The channel of a texture a material map reads its value from. A grayscale map reads the same in every channel (one-channel
	// textures are sampled as (r, r, r, 1)), so only maps that pack several values need the right one: glTF's metallic-roughness
	// map holds roughness in G and metallic in B, an ARM or ORM map occlusion in R, roughness in G and metallic in B.
	enum class MaterialChannel : uint8_t
	{
		R = 0,
		G,
		B,
		A
	};

	// How a material lays its textures on a surface. Mesh reads the mesh's texture coordinates. The box projections lay the
	// texture in meters along the axis the surface faces most (the dominant axis of its geometric normal), upright on the sides
	// and never mirrored, so a texture keeps its size however a block is shaped: BoxObject in the entity's own axes times its
	// scale (the texture moves and turns with it, a 10 m wall shows ten times the tiles of a 1 m cube), BoxWorld in the world's
	// axes (blocks side by side continue each other's texture). Tiling then counts tiles per meter. Skinned meshes always read
	// their texture coordinates (the box would slide over a posed surface).
	enum class MaterialUVProjection : uint8_t
	{
		Mesh = 0,
		BoxObject,
		BoxWorld
	};

	// PBR metallic-roughness parameters (glTF 2.0 model). Texture maps are optional; factors multiply them.
	struct MaterialProperties
	{
		glm::vec4 BaseColor = { 1.0f, 1.0f, 1.0f, 1.0f }; // Linear RGBA
		float Metallic = 0.0f;
		float Roughness = 0.5f;
		// Emitted luminance in nits (cd/m^2): EmissiveColor * EmissiveIntensity, times the emissive map.
		glm::vec3 EmissiveColor = { 0.0f, 0.0f, 0.0f };
		float EmissiveIntensity = 1.0f;
		float NormalScale = 1.0f;
		float OcclusionStrength = 1.0f;
		MaterialAlphaMode AlphaMode = MaterialAlphaMode::Opaque;
		float AlphaCutoff = 0.5f;
		bool DoubleSided = false;
		bool Unlit = false;
		MaterialUVProjection UVProjection = MaterialUVProjection::Mesh;
		glm::vec2 UVTiling = { 1.0f, 1.0f }; // Repeats over the texture coordinates (Mesh), tiles per meter (the box projections)
		glm::vec2 UVOffset = { 0.0f, 0.0f };

		// Roughness, metallic and occlusion each read one channel of their own map. The defaults follow glTF's packing, so one
		// packed map (metallic-roughness, ARM, ORM) given to each slot reads right, and a grayscale map reads right in any channel.
		// Shaders sample a texture two of these slots name once.
		AssetHandle BaseColorMap = UUID::Null();  // sRGB color (+ alpha)
		AssetHandle RoughnessMap = UUID::Null();  // Linear: roughness (times Roughness) in RoughnessChannel
		MaterialChannel RoughnessChannel = MaterialChannel::G;
		AssetHandle MetallicMap = UUID::Null();   // Linear: metallic (times Metallic) in MetallicChannel
		MaterialChannel MetallicChannel = MaterialChannel::B;
		AssetHandle NormalMap = UUID::Null();     // Tangent-space normal map
		AssetHandle OcclusionMap = UUID::Null();  // Linear: ambient occlusion in OcclusionChannel
		MaterialChannel OcclusionChannel = MaterialChannel::R;
		AssetHandle EmissiveMap = UUID::Null();   // sRGB emissive color

		// A clear coat over the base (KHR_materials_clearcoat): a second, dielectric specular layer (IOR 1.5) with its own
		// roughness and normal; the light it reflects no longer reaches the base.
		float Clearcoat = 0.0f;          // The coat's strength, times ClearcoatMap's red channel
		float ClearcoatRoughness = 0.0f; // Perceptual, times ClearcoatRoughnessMap's green channel
		AssetHandle ClearcoatMap = UUID::Null();          // Linear: R = coat strength
		AssetHandle ClearcoatRoughnessMap = UUID::Null(); // Linear: G = coat roughness
		AssetHandle ClearcoatNormalMap = UUID::Null();    // Tangent-space normal map of the coat (the vertex normal without one)

		// Light passing through the surface (KHR_materials_transmission, _ior, _volume): a transmissive material is drawn as
		// glass, which shows what lies behind it refracted, tinted by the base color and, through its thickness, absorbed.
		float Transmission = 0.0f;                  // The share of light passed through, times TransmissionMap's red channel
		AssetHandle TransmissionMap = UUID::Null(); // Linear: R = transmission
		float IOR = 1.5f;                           // Index of refraction (1: no bending; glass 1.5, water 1.33, diamond 2.42)
		// Scales the dielectric's head-on reflectance from the IOR (KHR_materials_specular's factor times its color's
		// luminance): 0 reflects nothing head-on, 2 twice the IOR's; the result is at most 1. Metals reflect their albedo.
		float Specular = 1.0f;
		float Thickness = 0.0f;                     // Of the volume behind the surface, in the mesh's units along its normal (0: a thin wall)
		glm::vec3 AttenuationColor = { 1.0f, 1.0f, 1.0f }; // Linear color white light has after AttenuationDistance in the volume
		float AttenuationDistance = 0.0f;           // World units; 0: the volume absorbs nothing

		// Water: waves that run over the surface as the scene's time does and tilt the normal it is shaded with, on top of the normal
		// map (MaterialRipples). They lie on the world's level plane, so they pass over neighboring surfaces without a seam, and fade
		// on steep ones.
		float Ripples = 0.0f;         // How steep, 0 to 1
		float RippleSize = 1.5f;      // Meters: the longest wave; the others go down to a sixteenth of it
		float RippleSpeed = 1.0f;     // Times the speed real waves of their length have
		float RippleDirection = 0.0f; // Degrees about the up axis: 0 runs toward +X, 90 toward -Z
	};

	// Material asset. Stored as JSON (".stmat"):
	//   { "Strata": { "Format": "Material", "Version": 3 }, "Material": { "BaseColor": [1, 1, 1, 1], "Roughness": 0.5, ... } }
	// Version 1 had one packed "MetallicRoughnessMap" (G = roughness, B = metallic), which reads as the same texture in
	// RoughnessMap and MetallicMap with their default channels. Versions 1 and 2 have no UVProjection: they read as Mesh.
	class Material : public Asset
	{
	public:
		static AssetType GetStaticType() { return AssetType::Material; }
		AssetType GetType() const override { return GetStaticType(); }

		// 2: separate roughness, metallic and occlusion maps, each with its channel. 3: UVProjection.
		static constexpr uint32_t c_FormatVersion = 3;

		static Ref<Material> Create(const MaterialProperties& properties = {});
		static Ref<Material> FromJson(const nlohmann::json& json, std::string* outError = nullptr, std::vector<std::string>* outWarnings = nullptr);
		static Ref<Material> Deserialize(std::span<const uint8_t> data, std::string* outError = nullptr);
		nlohmann::json Serialize() const;

		// Requests the referenced textures so they start streaming as soon as the material is in use, except those already on
		// their way (prefetched alongside the material, see AssetManagerBase::GetDependencies). A material that arrives only
		// prefetched (AssetFinalizeContext::Prefetched) requests none.
		AssetFinalizeResult FinalizeOnMainThread(const AssetFinalizeContext& context) override;
		// Parameters only: the textures are assets of their own.
		AssetMemoryUsage GetMemoryUsage() const override { return AssetMemoryUsage { sizeof(Material) }; }

		// Read only: a material is not changed once made. Edits publish a new object (AssetManagerBase::ReplaceLoadedAsset),
		// which is how renderers that keep a material's GPU data from frame to frame learn of them
		// (SceneRenderer::MaterialResolution).
		const MaterialProperties& GetProperties() const { return m_Properties; }
		// The textures the material's maps name, each once.
		std::vector<AssetHandle> GetTextureHandles() const;

		// Reflection metadata of MaterialProperties (inspector, automation API, JSON conversion).
		static const std::vector<PropertyInfo>& GetPropertyInfos();
	private:
		Material() = default;
	private:
		MaterialProperties m_Properties;
	};

}
