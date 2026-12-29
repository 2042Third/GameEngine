#pragma once

// The post-processing passes' data (tone mapping, exposure, bloom) lives in its own header.
#include "Strata/Renderer/PostProcessData.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace Strata
{

	// GPU data layouts shared with shaders/Include/Scene.slang. Every struct is std140/std430 compatible (16-byte
	// aligned members only); keep both sides in sync.
	namespace RenderData
	{

		constexpr uint32_t c_MaterialAlphaMask = 1u;
		constexpr uint32_t c_MaterialAlphaBlend = 2u;
		constexpr uint32_t c_MaterialUnlit = 4u;
		constexpr uint32_t c_MaterialDoubleSided = 8u;
		constexpr uint32_t c_MaterialClearcoat = 16u;    // Clearcoat > 0 (and lit): the coat's lobe is evaluated
		constexpr uint32_t c_MaterialTransmissive = 32u; // Transmission > 0 (and lit): drawn as glass
		// The box projections (MaterialUVProjection; Include/MaterialTextures.slang's GetMaterialUV): at most one of the two.
		constexpr uint32_t c_MaterialBoxObject = 64u;
		constexpr uint32_t c_MaterialBoxWorld = 128u;
		constexpr uint32_t c_MaterialRipples = 256u; // Moving ripples on its normal (MaterialRipples)
		// Where MaterialData::MapChannels holds each map's channel (two bits each).
		constexpr uint32_t c_MaterialRoughnessChannelShift = 0u;
		constexpr uint32_t c_MaterialMetallicChannelShift = 2u;
		constexpr uint32_t c_MaterialOcclusionChannelShift = 4u;

		// InstanceData::Flags
		constexpr uint32_t c_InstanceMirrored = 1u; // Negative determinant: winding and tangent handedness are flipped
		constexpr uint32_t c_InstanceSkinned = 2u;  // Posed: the skinned pipelines blend its palette (InstanceData::SkinPalette)
		// The face of an area light (LightSurfaceComponent): the prepass marks it for screen-space reflections
		// (c_SurfaceLightMarker) and reflection probe captures draw its emission as 0
		constexpr uint32_t c_InstanceLightSurface = 4u;
		// Its MeshRendererComponent's ReceiveDecals is off: the forward pass's decal forms skip their loop (Include/Decals.slang)
		constexpr uint32_t c_InstanceNoDecals = 8u;

		constexpr uint32_t c_LightPoint = 0u;
		constexpr uint32_t c_LightSpot = 1u;
		constexpr uint32_t c_LightRect = 2u; // A rect light (RectLightComponent): its face's axes ride in LightShape
		constexpr uint32_t c_LightTypeCount = 3;

		constexpr uint32_t c_SamplerCount = 6; // TextureFilter (2) x TextureWrap (3)

		// Texture table entries (TextureTable::PackEntry): the bindless slot in bits 0-23, the sampler index in bits 24-30 and
		// this bit for one-channel textures that stand for gray (TextureSpecification::Grayscale), sampled as (r, r, r, 1).
		constexpr uint32_t c_TextureSlotGrayscale = 1u << 31;

		// The sun's cascades at most: four split the shadow distance, a fifth (High, Ultra) the view near the camera
		// (Renderer/ShadowCascades.h).
		constexpr uint32_t c_MaxCascades = 5;

		struct FrameConstants
		{
			glm::mat4 View;
			glm::mat4 Projection;
			glm::mat4 ViewProjection;
			glm::mat4 InverseView;
			glm::mat4 InverseProjection;
			glm::mat4 InverseViewProjection;
			// What motion vectors measure positions with: this frame's view-projection without a temporal jitter, and the
			// renderer's previous frame's, which takes positions relative to this frame's camera to that frame's clip space.
			glm::mat4 UnjitteredViewProjection;
			glm::mat4 PreviousViewProjection;
			glm::vec4 CameraPosition;            // xyz: world position, w: near clip distance
			glm::vec4 CameraForward;             // xyz: world view direction, w: 1 for orthographic projections
			glm::vec4 ViewportSize;              // xy: size in pixels, zw: 1 / size
			glm::vec4 DirectionalLightDirection; // xyz: direction the light travels, w: 1 when the light exists
			glm::vec4 DirectionalLightColor;     // rgb: color * intensity
			glm::vec4 AmbientColor;
			glm::vec4 EnvironmentParams;         // x: intensity, y: rotation (radians), z: specular mip count, w: enabled
			glm::uvec4 LightCounts;              // x: punctual lights in the light buffer, z: decals in the decal buffer (DecalData)
			glm::uvec4 ClusterGrid;              // xyz: light clusters along screen x, screen y and depth, w: lights per cluster
			glm::vec4 ClusterDepth;              // Depth slice = log(view depth) * x + y; z, w: near and far view depth
			// x: scene time in seconds, y: the row of SRV 66 the rippling materials' waves begin at (RippleWave)
			glm::vec4 TimeParams;
			// x: background mip (blur), y: 1 when the environment is the background; the scene's rooms (RoomList), in frames with haze
			// or fog: z: 1 when the scene has any, w: how near the camera (meters) no ray from it enters one in view
			glm::vec4 SkyParams;
			// View distance where each cascade ends, four per element (cascade c: [c / 4][c % 4]; their projections: CascadeData)
			glm::vec4 CascadeSplits[2];
			// x: tan(light angular radius), the penumbra's half-width per unit of separation; y: 1 / map size, z: cascade blend, w:
			// cascade count
			glm::vec4 ShadowParams;
			// x: depth bias (texels), y: normal offset (texels), z: the wide penumbrae's taps (RendererQualitySettings::
			// ShadowFilterQuality), w: the cascades in the first shadow map texture (ShadowCascades::GetNearMapLayers; set once
			// the maps exist, 0 before)
			glm::vec4 ShadowBias;
			// x: 1 when screen-space ambient occlusion is available; y: 1 when occlusion's multi-bounce applies
			// (PostProcessComponent::AmbientOcclusionMultiBounce)
			glm::vec4 AOParams;
			// x: 1 when raised texture levels fade in (SceneRendererSpecification::FadeTextureLevels); y: the lighting debug view
			// (SceneLightingView as a float, 0: none); z: specular anti-aliasing's strength (1 with
			// SceneRendererSpecification::SpecularAntiAliasing, else 0); w: 1 in a reflection probe's capture (the lights' specular
			// left out, SceneRenderOptions::ProbeCapture), else 0
			glm::vec4 MaterialParams;
			// x: 1 when the motion history holds the renderer's previous frame; y: the pre-exposure, the power of two every writer of
			// the HDR target multiplies its luminance by (SceneRendererStats::PreExposure); z: the frame's rotation of per-pixel noise
			// (local shadows' PCF, the checkerboard screen-space reflections) in turns, 0 without temporal anti-aliasing
			glm::vec4 TemporalParams;
			// Temporal anti-aliasing's offset of the frame's samples in clip units (added to Projection, ViewProjection and their
			// inverses; 0 without it): xy this frame's, zw the renderer's previous frame's
			glm::vec4 JitterParams;
			// Height fog (HeightFogComponent; FogParams.x is 0 without one, and the scene shaders skip it):
			glm::vec4 FogDensity;  // x: Density at BaseHeight (per meter), y: HeightFalloff, z: the camera's height above BaseHeight, w: StartDistance
			glm::vec4 FogColor;    // rgb: Color (the scattering's albedo), w: MaxOpacity
			// rgb: the light the fog scatters besides the sun's (the procedural sky's HorizonColor times its intensity, the
			// ambient color without an environment, 1 when ColorFromSky is off), w: 1 when an environment map's irradiance from
			// above lights it instead, 2 when the atmosphere's sky at the horizon does (toward the ray's azimuth)
			glm::vec4 FogLight;
			// x: 1 when the scene has fog, y: the asymmetry of its scattering of the directional light (SetHeightFog); z: aerial
			// perspective's far distance in meters (0: none), w: its distance scale (SetAerialPerspective; light-and-materials
			// claims z and w)
			glm::vec4 FogParams;
			// The atmosphere's sun disk (SkyLightSource::Atmosphere; Scene/Skybox.frag's atmosphere variant): xyz toward the sun,
			// w its angular radius (0: no disk); rgb its illuminance at the ground in lux, through the atmosphere.
			glm::vec4 SunDiskDirection;
			glm::vec4 SunDiskColor;
			// x: above 0 when the frame has reflections of its own (SRV 18): 1 screen-space or traced ones, 2 planar ones too or alone,
			// whose planes SRV 23 holds; y: 1 when the forward pass joins global illumination's field into the diffuse indirect light
			// (the scene asked, the field is used: b3 and SRV 35), z: the scene's GI intensity (0 to 4); w: the alpha^2 the
			// directional light's disk adds to its highlight's lobe (GetSunLobeAlpha2; 0 without a directional light).
			glm::vec4 ReflectionParams;
			// x: what a capture turned off (c_Capture* bits: SceneRendererSpecification's SpecularEnergyCompensation,
			// HorizonFade and HorizonCut) and a mirrored view leaves out (SceneRenderOptions::LightSources); 0 in every other frame
			glm::uvec4 CaptureSwitches;
			// The plane a mirrored view starts at (SceneRenderOptions::ClipPlane), camera-relative: xyz its unit normal, w the camera's
			// signed distance from it. The ST_CLIP_PLANE vertex shaders cut at it and the outdoor air begins at it
			// (Include/OutdoorAir.slang); 0 in every other frame.
			glm::vec4 ClipPlane;
		};
		static_assert(sizeof(FrameConstants) == 8 * 64 + 29 * 16);
		// What a scene pixel shader's specialization holds (specialization constant 0, Include/MaterialTextures.slang's
		// ST_MATERIAL_FORM_*): what its draws' materials need, and in the forward passes what the frame draws for tools.
		constexpr uint32_t c_MaterialFormBox = 1u;
		constexpr uint32_t c_MaterialFormRipples = 2u;
		constexpr uint32_t c_MaterialFormCoat = 4u;
		constexpr uint32_t c_MaterialFormTools = 8u;
		// FrameConstants::CaptureSwitches.x (Include/Scene.slang's ST_CAPTURE_*).
		constexpr uint32_t c_CaptureNoSpecularEnergy = 1u;
		constexpr uint32_t c_CaptureNoHorizonFade = 2u;
		constexpr uint32_t c_CaptureNoLightFaces = 4u;
		constexpr uint32_t c_CaptureNoHorizonCut = 8u;

		// The alpha^2 the forward pass adds to a directional light's specular lobe for its disk (ReflectionParams.w): a disk of
		// angular diameter `degrees` spans the half maximum of a GGX lobe of alpha tan(radius) / c_LobeHalfMaximum (the reflected
		// angle per alpha at which GGX falls to half its peak: 2 sqrt(sqrt(2) - 1)), less what the shading's smallest roughness
		// spreads already (Include/PBR.slang's c_MinRoughness^4), so that a mirror shows the disk at its size. Clamped to the
		// property's 0 to 10 degrees (DirectionalLightComponent::ShadowSoftness, shown as Angular Diameter). Point and spot
		// lights' spheres take the same lobe in the forward pass (PBR.slang's GetSourceLobeAlpha2, per pixel).
		inline float GetSunLobeAlpha2(float degrees)
		{
			constexpr float c_LobeHalfMaximum = 1.2871885f;
			constexpr float c_MinAlpha = 0.045f * 0.045f; // PBR.slang's c_MinRoughness, squared
			const float radius = glm::radians(std::isfinite(degrees) ? std::clamp(degrees, 0.0f, 10.0f) : 0.0f) * 0.5f;
			const float alpha = std::tan(radius) / c_LobeHalfMaximum;
			return std::max(alpha * alpha - c_MinAlpha * c_MinAlpha, 0.0f);
		}

		// A directional shadow cascade as shaders read it (u_Cascades, Include/Scene.slang): written on the GPU by
		// Scene/CascadeFit.comp, which fits its depth range to the casters (CascadeFitConstants).
		struct CascadeData
		{
			glm::mat4 ViewProjection;           // Light clip space, reversed-Z
			// x: world units per shadow texel, y: depth range in world units, z: 0 (the penumbra's search distance is the
			// receiver's, the same in every cascade: Include/Shadows.slang), w: the near plane's light view z (camera-relative: the
			// cascades' occlusion culling places depths with it)
			glm::vec4 Parameters = glm::vec4(0.0f);
		};
		static_assert(sizeof(CascadeData) == 80);

		// What Scene/CascadeFit.comp fits the cascades from (a constant buffer, std140): each cascade's square in light view
		// space and the bounding sphere of its view slice, and the nearest caster toward the light, which the CPU path finds
		// and the GPU-driven path's culling does (u_CasterDepths).
		struct CascadeFitConstants
		{
			glm::mat4 LightView = glm::mat4(1.0f);
			// Light view space relative to the camera's position in it (the shaders' positions are camera-relative): min.xy, max.xy
			glm::vec4 Boxes[c_MaxCascades] = {};
			// x: the far side's z, y: the sphere's near side's z, z: world units per texel, w: the nearest drawn caster's (relative)
			// z, as the CPU found it
			glm::vec4 Depths[c_MaxCascades] = {};
			uint32_t CascadeCount = 0;
			uint32_t CasterDepthsFromGPU = 0;        // 1: the nearest casters come from the GPU's culling instead of Depths[].w
			float MaxCasterDistance = 0.0f;          // How far beyond its sphere a cascade's depth range may reach toward the light
			uint32_t Reserved = 0;
		};
		static_assert(sizeof(CascadeFitConstants) == 64 + 2 * c_MaxCascades * 16 + 16);

		// The upper three rows of an affine world matrix, whose fourth row is (0, 0, 0, 1). Shaders transform points with
		// one dot product per row and derive the normal matrix from the rows (no inverse on the CPU).
		struct AffineTransform
		{
			glm::vec4 Rows[3];

			static AffineTransform FromMatrix(const glm::mat4& matrix)
			{
				AffineTransform transform;
				for (int row = 0; row < 3; row++)
					transform.Rows[row] = glm::vec4(matrix[0][row], matrix[1][row], matrix[2][row], matrix[3][row]);
				return transform;
			}

			glm::mat4 ToMatrix() const
			{
				glm::mat4 matrix(1.0f);
				for (int column = 0; column < 4; column++)
				{
					for (int row = 0; row < 3; row++)
						matrix[column][row] = Rows[row][column];
				}
				return matrix;
			}
		};
		static_assert(sizeof(AffineTransform) == 48);

		// One drawn submesh of a render proxy (RenderScene). The buffer of instances persists between frames; draws read
		// it through the frame's draw list, which holds an entry (MakeDrawEntry) per drawn instance.
		struct InstanceData
		{
			AffineTransform World;
			uint32_t MaterialIndex; // Material slot (RenderScene::GetMaterialHandle), index into the material buffer
			uint32_t EntityID;      // Entity identifier + 1 (0 = none)
			uint32_t Flags;         // c_Instance*
			// Posed instances (c_InstanceSkinned): the first joint matrix of the proxy's palette in the joint buffer
			// (RenderScene::GetPalette, uploaded where it changed), one per joint of the mesh's skin; 0 otherwise.
			uint32_t SkinPalette;
		};
		static_assert(sizeof(InstanceData) == 64);

		// A draw list entry (the u_DrawList the scene's vertex shaders read): the instance in the low c_DrawEntryInstanceBits, and
		// above them the level-of-detail cross-fade code of the draw (LODSelection::UpdateLODFade): 0 draws every pixel, 1 to
		// c_LODFadeFrames - 1 the level fading in (on the pixels whose LODSelection::GetLODFadeThreshold is below the code), the
		// same plus c_LODFadeOutgoing the level fading out (on the others). Render scenes hold at most c_MaxRenderInstances
		// instances.
		constexpr uint32_t c_DrawEntryInstanceBits = 27;
		constexpr uint32_t c_DrawEntryInstanceMask = (1u << c_DrawEntryInstanceBits) - 1;
		constexpr uint32_t c_MaxRenderInstances = 1u << c_DrawEntryInstanceBits;
		constexpr uint32_t c_LODFadeFrames = 16; // A fade's steps: the 4x4 dither's 16 thresholds
		constexpr uint32_t c_LODFadeOutgoing = 16;
		static_assert(c_LODFadeOutgoing + c_LODFadeFrames <= (1u << (32 - c_DrawEntryInstanceBits)));

		constexpr uint32_t MakeDrawEntry(uint32_t instance, uint32_t fadeCode)
		{
			return instance | (fadeCode << c_DrawEntryInstanceBits);
		}

		struct MaterialData
		{
			glm::vec4 BaseColor;
			glm::vec4 Emissive;
			float Metallic;
			float Roughness;
			float NormalScale;
			float OcclusionStrength;
			float AlphaCutoff;
			uint32_t Flags;
			// The maps: texture table indices (TextureTable), whose entries hold the bindless slot, the sampler and the grayscale bit.
			uint32_t BaseColorMap;
			uint32_t RoughnessMap;
			glm::vec4 UVTransform; // xy: tiling, zw: offset
			uint32_t NormalMap;
			uint32_t OcclusionMap;
			uint32_t EmissiveMap;
			uint32_t ClearcoatMap;
			float Clearcoat;           // 0 without a coat (c_MaterialClearcoat)
			float ClearcoatRoughness;
			float Transmission;        // 0 when not transmissive (c_MaterialTransmissive)
			float IOR;
			float Thickness;           // In the mesh's units
			uint32_t ClearcoatRoughnessMap;
			uint32_t ClearcoatNormalMap;
			uint32_t TransmissionMap;
			// rgb: what the volume absorbs per world unit (Beer's law: -ln(AttenuationColor) / AttenuationDistance; 0 absorbs
			// nothing), w: the dielectric's F0 from the IOR (MaterialGPU::GetDielectricF0).
			glm::vec4 Absorption;
			uint32_t MetallicMap;
			// The channel each map reads (MaterialChannel: 0 R, 1 G, 2 B, 3 A): roughness in bits 0-1, metallic in bits 2-3, occlusion
			// in bits 4-5 (c_MaterialChannel*Shift).
			uint32_t MapChannels;
			// c_MaterialBoxWorld: the material's entry in the renderer's camera offsets (the first rows of SceneRenderer's table of what
			// materials need per view, SRV 66; RenderSceneGPU::GetBoxWorldSlots); 0 otherwise.
			uint32_t ProjectionIndex;
			// c_MaterialRipples: the material's entry in the waves, c_RowCount rows each, behind those offsets
			// (FrameConstants::TimeParams.y, RenderSceneGPU::GetRipples); 0 otherwise.
			uint32_t RippleIndex;
		};
		static_assert(sizeof(MaterialData) == 160);

		// A box-world material's entry in a renderer's camera offsets (SRV 66): the fractions of a tile the camera's world position
		// lies at along each axis, at the material's tiling (MaterialGPU::GetBoxWorldOffset), worked out in double on the CPU so the
		// projection keeps its precision far from the origin: x of X at the tiling's u, y of Y at its v, z and w of Z at its u and v.
		using BoxWorldOffset = glm::vec4;

		// A wave of a rippling material (MaterialRipples::Build; behind the box-world offsets in SRV 66): x, y its wave vector along the
		// world's X and Z (radians per meter), z its height (meters), w its phase at the camera's place at the frame's time.
		using RippleWave = glm::vec4;

		// A light of the frame's light buffer (scene set SRV 2), u_LightShapes (SRV 57, LightShape) beside it by index. A rect
		// light's position is its face's center, its range is measured from the face, its color is its luminance (nits) times
		// its color, its direction is its face's normal and its SpotAngles are (0, 0, its shadow slot plus one, 0).
		struct LightData
		{
			glm::vec4 PositionRange; // xyz: camera-relative world position (as uploaded), w: range
			glm::vec4 Color;         // rgb: color * intensity, w: 1 / range^2
			glm::vec4 DirectionType; // xyz: direction the light travels, w: type
			// x: cos(inner), y: cos(outer), z: its shadow slot plus one (0: no shadow; LocalShadowData), w: the source radius in
			// meters (highlights only: LightRecord::Source.x)
			glm::vec4 SpotAngles;
		};
		static_assert(sizeof(LightData) == 64);

		// The face of the light buffer's light of the same index (Include/AreaLights.slang): zero for point and spot lights.
		// Directions are the same in world and camera-relative space (the view is rotation-only), so it is uploaded as recorded.
		struct LightShape
		{
			glm::vec4 AxisX;      // xyz: the face's unit X axis, w: its half width (meters)
			glm::vec4 AxisY;      // xyz: its unit Y axis (cross(AxisX, the normal)), w: its half height
			glm::vec4 Parameters; // x: 1 when two-sided, y: the face's area in m^2, zw: 0
		};
		static_assert(sizeof(LightShape) == 48);

		// A point, spot or rect light of a scene's render lights (RenderLights; mirrored by RenderSceneGPU), in world space: the
		// GPU culls the records into the light buffer (Scene/LightCull.comp and LightCompact.comp: LightData, camera-relative,
		// LightShape and LightBounds). A rect light's record (c_LightRect, AreaLights::MakeRecord) holds its face's center and
		// Range, its luminance times its color and 1 / Range^2, its normal, (0, 0, drawn, 0: the local shadows take point and spot
		// lights only), the sphere around its center of radius Range plus the face's half diagonal, (0, c_LightRecordTwoSided or
		// 0, 0, 0) and its axes.
		struct LightRecord
		{
			glm::vec4 PositionRange = glm::vec4(0.0f); // xyz: world position, w: range
			glm::vec4 Color = glm::vec4(0.0f);         // rgb: color * intensity, w: 1 / range^2
			glm::vec4 DirectionType = glm::vec4(0.0f); // xyz: direction the light travels, w: type
			// x: cos(inner), y: cos(outer), z: c_LightRecordDrawn or 0, w: c_LightRecordShadowed or 0
			glm::vec4 SpotAngles = glm::vec4(0.0f);
			glm::vec4 Bounds = glm::vec4(0.0f);        // xyz: world center, w: radius of the region it reaches
			// x: the source radius in meters (highlights only; the component's SourceRadius within [0, c_MaxSourceRadius]), y: a rect
			// light's c_LightRecordTwoSided or 0, zw: 0
			glm::vec4 Source = glm::vec4(0.0f);
			glm::vec4 AxisX = glm::vec4(0.0f);         // A rect light's LightShape::AxisX (0 for point and spot lights)
			glm::vec4 AxisY = glm::vec4(0.0f);         // A rect light's LightShape::AxisY
		};
		static_assert(sizeof(LightRecord) == 128);
		// LightRecord::SpotAngles.z of a light that is drawn (active, lit, with a range).
		constexpr float c_LightRecordDrawn = 1.0f;
		// LightRecord::SpotAngles.w of a drawn light that casts shadows (its component's CastShadows).
		constexpr float c_LightRecordShadowed = 1.0f;
		// LightRecord::Source.y of a rect light that shines from both faces.
		constexpr float c_LightRecordTwoSided = 1.0f;

		// A decal of a scene's render decals (RenderDecals; DecalComponent) as the forward pass's decal forms read it (scene set SRV 67,
		// Include/Decals.slang), in world space, so a frame's list does not depend on the camera: the box's coordinates of a world
		// position p are (dot(AxisX.xyz, d), dot(AxisY.xyz, d), dot(AxisZ.xyz, d)) with d = p - Center, each within [-0.5, 0.5] inside
		// it (the rows of the inverse of the entity's world matrix times its Size). Shaders take the center relative to the camera
		// as the vertices are (float, minus FrameConstants::CameraPosition), so a decal keeps its place on the surfaces it lies on
		// far from the origin.
		struct DecalData
		{
			glm::vec4 AxisX = glm::vec4(0.0f);  // xyz: the box's u per world meter (the first row), w: the center's world x
			glm::vec4 AxisY = glm::vec4(0.0f);  // xyz: the projection's depth per meter (its normal: the top face's), w: world y
			glm::vec4 AxisZ = glm::vec4(0.0f);  // xyz: the box's v per meter, w: world z
			// x: Opacity, y: the cosine where the normal fade starts (NormalFade), z: 1 / (EdgeFade / 2) (0: no edge fade), w: the
			// distance where the fade with distance ends (0: none)
			glm::vec4 Fades = glm::vec4(0.0f);
			// x: the material slot (u_Materials), y: c_Decal* flags, z: the distance where the fade with distance starts (as
			// float bits), w: 0
			glm::uvec4 Material = glm::uvec4(0u);
		};
		static_assert(sizeof(DecalData) == 80);
		// DecalData::Material.y: what the decal replaces (DecalComponent's Affects switches).
		constexpr uint32_t c_DecalAffectsColor = 1u;
		constexpr uint32_t c_DecalAffectsNormal = 2u;
		constexpr uint32_t c_DecalAffectsSurface = 4u;
		constexpr uint32_t c_DecalAffectsEmission = 8u;
		// The decals a light cluster lists at most (Scene/DecalClusters.comp; ST_DECALS_PER_CLUSTER): the topmost ones where more
		// reach it.
		constexpr uint32_t c_MaxDecalsPerCluster = 32;

		// Shadows of point and spot lights (SceneRenderer's local shadows): a spot light has one view of the lights' atlas, a point
		// light six (a cube's faces: +X, -X, +Y, -Y, +Z, -Z). RendererQualitySettings::MaxShadowedLocalLights is at most this many;
		// the atlas is the real ceiling (at 128-texel tiles with an eighth kept free, about 37, 149 and 597 point lights in a
		// 2048, 4096 and 8192 atlas, six times as many spot lights). The buffers grow with the lights and views a frame has.
		constexpr uint32_t c_MaxShadowedLocalLights = 4096;
		constexpr uint32_t c_LocalShadowFaces = 6;
		// A shadowed light as the shaders read it (u_LocalShadows, Include/LocalShadows.slang), by its shadow slot: the shadow
		// pass draws view `slot * c_LocalShadowFaces + face` with its matrix, the forward pass samples the views' tiles.
		struct LocalShadowData
		{
			glm::mat4 ViewProjection[c_LocalShadowFaces]; // Camera-relative world space to the view's clip space (reversed-Z)
			// Per view: xy its tile's corner and z its size in atlas UV, w the world size of a texel at unit depth along the view
			// (2 tan(half its field of view) / its tile's texels)
			glm::vec4 Tiles[c_LocalShadowFaces];
			// x: depth bias, y: normal bias (texels of the light's tiles), z: filter radius (texels), w: strength (0: unshadowed,
			// 1: full shadow; between while it fades)
			glm::vec4 Parameters;
			glm::vec4 Light; // xyz: the light's camera-relative position, w: 1 for a point light (six views), 0 for a spot light
			// The soft filter (RendererQualitySettings::LocalShadowSoftness LightSize, Include/LocalShadows.slang): x the light's
			// SourceRadius (meters; 0: the fixed filter of Parameters.z's radius), y the most its penumbra's radius may be, as a
			// share of a view's tile (c_LocalShadowSoftReach), z its wide filter's taps, w the layer plus one of its screen-space
			// mask (Effects/LocalScreenShadows.frag), which opaque surfaces read (0: none, they take the fixed filter). Zero until
			// every view of the light holds content drawn for it (with its guard band and depth ranges).
			glm::vec4 Penumbra;
		};
		static_assert(sizeof(LocalShadowData) == c_LocalShadowFaces * 64 + c_LocalShadowFaces * 16 + 3 * 16);
		// Point and spot lights' soft shadows (Include/LocalShadows.slang) reach this share of a view's tile beyond what the view
		// covers on every side, which the view's guard band holds (as c_AreaShadowReach does for rect lights), so a penumbra crosses
		// a cube face's seam without a step; wider penumbrae are clamped to it.
		constexpr float c_LocalShadowSoftReach = 0.125f;
		// Opaque surfaces take soft point and spot lights' shadows from screen-space masks, as the sun's and rect lights'
		// (Effects/LocalScreenShadows.frag, a layer of the area shadow masks' array each, after the rect lights'): at most this
		// many such lights in view, the most important; the others keep the fixed filter there, and a light that gains or
		// loses a mask changes between the filters over a fade (SceneRenderer::AssignSoftShadowMasks).
		constexpr uint32_t c_MaxSoftLocalShadowMasks = 8;
		// The soft lights' masks are evaluated and blurred at half resolution, each pixel standing for the full-resolution pixel
		// at this many times its coordinates (Effects/LocalScreenShadows.frag's c_Stride, which changes with it), then brought to
		// full resolution by Effects/LocalScreenShadowsUpsample.frag.
		constexpr uint32_t c_SoftShadowMaskStride = 2;
		// Effects/LocalScreenShadows.frag: the soft point or spot light whose mask a pass draws.
		struct LocalShadowMaskParameters
		{
			glm::vec4 Light;  // xyz: the light's camera-relative position, w: its range
			glm::vec4 Filter; // x: its shadow slot, y: the soft filter's share (0: the fixed filter, 1: the soft one), zw: 0
		};
		static_assert(sizeof(LocalShadowMaskParameters) == 32);

		// Rect lights' shadows (Include/AreaShadows.slang): six views at the face's center as a point light's, filtered with the
		// light's own size. The filter reaches this share of a view's tile beyond what the view covers on every side, which the
		// view's guard band holds, so that a penumbra crosses a cube face's seam without a step; wider penumbrae are clamped to
		// it. A rect light's LocalShadowData::Parameters.z is its filter's taps, not a radius.
		constexpr float c_AreaShadowReach = 0.125f;
		// A rect light's penumbrae take this many taps per tap of RendererQualitySettings::ShadowFilterQuality (the sun's): they are
		// much wider than the sun's, and their grain moves with the screen as the camera does.
		constexpr uint32_t c_AreaShadowTapsPerFilterTap = 2;
		// Opaque surfaces take rect lights' shadows from screen-space masks, as the sun's (Effects/AreaScreenShadows.frag, one
		// layer of an R8 array each): at most this many shadowed rect lights in view, the most important; more fade out by the
		// ranking's margin, so no light switches its filter.
		constexpr uint32_t c_MaxAreaShadowMasks = 4;
		// The GPU-driven path's table of shadow slots by light record (Scene/LightCompact.comp's u_LightShadowSlots) holds a rect
		// light's mask layer plus one from this bit on, below it the slot plus one (slots stay far below 2^24).
		constexpr uint32_t c_LightShadowSlotMaskShift = 24;
		static_assert(c_MaxShadowedLocalLights < (1u << c_LightShadowSlotMaskShift));
		// The local shadow atlas's depth ranges for rect lights' tiles (Scene/LocalShadowRanges.comp): levels of cells of
		// c_ShadowRangeCellTexels << level texels, as many as cells of at most an eighth of the largest tile take (a tile's
		// lookups take no level of cells larger than an eighth of it, so a cell never holds two tiles).
		constexpr uint32_t c_LocalShadowRangeMinTileShare = 8;

		// Scene/LocalShadowRanges.comp: one level of the ranges of the frame's drawn rect light tiles (u_Tiles: x, y, size, 0
		// in atlas texels).
		struct LocalShadowRangeParameters
		{
			glm::uvec2 SourceSize;      // The level below's texels (level 0: the atlas's)
			uint32_t Level;
			uint32_t TileCount;
			uint32_t CellTexels;        // c_ShadowRangeCellTexels << Level
			uint32_t Reserved[3];
		};
		static_assert(sizeof(LocalShadowRangeParameters) == 32);

		// Effects/AreaScreenShadows.frag: the rect light whose mask a pass draws, camera-relative (Include/AreaLights.slang's
		// AreaLight, the half sizes in the axes).
		struct AreaShadowMaskParameters
		{
			glm::vec4 Center; // xyz: the face's center, w: 1 when two-sided
			glm::vec4 AxisX;  // xyz: the half axis along its width
			glm::vec4 AxisY;  // xyz: the half axis along its height
			glm::vec4 Normal; // xyz: the way it shines, w: its shadow slot
		};
		static_assert(sizeof(AreaShadowMaskParameters) == 64);

		// Reflection probes (ReflectionProbeComponent; Include/ReflectionProbes.slang): a renderer keeps at most this many in
		// view, each capture converted into a slot of its cube array (a prefiltered cube, one level per roughness step,
		// RendererQualitySettings::ReflectionProbeResolution texels across: 128 or 256) and its irradiance into the slot's cube of
		// the irradiance cube array.
		constexpr uint32_t c_MaxReflectionProbes = 16;
		constexpr uint32_t c_ReflectionProbeMipCount = 6; // Roughness 0, 0.2, ... 1.0, as the sky's prefiltered map
		// The levels of a cube's whole chain down to 1 texel (the scratch cube a capture is converted through): 8 at 128.
		constexpr uint32_t GetReflectionProbeMipChain(uint32_t size)
		{
			uint32_t count = 1;
			while (size > 1)
			{
				size >>= 1;
				count++;
			}
			return count;
		}
		// The texels across a slot's irradiance cube (IBL/ProbeIrradiance.comp, quadratic B-spline coefficients). Odd, so that a
		// texel's center lies on each of the six axes, which walls, floors and ceilings face: those read the brute-force
		// integral itself (16 read 12% over on an axis beside a window's edge). 13.5 KiB a slot.
		constexpr uint32_t c_ReflectionProbeIrradianceSize = 17;
		static_assert(c_ReflectionProbeIrradianceSize % 2 == 1, "A texel's center must lie on each axis");
		// A room probe's light by place (ReflectionProbeComponent::RoomLight; Include/ReflectionProbes.slang's GetRoomLight): the
		// points across its box, along the box's axes, and the directions each holds light for. A room is lower than it is wide.
		// The renderer's volume holds the slots of c_MaxReflectionProbes behind each other along its depth: 256 texels, what
		// every device allows. One more row along Y holds the box's center's light. 108 KiB a slot.
		constexpr glm::uvec3 c_RoomLightGrid = glm::uvec3(16, 8, 16);
		constexpr uint32_t c_RoomLightRows = c_RoomLightGrid.y + 1;
		constexpr uint32_t c_RoomLightAxes = 6;
		// The baked texture: the axes side by side, the layers along the box's Z under each other, then the center's layer.
		constexpr uint32_t c_RoomLightWidth = c_RoomLightGrid.x * c_RoomLightAxes;
		constexpr uint32_t c_RoomLightHeight = c_RoomLightGrid.y * (c_RoomLightGrid.z + 1);
		// A probe in view as the forward pass reads it, in the frame's list (strongest first: priority, then the smaller box).
		struct ReflectionProbeData
		{
			glm::vec4 CenterBlend; // xyz: the box's camera-relative center (where it was captured), w: its blend distance (meters)
			// The box's unit axes in world space, w: its half extent along each (meters)
			glm::vec4 AxisX;
			glm::vec4 AxisY;
			glm::vec4 AxisZ;
			glm::vec4 Parameters; // x: intensity, y: 1 for box-projected lookups, z: its slot of the cube array, w: 1 for a room lit by place
		};
		static_assert(sizeof(ReflectionProbeData) == 5 * 16);
		// The probe buffer (scene set SRV 10): the frame's list, written by the CPU every frame.
		struct ReflectionProbeBuffer
		{
			// x: probes in the list, y: the irradiance cubes' texels across, z: the rooms' light's width and (from bit 16) height, w: its depth
			glm::uvec4 Counts;
			ReflectionProbeData Probes[c_MaxReflectionProbes];
		};
		static_assert(sizeof(ReflectionProbeBuffer) == 16 + c_MaxReflectionProbes * 80);
		// The scene's rooms (RoomList; Include/Rooms.slang): the boxes the outdoor haze and fog do not enter, the nearest to the
		// camera when there are more.
		constexpr uint32_t c_MaxRooms = 32;
		// A camera-relative point (w 1) times a row: where it lies between the box's two faces along the row's axis, -1 to 1.
		struct RoomData
		{
			glm::vec4 Rows[3];
		};
		static_assert(sizeof(RoomData) == 48);
		// The room buffer (scene set SRV 86), written and read only in frames whose scene has a room (FrameConstants::SkyParams.z).
		struct RoomBuffer
		{
			glm::uvec4 Counts; // x: rooms in the list
			glm::vec4 ScreenBounds; // UVs of the image the rooms lie in (RoomList::GetScreenBounds): rays through the rest cross none
			RoomData Rooms[c_MaxRooms];
		};
		static_assert(sizeof(RoomBuffer) == 32 + c_MaxRooms * 48);
		// IBL/ProbeIrradiance.comp: integrates a slot's capture (a level of its cube, SourceSize texels across) into the slot's
		// irradiance cube (OutputSize texels across; the pass writes the slot's six layers of the irradiance cube array).
		struct ProbeIrradianceParameters
		{
			uint32_t SourceSize = 0;
			uint32_t OutputSize = 0;
			uint32_t Padding[2] = {};
		};
		static_assert(sizeof(ProbeIrradianceParameters) == 16);

		// IBL/RoomLight.comp: a baked light by place into its slot of the volume.
		struct RoomLightParameters
		{
			glm::uvec4 GridSlot = glm::uvec4(0); // xyz: c_RoomLightGrid, w: the slot
		};
		static_assert(sizeof(RoomLightParameters) == 16);

		// The push constants of the GPU's light culling passes (Include/Lights.slang).
		struct LightCullParameters
		{
			glm::vec4 Planes[6] = {};   // The view frustum in camera-relative space, inward (Frustum::GetPlanes)
			uint32_t RecordCount = 0;   // Light records of the scene's GPU copy
			uint32_t GroupCount = 0;    // Work groups of c_LightGroupSize records
			uint32_t Padding[2] = {};
		};
		static_assert(sizeof(LightCullParameters) == 112);
		constexpr uint32_t c_LightGroupSize = 64; // ST_LIGHT_GROUP_SIZE

		// Bounding sphere of a light's influence in view space, input of the light cluster assignment.
		struct LightBounds
		{
			glm::vec4 CenterRadius; // xyz: view-space center, w: radius
		};
		static_assert(sizeof(LightBounds) == 16);

		// The view-space box that holds a decal's box (Scene/DecalClusters.comp), parallel to the frame's DecalData.
		struct DecalBounds
		{
			glm::vec4 Center;  // xyz: view-space center
			glm::vec4 Extents; // xyz: half extents along the view's axes
		};
		static_assert(sizeof(DecalBounds) == 32);

		// Push constants shared by the image-based lighting compute shaders.
		struct IBLParameters
		{
			uint32_t OutputSize;
			uint32_t SourceSize;
			float Roughness;
			uint32_t SampleCount;
		};

		// IBL/ProceduralSky.comp: what the procedural environment cube is computed from. The renderer compares it with the
		// parameters of the current cube and regenerates the cube only when they differ.
		struct ProceduralSkyParameters
		{
			glm::vec4 ZenithColor;  // rgb: linear radiance straight up
			glm::vec4 HorizonColor; // rgb: linear radiance at the horizon
			glm::vec4 GroundColor;  // rgb: linear radiance below the horizon
			glm::vec4 SunDirection; // xyz: unit direction toward the sun, w: angular radius of its disk in radians
			glm::vec4 SunRadiance;  // rgb: linear radiance of the disk
			glm::uvec4 Size;        // x: face size of the cube in texels

			bool operator==(const ProceduralSkyParameters&) const = default;
		};
		static_assert(sizeof(ProceduralSkyParameters) == 96);

		// IBL/Atmosphere*.comp (Include/AtmospherePass.slang): the atmosphere's medium (Atmosphere::GetMedium), the sun and the
		// viewer the tables are computed for.
		struct AtmosphereConstants
		{
			glm::vec4 RayleighScattering; // rgb: per kilometer
			glm::vec4 MieScattering;
			glm::vec4 MieExtinction;
			glm::vec4 OzoneAbsorption;
			glm::vec4 GroundAlbedo;       // rgb
			glm::vec4 SunDirection;       // xyz: toward the sun
			glm::vec4 SunColor;           // rgb: the sun's color over its largest component
			glm::vec4 Viewer;             // x: the viewer's distance from the planet's center (km)
		};
		static_assert(sizeof(AtmosphereConstants) == 8 * 16);

		struct AtmospherePassParameters
		{
			uint32_t FirstFace; // IBL/AtmosphereCube.comp: the cube face of the dispatch's first layer
			uint32_t FaceSize;
			uint32_t Padding0;
			uint32_t Padding1;
		};
		static_assert(sizeof(AtmospherePassParameters) == 16);

		// Aerial perspective's volume (IBL/AtmosphereAerial.comp): columns across the screen each way, and depth slices (the
		// texture holds two slabs of them: the in-scattered light, then the transmittance).
		constexpr uint32_t c_AerialSize = 32;
		constexpr uint32_t c_AerialSlices = 32;
		constexpr float c_AerialMaxDistance = 32000.0f; // Meters: the volume reaches at most this far (or the camera's far plane)
		// IBL/AtmosphereAerial.comp's push constants: the view rays through the screen's corners, unjittered, in camera-relative
		// world space (not normalized: they interpolate linearly across the screen), and what the march needs.
		struct AerialPerspectiveParameters
		{
			glm::vec4 RayTopLeft;     // w: the volume's far distance D (meters)
			glm::vec4 RayTopRight;    // w: the distance scale
			glm::vec4 RayBottomLeft;  // w: the viewer's distance from the planet's center (km): bottom radius + clamp(camera y, 0, 20 km)
			glm::vec4 RayBottomRight; // w: unused
		};
		static_assert(sizeof(AerialPerspectiveParameters) == 64);

		// Effects/GTAO.comp's, Effects/AODepthMips.comp's and Effects/AODenoise.comp's push constants.
		struct AOParameters
		{
			float Radius;            // Meters (PostProcessComponent::AmbientOcclusionRadius, clamped to [0.01, 10])
			float Intensity;         // Exponent of the visibility ([0, 8])
			uint32_t SliceCount;     // The quality's (RendererQuality::GetAmbientOcclusionSamples)
			uint32_t StepsPerSide;
			float MinRadiusPixels;   // max(c_AOMinRadiusFraction * viewport height, 1.5): the radius on screen at least...
			float MaxRadiusPixels;   // ...and at most c_AOMaxRadiusFraction * viewport height
			float ThinOccluderDecay; // 1 - 0.9^(6 / StepsPerSide): how far a horizon relaxes toward a lower sample per step
			float DepthTexelFraction; // c_AODepthTexelFraction
			// c_AODepthLevels - 1. The shader could hold both constants itself, but NVIDIA's driver then keeps a slower pipeline: with
			// the last level a parameter it optimizes the pipeline within seconds, and the walk of the First Person sample costs 0.85
			// to 0.95 ms at 3840x2160 and High instead of 1.18 (RTX 5090, driver 621.01, 2026-12-24).
			uint32_t LastDepthLevel;
			float MostVisibility; // The most a pixel writes before the denoiser: 1, or above it where the denoiser holds the mean to 1
		};
		static_assert(sizeof(AOParameters) == 40);
		// Ambient occlusion's radius on screen, as fractions of the viewport's height: a far surface keeps at least 0.3% (6.5
		// pixels at 2160 rows: distant creases keep a line), a near one at most 12% (259 pixels at 2160 rows; 0.6.0 capped it at
		// 256 pixels at every size), so its cost and look do not depend on the resolution.
		constexpr float c_AOMinRadiusFraction = 0.003f;
		constexpr float c_AOMaxRadiusFraction = 0.12f;
		constexpr float c_AOMinRadiusPixels = 1.5f;
		// The levels of the depth GTAO's samples read at High and Ultra (Effects/AODepthMips.comp: the full depth and two coarser
		// ones), and the pixels each way a group of its dispatch covers, to whole multiples of which its size is rounded up.
		constexpr uint32_t c_AODepthLevels = 3;
		constexpr uint32_t c_AODepthGroupSize = 16;
		// A sample's texel of those levels is at most this fraction of its distance from the pixel: level 1 begins 64 pixels away
		// and level 2 at 128, so of the largest radius (259 pixels at 2160 rows) the first half of the steps keeps the full depth,
		// and with it the creases and the thin things near a pixel. A larger fraction is a little faster, but thin things'
		// occlusion flickers more in motion (Docs/DeveloperGuide.md, "Ambient occlusion").
		constexpr float c_AODepthTexelFraction = 1.0f / 32.0f;
		// Whether a view of this many rows has samples far enough from their pixel to read a coarser level (from 523 rows): the
		// farthest lies at the largest radius, and at most the 1.3 pixels that GTAO.comp keeps from the pixel itself beyond it.
		constexpr bool ReachesAODepthLevels(uint32_t viewportHeight)
		{
			return (c_AOMaxRadiusFraction * static_cast<float>(viewportHeight) + 1.3f) * c_AODepthTexelFraction >= 2.0f;
		}
		// The size of the levels' texture for a viewport, and its bytes (R32F).
		constexpr glm::uvec2 GetAODepthSize(glm::uvec2 viewport)
		{
			return (viewport + (c_AODepthGroupSize - 1)) / c_AODepthGroupSize * c_AODepthGroupSize;
		}
		constexpr uint64_t GetAODepthBytes(glm::uvec2 viewport)
		{
			const glm::uvec2 size = GetAODepthSize(viewport);
			uint64_t texels = 0;
			for (uint32_t level = 0; level < c_AODepthLevels; level++)
				texels += static_cast<uint64_t>(size.x >> level) * (size.y >> level);
			return texels * 4;
		}

		// Effects/ScreenSpaceReflections.comp: the trace of a frame's screen-space reflections.
		struct ScreenReflectionParameters
		{
			float Intensity;    // PostProcessComponent::ScreenSpaceReflectionsIntensity: the confidence's scale
			float MaxRoughness; // PostProcessComponent::ScreenSpaceReflectionsMaxRoughness: rougher surfaces reflect nothing
			float HistoryScale; // The frame's pre-exposure over the TAA history's (what the trace fetches is the previous frame)
			uint32_t Frame;     // The TAA history's frame count: which pixel of each 2x2 block traces, and the steps' offset
		};
		static_assert(sizeof(ScreenReflectionParameters) == 16);

		// Pixels a side of a texel of the nearest depths the spatial march asks before a pixel's own (Effects/ReflectionNearestDepth.comp;
		// c_NearestDepthCell in Include/ScreenReflectionDepth.slang).
		constexpr uint32_t c_ReflectionNearestDepthCell = 8;
		// The size of their texture: every pixel of the viewport has a cell, and its edges may cut the last ones.
		constexpr glm::uvec2 GetReflectionNearestDepthSize(glm::uvec2 viewport)
		{
			return (viewport + (c_ReflectionNearestDepthCell - 1)) / c_ReflectionNearestDepthCell;
		}

		// Effects/ScreenSpaceReflectionsSpatial.comp's push constants (RendererQualitySettings::Reflections Spatial, SpatialHigh).
		struct SpatialReflectionParameters
		{
			float Intensity;        // As ScreenReflectionParameters'
			float MaxRoughness;
			float HistoryScale;     // The frame's pre-exposure over the previous frame's color copy's
			uint32_t Steps;         // Steps of the march along the ray (RendererQuality::GetScreenReflectionSteps)
			uint32_t RefineSteps;   // Bisections of a hit
			uint32_t ColorLevels;   // Levels of the half-resolution color copy
			uint32_t MaxCandidates = 1; // Refined candidates a ray may reject before it finds nothing
			uint32_t FetchAll = 0;      // 1: every step's depth is fetched, whatever the nearest depth around it says
		};
		static_assert(sizeof(SpatialReflectionParameters) == 32);

		// Effects/TracedReflections.comp's and ReflectionGather.comp's push constants (Include/TracedReflections.slang mirrors it).
		struct TracedReflectionParameters
		{
			float Intensity;
			float MaxRoughness;
			float RoughnessFade;
			float Reach;
			uint32_t LightFlags;
			uint32_t MaxLamps;
			uint32_t ShadowedLamps;
			float LevelError;
		};
		static_assert(sizeof(TracedReflectionParameters) == 32);

		// The planes a frame shows on its surfaces (Effects/PlanarSurfaces.comp; Include/PlanarSurfaces.slang mirrors both).
		constexpr uint32_t c_MaxPlanarSurfaces = 4;
		struct PlanarSurfaceData
		{
			glm::mat4 ViewProjection;        // A position relative to the view's camera to the clip space of the mirrored picture
			glm::mat4 InverseViewProjection; // And back
			glm::vec4 Plane;  // xyz: the unit normal, w: the camera's signed distance
			glm::vec4 RowX;   // A camera-relative point (w 1) times it: between two opposite edges of the rectangle, -1 to 1
			glm::vec4 RowZ;
			glm::vec4 Limits; // PlanarReflectionComponent's x: BlendDistance, y: Thickness, z: MaxRoughness, w: Distortion
			glm::vec4 Size;   // xy: the picture's texels, zw: 1 / size
			glm::vec4 Shown;  // x: PlanarReflection::Fade, y: 1 when the picture has motion vectors that say where it was a frame ago,
			                  // z: the levels of the blurred picture (0: none)
			// Of a picture with motion vectors: a position by the plane (relative to this frame's camera) to the clip space of the
			// previous frame's view, by where the plane was then, and that frame's camera seen from the plane as it is.
			glm::mat4 PreviousViewProjection;
			glm::vec4 PreviousCamera;
		};
		static_assert(sizeof(PlanarSurfaceData) == 304);
		struct PlanarSurfaceBuffer
		{
			glm::uvec4 Counts = glm::uvec4(0u); // x: the planes, the most important last
			PlanarSurfaceData Planes[c_MaxPlanarSurfaces];
		};
		static_assert(sizeof(PlanarSurfaceBuffer) == 16 + c_MaxPlanarSurfaces * sizeof(PlanarSurfaceData));
		constexpr float c_NoReflectedMotion = 1000.0f; // Include/PlanarMotion.slang's ST_NO_REFLECTED_MOTION
		// Effects/PlanarPicture.comp's push constants.
		struct PlanarPictureParameters
		{
			uint32_t Plane; // Of PlanarSurfaceBuffer::Planes
		};

		// Overlay/Grid.frag
		struct GridParameters
		{
			glm::vec4 MinorColor;
			glm::vec4 MajorColor;
			glm::vec4 AxisUColor; // The plane's first axis (SceneGridPlane)
			glm::vec4 AxisVColor; // Its second axis
			float Spacing;
			float MajorEvery;
			float FadeDistance; // 0: no fade with distance
			float Plane;        // SceneGridPlane as a float: 0 XZ, 1 XY, 2 YZ; plus 4 behind the scene (GridBehindScene)
		};
		static_assert(sizeof(GridParameters) == 80);

		// Overlay/Outline.frag
		struct OutlineParameters
		{
			glm::vec4 Color;
			int32_t Width;
			uint32_t SelectedCount;
			uint32_t Padding0;
			uint32_t Padding1;
		};
		static_assert(sizeof(OutlineParameters) == 32);

		// Overlay/StatusTint.frag
		struct StatusTintParameters
		{
			uint32_t Count; // Entries of the tint buffer
			uint32_t Padding0;
			uint32_t Padding1;
			uint32_t Padding2;
		};
		static_assert(sizeof(StatusTintParameters) == 16);

		// Overlay/Text.vert
		struct TextParameters
		{
			glm::vec2 ViewportSize;
			uint32_t ScreenSpace; // 1: positions are pixels (+Y down), 0: world space
			uint32_t Padding;
		};
		static_assert(sizeof(TextParameters) == 16);

		// PostProcess/TAA.comp: how the frame's image and the temporal history are blended (TemporalAntiAliasingSettings).
		struct TemporalParameters
		{
			float CurrentWeight;     // 1 / the frames the history holds with this one (1: the history is not read)
			float MinWeight;         // The current frame's least weight: 1 / HistoryFrames
			float MotionWeightScale; // The current frame's weight per pixel of motion...
			float MaxMotionWeight;   // ...up to this
			// The frame's pre-exposure over the history's (a power of two, exact): the history is brought to the frame's scale.
			float HistoryScale;
			float InversePreExposure; // 1 / the frame's pre-exposure: the luminance weights are of exposed values
			uint32_t ClampMode;       // TemporalHistoryClamp
			float ClipWidth;          // Variance clipping's half width, in standard deviations
			float TransparentWeight;  // The current frame's least weight under blended transparent surfaces; 0 = off
			float DisocclusionThreshold; // A surface nearer by this fraction of the distance in the previous frame covered the pixel; 0 = off
			float PreviousDepthOffset;   // dot(camera position - the previous camera's, PreviousForward)
			float ResampleWeight;        // The current frame's least weight halfway between the history's texels; 0 = off
			glm::vec4 PreviousForward;   // xyz: the previous camera's forward; w: the depth scale of the rejection's margin
			// 1 when effects wrote the reactive mask this frame (SceneEffectFrame's TranslucentFramebuffer): the current frame
			// weighs at least the mask's value. 0: the mask is not read.
			uint32_t ReactiveMask;
			uint32_t Padding[3];
		};
		static_assert(sizeof(TemporalParameters) == 80 && offsetof(TemporalParameters, PreviousForward) == 48 && offsetof(TemporalParameters, ReactiveMask) == 64);
		// The history's alpha holds the pixel's signed view distance within this (the largest half float), the sky's.
		constexpr float c_TemporalSkyDistance = 65504.0f;

		// Scene/MotionCopy.comp: copies the listed elements of a buffer into a renderer's motion history.
		struct MotionCopyParameters
		{
			uint32_t First;       // The dispatch's first list entry
			uint32_t Count;       // List entries in all
			uint32_t StrideWords; // 32-bit words per element
			uint32_t ListOffset;  // The list's first entry in the list buffer
		};
		static_assert(sizeof(MotionCopyParameters) == 16);

		// The shadows debug view (SceneRenderOptions::ShowShadowView, Include/ShadowView.slang): screen pixels per shadow texel,
		// binned per cascade in eighths of a stop over [2^c_ShadowViewMinStops, 2^(c_ShadowViewMinStops + c_ShadowViewBins / 8)):
		// bin b covers [2^(b / 8 - 4), 2^((b + 1) / 8 - 4)), and ratios outside the range count in the first or last bin.
		constexpr uint32_t c_ShadowViewBins = 64;
		constexpr uint32_t c_ShadowViewBinsPerStop = 8;
		constexpr int32_t c_ShadowViewMinStops = -4;

		// Overlay/ShadowView.frag: the ramp's colors at 1 (or fewer), 2 and 4 (or more) screen pixels per shadow texel.
		struct ShadowViewParameters
		{
			glm::vec4 Colors[3];
		};
		static_assert(sizeof(ShadowViewParameters) == 48);

		// Debug/ShadowViewStats.comp's result: per cascade the receiver pixels of each bin, and the frame's surface pixels
		// (anything drawn: receivers in a cascade and those outside every one), sky pixels (nothing drawn) and surface pixels
		// outside every cascade.
		struct ShadowViewCounts
		{
			uint32_t Bins[c_MaxCascades][c_ShadowViewBins];
			uint32_t SurfacePixels;
			uint32_t SkyPixels;
			uint32_t UncoveredPixels;
			uint32_t Reserved;
		};
		static_assert(sizeof(ShadowViewCounts) == c_MaxCascades * c_ShadowViewBins * 4 + 16);

		// The sun shadow cascades' depth ranges (Scene/ShadowRanges.comp, Include/Shadows.slang): levels of cells of
		// c_ShadowRangeCellTexels << level shadow texels each way, the nearest and farthest depth of each packed in 16 bits.
		constexpr uint32_t c_ShadowRangeLevels = 3;
		constexpr uint32_t c_ShadowRangeCellTexels = 4;

		// Scene/ShadowRanges.comp: one level's sizes, and the cascade layers it builds (the others keep their ranges).
		struct ShadowRangeParameters
		{
			glm::uvec2 SourceSize;
			glm::uvec2 DestinationSize;
			uint32_t LayerMask;
			uint32_t Reserved[3];
		};
		static_assert(sizeof(ShadowRangeParameters) == 32);

		// Effects/ContactShadows.frag: the sun's contact shadows (the pass does not run while ContactSteps is 0).
		struct ScreenShadowParameters
		{
			float ContactLength;         // Meters toward the sun
			uint32_t ContactSteps;
			float ContactMaxPixels;      // The march's longest reach on screen
			float ContactFadeStart;      // View distances over which contact shadows fade out
			float ContactFadeEnd;
			float ContactThickness;      // Meters behind a surface that still occlude...
			float ContactThicknessScale; // ...plus this much per meter of view distance
			uint32_t Reserved;
		};
		static_assert(sizeof(ScreenShadowParameters) == 32);

		// Effects/ScreenShadowsBlur.frag: one direction of the mask's blur.
		struct ScreenShadowBlurParameters
		{
			int32_t DirectionX;
			int32_t DirectionY;
			float PlaneTolerance; // How far from a pixel's plane a tap may lie, as a fraction of its view distance
			// Full-resolution pixels per pixel of the blurred mask (0 and 1: the same resolution; c_SoftShadowMaskStride for the
			// soft point and spot lights' half-resolution masks)
			uint32_t Stride;
		};
		static_assert(sizeof(ScreenShadowBlurParameters) == 16);

		// The lighting debug views' statistics (Effects/LightingViewStats.comp; SceneRenderer::GetLightingViewStats): histograms of
		// a frame's EV100 (log2 of its luminance in nits, plus 3) in quarter-EV bins from c_LightingViewMinEV100 on, and of the
		// value views' values (occlusion, the albedo's luminance) in bins of 1/64 over [0, 1].
		constexpr uint32_t c_LightingViewEVBins = 128;
		constexpr float c_LightingViewMinEV100 = -8.0f;
		constexpr float c_LightingViewBinsPerEV = 4.0f;
		constexpr uint32_t c_LightingViewValueBins = 64;
		// The albedo view marks base colors whose luminance lies outside [c_AlbedoLow, c_AlbedoHigh]: darker than charcoal or
		// brighter than fresh snow, which no measured material is.
		constexpr float c_AlbedoLow = 0.03f;
		constexpr float c_AlbedoHigh = 0.85f;
		// Effects/LightingViewStats.comp's output, cleared before each dispatch (one 32-bit word per entry; Include/LightingView.slang
		// names the offsets).
		struct LightingViewStatsData
		{
			uint32_t SurfaceEV[c_LightingViewEVBins];    // Pixels with a surface (a depth was drawn)
			uint32_t BackgroundEV[c_LightingViewEVBins]; // The others (the sky or the clear color)
			uint32_t Value[c_LightingViewValueBins];     // Surface pixels of the value views
			uint32_t SurfacePixels;
			uint32_t BackgroundPixels;
			uint32_t BelowRange; // Albedo: surface pixels below c_AlbedoLow
			uint32_t AboveRange; // Albedo: surface pixels above c_AlbedoHigh
			// rgb: the sky's light on a horizontal surface over pi: the irradiance map at +Y times EnvironmentParams.x, or the
			// constant ambient without an environment
			glm::vec4 SkyIrradiance;
		};
		static_assert(sizeof(LightingViewStatsData) == (2 * c_LightingViewEVBins + c_LightingViewValueBins + 4) * 4 + 16);
		constexpr uint32_t c_LightingViewLuminanceColors = 12;
		// Push constants (b1) of Overlay/LightingView.frag and Effects/LightingViewStats.comp.
		struct LightingViewParameters
		{
			uint32_t View;             // SceneLightingView
			float InversePreExposure;  // 1 / the frame's pre-exposure (TemporalParams.y): the HDR target holds luminance times it
			float LuminanceFirstEV100; // The luminance view's first band's lower edge
			uint32_t ClusterCapacity;  // The lights a cluster lists at most (FrameConstants::ClusterGrid.w): the clusters view's counts
			uint32_t LuminanceColors[c_LightingViewLuminanceColors]; // RGBA8, sRGB, packed (red in the low byte)
			uint32_t AlbedoLow;
			uint32_t AlbedoHigh;
			uint32_t Background;
			uint32_t Padding1;
		};
		static_assert(sizeof(LightingViewParameters) == 80);

		// Global illumination: world-space radiance cascades over a voxel clipmap (Renderer/GlobalIlluminationLayout.h,
		// VoxelClipmap.h; Docs/DeveloperGuide.md, "Global illumination"). Include/GlobalIllumination.slang mirrors them as ST_GI_*.
		constexpr uint32_t c_GIScrollVoxels = 4;        // A level's window moves in steps of this many voxels: fewer, larger slabs
		constexpr uint32_t c_GILevelGuardVoxels = 2;    // A level is never sampled this close to its window's (or valid box's) faces
		constexpr uint32_t c_GILevelBlendVoxels = 2;    // Samples blend into the next level over this many voxels (by distance from the camera)
		// At High the finest level's window (and its weights) is centered this far below the camera (meters, two scroll steps):
		// floors and what rests on them lie below the eye, and a camera at the middle of a 5.5 m room left the floor's contacts to
		// level 1's coarser voxels, closed under a sphere's overhang (the Cornell box). Low's finest level, at full weight only
		// 1.6 m up and down, stays centered: a drop would hand a room's ceiling 1.5 m above the eye to its 0.4 m voxels.
		constexpr float c_GIFinestLevelDrop = 0.8f;
		constexpr uint32_t c_GIRegionBrick = 4;         // Changed boxes snap outward to bricks of this many voxels
		constexpr uint32_t c_GIMaxRegionVoxels = 64;    // A region is at most this many voxels a side (slabs and windows are cut so)
		// Windows are addressed from an anchor (a multiple of c_GIAnchorVoxels voxels), kept while the camera stays within
		// c_GIAnchorMeters of it: what voxelizes relative to the same anchor gives the same voxels whatever the camera.
		constexpr int64_t c_GIAnchorVoxels = 1024;
		constexpr double c_GIAnchorMeters = 1000.0;
		constexpr uint32_t c_GIMaxVoxelLevels = 4;
		// Voxelization (VoxelClipmap, GI/Voxel*.comp): what a frame voxelizes, within its budget of triangles.
		constexpr uint32_t c_GIVoxelizeTrianglesPerFrame = 500000; // Guess: the voxelization's share of the stage at most 0.5 ms on the 5090
		constexpr uint32_t c_GIVoxelizeTrianglesOnCut = 4000000;   // Guess: a rebuild's or a jump's frame (Open World's whole scene)
		constexpr uint32_t c_GIMaxWorkItems = 65536;               // Work items a frame (VoxelWorkItem)
		constexpr uint32_t c_GIMaxTriangleGroups = 65536;          // Groups of c_GIGroupTriangles triangles a frame (VoxelBatch)
		constexpr uint32_t c_GIGroupTriangles = 64;
		constexpr uint32_t c_GIMaxRegions = 4096;                  // Regions a frame
		constexpr uint32_t c_GICounterWords = 8;                   // The GI's counters (SceneRendererGlobalIllumination.cpp)
		constexpr uint32_t c_GISmallTriangleVoxels = 64; // A triangle whose whole bounds hold more voxels goes to tiles
		constexpr uint32_t c_GITileVoxels = 8;           // A tile is 8^3 voxels, a group of 64 threads with 8 voxels each
		constexpr uint32_t c_GIMaxTiles = 32768;         // Tiles per batch; beyond them a triangle walks its tiles itself (counted)
		// A proxy placed anew is moving: out of the voxels its triangles made, in the dynamic layer (GI/VoxelMovers.comp) until it
		// has kept its place for this long by the renderer's clock (never frames), when its triangles are voxelized again.
		constexpr float c_GIMoverRestSeconds = 0.25f;
		// Its triangles' voxels and its box are two forms of it (whole voxels, a box with soft edges): where one takes the other's
		// place, when it starts to move and when it has rested, the voxels fade from what they showed to what they hold over this
		// long by the same clock, so the light around it never steps.
		constexpr float c_GIMoverFadeSeconds = 0.25f;
		constexpr uint32_t c_GIMoverBrickVoxels = 8;    // The dynamic layer is written in bricks of 8^3 voxels, a group of threads each
		constexpr uint32_t c_GIMoverBackupWords = 3;     // What a brick's voxel held (material, emission, normal; GI/VoxelMovers.comp)
		constexpr uint32_t c_GIMoverCellBackupWords = 2; // And its cells, where the layout keeps them (GlobalIlluminationLayout::Cells)
		constexpr uint32_t c_GIMaxMoverBoxes = 64;       // Oriented boxes (a moving proxy's submeshes) a frame: a brick names them by two words of bits
		constexpr float c_GIMaskedOccupancy = 0.15f;     // Guess: alpha-masked surfaces' occupancy
		// Guess: the occupancy of voxels marked only because a face on their boundary faces into them (the lit layer in front of a
		// face on the grid): low, so openings on the grid keep their size, yet the layer's light is taken (Include/Voxelize.slang).
		constexpr float c_GITouchOccupancy = 0.05f;
		constexpr float c_GITwoSidedSum = 0.5f;          // A voxel whose triangles' unit normals sum to less than this times their count is two-sided
		// A voxel with triangles facing both ways along an axis, each within c_GIOpposedFacing of it (about 41 degrees), is two-sided
		// too where the fewer side counts at least c_GIOpposedShare of the more: it holds both sides of something thinner than it (a
		// wall's inside and outside), whatever else adds to its sum (the ground beside the wall's foot, however finely tessellated).
		// Curved and rough surfaces (a sphere's pole, a scan's noise, bumpy terrain) lean only a little each way: on neither side.
		constexpr float c_GIOpposedFacing = 0.75f;
		constexpr float c_GIOpposedShare = 0.25f;
		constexpr uint32_t c_GIScratchWords = 14;        // The voxelizer's scratch words per voxel of a batch (Include/Voxelize.slang)
		// A voxel's sub-voxel cells per axis (c_GICellsPerAxis^3 = 64, a bit each in the levels' cells textures, Include/Voxelize.slang):
		// gaps and walls down to a quarter of a voxel keep their shape (Docs/DeveloperGuide.md, "Global illumination", sub-voxel cells).
		constexpr uint32_t c_GICellsPerAxis = 4;
		// The scratch's words per voxel the cells add, where the layout keeps them: the cells (two), the closed meshes' winding steps
		// at the cells' scale (eight: a signed 4-bit count a cell) and, in a column's first voxel of its region, the steps below the
		// region (its center line's sum, and two words of a sub-column's own difference from it, 4 bits each).
		constexpr uint32_t c_GICellScratchWords = 13;
		// Voxel coordinates this close to a voxel boundary snap onto it: faces meant to lie on the grid, or on each other, meet
		// exactly whatever the floats' rounding (0.4 mm at level 0; four ulps of a coordinate 16,384 voxels from its anchor).
		constexpr float c_GISnapVoxels = 1.0f / 256.0f;
		// A triangle marks a voxel solid only where it overlaps the voxel inset by this much (on its face's plane: along the face):
		// edges and corners touching a voxel from outside do not (more than c_GISnapVoxels, so snapped faces stay exact).
		constexpr float c_GISolidInsetVoxels = 1.0f / 64.0f;
		constexpr float c_GINormalFixedPoint = 256.0f;   // Normals add as integers times this
		// Marches step this many voxels of the levels below c_GICoarseStepLevel where they sample them, and marches without the
		// cells (FieldReduce.comp's rays of a probe with parents) at every level: with the coarse step there the paired rooms' room B read 0.098 of room A's light
		// at Low against 0.079 (both with the history's frames then rounded down to whole ones; main 0.082), for 0.08 ms at
		// 3840 x 2160.
		constexpr float c_GIStepVoxels = 0.75f;
		// ... and this many of the coarser levels the cell march samples (the cascades' marches spend most of their steps there:
		// High's GI 6.73 against 6.29 ms at 3840 x 2160 in the sun room from level 1 on; 1.0 let the sealed room's floor read 2.3
		// times its bound at Low).
		constexpr float c_GICoarseStepVoxels = 0.875f;
		// The first level the cell march steps c_GICoarseStepVoxels in. From level 1 the resting box in a closed room took 1.49
		// times the reference's shade (main 1.375), Low's back wall stepped 5.18% at a probe plane (main 4.35%) and the paired
		// rooms' room B read 0.090 of room A's light at Low (main 0.082); from level 2: 1.41, 3.95% and 0.082, for about 0.2 ms
		// more at 3840 x 2160 (High and Ultra, the sun room and the yard).
		constexpr uint32_t c_GICoarseStepLevel = 2;
		// The cell march searches the cells of the levels below this one only (Include/GIMarch.slang's MarchRayFrom): every GI
		// case reads the same to a millionth with levels 2 and 3 searched or not, and their search cost 0.1 ms at 3840 x 2160
		// (the whole clipmap's frame 0.16 ms). Levels 2 and 3 keep their cells (GlobalIlluminationLayout::GetMemory counts them).
		constexpr uint32_t c_GICellSearchLevels = 2;
		// The light (GI/VoxelInject.comp, GI/CascadeMarch.comp, GI/FieldReduce.comp, Include/GIField.slang).
		constexpr float c_GIOccupancyGain = 2.5f;        // A sample absorbs saturate(occupancy * this): a wall two voxels thick is opaque
		constexpr float c_GILeadInOccupancy = 0.3f;      // The lead-in absorbs only voxels at least this full (correction 2: not masked ones twice)
		// A probe of cascades 1 and up that a surface covers moves along the surface's normal by up to this many voxels of its
		// cascade's minimum level (ProbeValidity.comp): a probe plane on a wall's face would otherwise die, leaving its children
		// one parent metres away whose view they take.
		constexpr float c_GIProbeMoveVoxels = 1.5f;
		// A march reads the light again at every sample of a run of occupied samples up to this full (Include/GIMarch.slang): the
		// layer in front of the surface it entered. Reading only the run's first sample put the sun room's ten wall points 0.35 off
		// the reference on average, these reads 0.23; deeper ones (0.25 full) let the sealed room B of the paired rooms take light.
		constexpr float c_GIRefreshOccupancy = 0.1f;
		constexpr float c_GIShadowOffsetVoxels = 1.0f;   // A solid surface voxel's sun walk starts this far from its center along its normal
		// ... plus this times how far the normal leans off the axes (|x| + |y| + |z| - 1, 0.41 at 45 degrees): a tilted surface's voxels
		// stand out of it as a staircase, which a walk toward a sun low over it crossed.
		constexpr float c_GIShadowTiltVoxels = 1.5f;
		// The sun's walk from a voxel reads the voxel's own level until it rose this many of its voxels off its start along the
		// normal (a voxel of the next level: none of that level's voxels holds the surface beyond), whatever the level's weight.
		constexpr float c_GISunOwnLevelVoxels = 2.0f;
		constexpr float c_GITransmittanceCutoff = 1e-4f; // Below it a ray is opaque
		constexpr float c_GIRadianceScale = 1.0f / 16.0f; // Stored radiance is luminance (nits) times this (half floats)
		constexpr float c_GIMaxRadiance = 60000.0f;      // ...clamped to this
		constexpr float c_GISkyLevel = 5.3f;             // The environment cube's level rays that leave the clipmap read (a top-cascade direction's solid angle)
		constexpr uint32_t c_GIMaxMarchSteps = 1024;     // A march gives up after this many samples (the top cascade's leave the clipmap long before)
		// A probe of cascades 1 and up whose parents in the next cascade weigh less than this in all (their trilinear weights times
		// their validity and the transmittance to them: all dead, inside an object, or behind a wall, as in a nook) marches its own
		// rays on past its interval to the clipmap's end and the sky, blended in as the weight falls toward 0 (Include/GIMarch.slang's
		// GetOrphanShare; Docs/DeveloperGuide.md, "Global illumination": The light). High's (GlobalIlluminationLayout::OrphanWeight).
		constexpr float c_GIOrphanWeight = 0.01f;
		constexpr float c_GIGatherNormalBias = 0.25f;    // Guess: the forward gather's lookup point moves this many probe spacings along the geometric normal
		constexpr float c_GIGatherViewBias = 0.3f;       // Guess: its visibility point moves this many more toward the viewer (DDGI's view bias)
		// The near probes' gather (GlobalIlluminationLayout::NearProbes, Include/GIField.slang): its lookup point moves this many voxels
		// of level 0 along the geometric normal and its visibility point this many more toward the viewer. In voxels, not in the near
		// probes' spacings (2.5 voxels): the field's biases are as many meters (c_GIGatherNormalBias and c_GIGatherViewBias of its five
		// voxels), and a quarter of a near spacing left the visibility point within a perpendicular surface's voxels, where every guard
		// hid it (research/gi-blotches.md's rc-s025: a dark line 0.1-0.2 m off concave corners). The normal bias is a little more than
		// the field's 1.25 voxels: the lookup point of a wall point 0.13 m from the Cornell box's ceiling then lies past the row of
		// probes 0.125 m off both surfaces, which see the voxels' layers about them (its light 0.47 of the point 0.1 m farther out
		// at 1.25 voxels, 0.52 at 1.375; 0.59 with the field alone), where 1.5 voxels lifted the floor's under the sphere's overhang
		// into the probes under the sphere (0.36 of its neighbours, 0.47 at 1.375 and 0.49 with the field alone). The view bias
		// changed neither from 1.5 to 3 voxels.
		constexpr float c_GINearGatherNormalBiasVoxels = 1.375f;
		constexpr float c_GINearGatherViewBiasVoxels = 1.5f;
		// Where the probes around a point see less of it than this share of the weight they would give it (contacts, junctions), its
		// field light fades with what they see instead of renormalizing the few that see it to full weight.
		constexpr float c_GIGatherMinVisible = 0.25f;
		// Samples of the gather's guard against walls between a probe and the point (Include/GIField.slang): a cell's diagonal
		// (sqrt(3) spacings, 8.7 voxels of level 0 at either quality: a spacing is five voxels) over this many is about 0.54 voxel.
		constexpr uint32_t c_GIGatherGuardSteps = 16;
		// The guard counts only voxels' solid cores: a sample's occupancy from the first to the second fades the probe out, so a
		// surface's soft trilinear edge does not.
		constexpr glm::vec2 c_GIGatherGuardCore{ 0.6f, 0.72f };
		// The gather's visibility point moves out of a solid it lies in (a perpendicular surface within a voxel: concave corners,
		// contacts), down the occupancy's gradient this many times, each by up to a voxel: by none below the first occupancy, by a
		// whole voxel from the second.
		constexpr uint32_t c_GIGatherPushSteps = 2;
		constexpr glm::vec2 c_GIGatherPushOccupancy{ 0.1f, 0.3f };
		// A drawn point the probes around it see too little of (a gap its finest voxels close: under the yard's car beyond level
		// 0's reach) takes the light where the view ray leaves the closed voxels: at most this many steps of half a voxel toward
		// the viewer, to the first sample below this occupancy with the sample a voxel along the normal too (open space, not the
		// gap's own soft layer), darkened as the ground under a gap of this many voxels sees its opening from as far in
		// (1 - d / sqrt(d^2 + g^2)): the voxels close gaps up to about one and a half voxels. The distance d is where the
		// occupancy crosses the threshold between two samples, interpolated: in whole steps the light fell in bands.
		constexpr uint32_t c_GIGatherExitSteps = 24;
		constexpr float c_GIGatherExitOccupancy = 0.2f;
		constexpr float c_GIGatherGapVoxels = 0.75f;
		// Never black (Include/GIField.slang's ApplyNeverBlack, in the forward join after the screen-space occlusion): a drawn
		// point's field light takes at least the luminance of c_GIGatherNeverBlack of the light of cascade 0's probes about the
		// point c_GIGatherFloorReach meters from it toward the viewer (no further than the camera), as far as they see that
		// point, normalized by no less than c_GIGatherFloorWeight (it fades out where they are dead). Bounces carry light deep
		// into a gap: the triangle tracer has 0.093 and 0.053 of the open ground's light 0.2-0.5 and 0.5-1 m under the yard's car,
		// where the gap's light (the opening's view factor) gave 0.067 and 0.015 from 6 m, and 0.9.0 left points black where the
		// way out's probes were dead too, or where the search found no way out. 0.05: about the tracer's 0.053 there (0.08 read
		// 1.4 times it from 4 m).
		constexpr float c_GIGatherNeverBlack = 0.05f;
		constexpr float c_GIGatherFloorWeight = 0.25f;
		constexpr float c_GIGatherFloorReach = 2.0f;
		constexpr uint32_t c_GIFieldFaces = 6;           // The field's faces per probe: +X, -X, +Y, -Y, +Z, -Z
		// Each cascade-0 probe's distances to the first hit (GI/FieldReduce.comp): an octahedral tile of this many texels a side, a
		// one-texel border around one texel per ray of its c_GIFieldDirections (8 x 8), of the mean distance and its variance
		// (meters, two halves in an R32_UINT), each ray's filtered with its neighbours' by the cosine between them to the power
		// c_GIFieldDepthSharpness.
		constexpr uint32_t c_GIFieldDepthTexels = 10;
		constexpr float c_GIFieldDepthSharpness = 8.0f;
		// Cascade 0's probes that a surface covers move up to this many spacings off it (GI/ProbeValidity.comp; the others
		// c_GIProbeMoveVoxels voxels): a wall on their plane beyond voxel level 0 lies in level 1's thicker voxels.
		constexpr float c_GIFieldProbeMove = 0.5f;
		// Probe relocation (GI/ProbeValidity.comp): a cascade-0 probe still more than half inside a solid after that move searches
		// this many rings of the 26 directions, c_GIRelocationStep spacings apart per axis from twice that out to half a spacing,
		// for the lowest occupancy plus c_GIRelocationRingCost a ring.
		constexpr uint32_t c_GIRelocationRings = 4;
		constexpr float c_GIRelocationStep = 0.1f;
		constexpr float c_GIRelocationRingCost = 0.05f;
		constexpr uint32_t c_GIFieldDirections = 64;
		// Multi-bounce by re-injection (GI/VoxelInject.comp): a surface voxel adds its albedo, clamped below this so the series of
		// bounces converges in every room, times last frame's field at it.
		constexpr float c_GIMaxBounceAlbedo = 0.9f;
		// Settling under re-injection (GlobalIllumination::GetSettleFrames): GlobalIlluminationSettled waits, after the light's
		// inputs last changed, until a closed room's next bounce would change its light by less than this share, plus a margin;
		// c_GIMaxBounceSettleFrames is the wait at the albedo clamp (GetSettleFrames(c_GIMaxBounceAlbedo)).
		constexpr float c_GISettleChange = 0.0025f;
		constexpr uint32_t c_GISettleMarginFrames = 2;
		// The field's history (GI/FieldReduce.comp's UpdateHistory, Docs/DeveloperGuide.md "Global illumination": History): every
		// frame the cascades' directions turn by a rotation of a low-discrepancy sequence that repeats every c_GIHistoryTurns
		// frames (GlobalIllumination::GetFrameRotation), and each cascade-0 probe blends its new faces and harmonics into their
		// running means with the weight 1 / n, n the frames it has accumulated, at most the frame's longest history
		// (c_GIHistoryFrames), and fewer where its light changed; what is drawn follows the means over half as many frames (two
		// means in a row: about as much of a frame's error stays as in one, and a frame moves what is drawn by about the square of
		// its weight, so nothing shimmers); its depth moments blend once. A still view's means average the turns' cycle over and
		// over, so what is drawn comes to rest. Per face (luminance), z is the frame's distance from the history in its noise: two
		// frames running on one side further than c_GIHistoryChange.x shorten n, by c_GIHistoryChange.y to the frame alone (a
		// light switched); a running mean of z at c_GIHistoryDriftRate a frame, of the frames within c_GIHistoryDriftClamp (a
		// further one counts as zero: an outlier the history averages, or a step the change test takes), further than
		// c_GIHistoryDrift.x from zero shortens it too, by c_GIHistoryDrift.y to the frame alone (light that keeps moving: a
		// mover's shade, the sun's patch). The noise is half the mean square of consecutive frames' differences, each
		// taken within c_GIHistoryNoiseClamp noises, over about c_GIHistoryNoiseFrames frames (a new probe's:
		// c_GIHistoryNoiseInitial of its light; at least c_GIHistoryNoiseFloor of the probe's brightest face). A probe that moved
		// more than c_GIHistoryMove spacings starts again; one whose rays are traced goes on from c_GIHistoryMoverFrames frames.
		constexpr uint32_t c_GIHistoryFrames = 256;
		constexpr uint32_t c_GIHistoryTurns = 32;
		// Traced probes' cycle: their rays meet the edges of light exactly, and a small patch of sun is met or missed by one of a
		// probe's 64 rays, which 32 turns do not even out between one probe and the next. Twice the turns cost a still view nothing
		// but the frames until it has settled.
		constexpr uint32_t c_GIHistoryRayTurns = 64;
		// Once the light's inputs stand still, a turn's per-frame faces repeat every GetGIHistoryTurns frames (the rotation steps
		// with the turn), and a running mean swings with the part of a cycle it holds and keeps the bounces' climb for hundreds of
		// frames (the sun room drifted 2.4% after it said it was settled). From c_GIHistoryCycleDelayFrames after the climb (a
		// margin: the climb's last frames still carry its step through the bounces) cascade 0's probes average whole cycles, and
		// what is drawn takes each cycle's mean at its end and holds it (GI/FieldReduce.comp, SceneRenderer's
		// SettleGlobalIllumination).
		constexpr uint32_t c_GIHistoryCycleDelayFrames = 5;
		// The share of its history a traced probe keeps at least when a frame does not fit (GI/FieldReduce.comp's UpdateHistory).
		constexpr float c_GIHistoryRayKept = 0.5f;
		// Traced probes wait longer: a frame of exact hits is noisier than one of voxels, and the bounces of the first cycle read the
		// field as it stands at its start.
		constexpr uint32_t c_GIHistoryRayCycleDelayFrames = 21;
		constexpr glm::vec2 c_GIHistoryChange { 3.0f, 6.0f };
		constexpr glm::vec2 c_GIHistoryDrift { 1.2f, 2.4f };
		// While nothing but the sun and the sky changed for c_GIHistorySteadyFrames frames, the tests of traced probes are
		// c_GIHistorySteadyTests times as far: the renderer knows how the light moves and keeps the histories short by it
		// (SettleGlobalIllumination), and two frames that happen to catch the sun's patch one after the other are no change. They cut
		// the histories, and single blocks of a wall jumped by up to 6% of their light under a slow sun. The drift's test is off then:
		// its running mean stays within c_GIHistoryDriftClamp, short of four times c_GIHistoryDrift.
		constexpr uint32_t c_GIHistorySteadyFrames = 32;
		constexpr float c_GIHistorySteadyTests = 4.0f;
		constexpr float c_GIHistoryDriftRate = 0.25f;
		constexpr float c_GIHistoryDriftClamp = 3.0f;
		constexpr uint32_t c_GIHistoryNoiseFrames = 8;
		constexpr float c_GIHistoryNoiseClamp = 4.0f;
		constexpr float c_GIHistoryNoiseInitial = 0.25f;
		constexpr float c_GIHistoryNoiseFloor = 0.02f;
		constexpr float c_GIHistoryMove = 0.1f;
		// The sun turning by more than c_GIHistorySunJumpRadians in a frame (or appearing or going), the sun's color or the
		// ambient light changing by more than c_GIHistoryLightJump of their largest component, the environment's intensity by
		// more than c_GIHistoryLightJump of itself or its rotation by more than c_GIHistorySunJumpRadians (or another
		// environment cube, but for the atmosphere's of a sun that moved on: c_GIHistorySkyJumpRadians): the light jumped
		// (GlobalIllumination::LightJumped). Its frame holds itself alone in the history,
		// and the bounces' climb after it or after the history started again (GetSettleFrames frames) a frame more each frame,
		// at most c_GIHistoryJumpFrames: every probe follows the new light at once, its rays still turning, and the history
		// grows again from there. Light that changes by less in a frame (GlobalIllumination::GetLightChange, in jumps) keeps at
		// most c_GIHistoryJumpFrames jumps of its change: a sun on its course is never further behind than that.
		constexpr float c_GIHistorySunJumpRadians = 0.005f;
		constexpr float c_GIHistoryLightJump = 0.01f;
		constexpr uint32_t c_GIHistoryJumpFrames = 4;
		// The atmosphere's environment, computed anew as the sun moves on: a sky whose sun stands this much further (8 degrees) is a jump.
		// While the sun turns, its own turn keeps the histories shorter than that asks.
		constexpr float c_GIHistorySkyJumpRadians = 0.14f;
		// While the frame lets the traced probes' histories hold fewer than c_GIRayBoostFrames frames (HistoryLimits.x: the bounces' climb
		// after a cut or a jump of the light, a sun that turns by more than about 0.035 degrees a frame), the finest cascade traces four
		// rays for one and the next one two, for what the frames no longer average: they meet a room's lit patches. The cascades beyond
		// trace half of theirs, which cost several times as much each and change little (GlobalIllumination::GetSubRays).
		constexpr float c_GIRayBoostFrames = 32.0f;
		constexpr uint32_t c_GIRayBoost = 2;
		// GIProbePassParameters::SubRays of traced probes: every other one of the SubRays x SubRays, as a chessboard's fields.
		constexpr uint32_t c_GISubRaysHalved = 0x100;
		// Where something moves the field's history is short: a probe within c_GIHistoryMoverReach.x cascade-0 spacings of a
		// moving proxy's bounds (a mover that moved since the frame before, here or where it was: GIHistoryRegion) keeps
		// (r / c_GIHistoryMoverNoise)^2 frames, r its largest face's frame-to-frame spread over its light, at least
		// c_GIHistoryMoverFrames, rising smoothly to the frame's longest at c_GIHistoryMoverReach.y, so a mover's shade and light
		// follow it with no trail where the probe's frames agree, and noisy probes (beside a small bright source) keep the frames
		// they need not to flicker. Where a history that went on shortens (that, or a change) or a probe relocated, what is drawn
		// still eases toward the first mean over c_GIHistoryOutputFrames frames (a weight of at most its inverse), so it never
		// shows one frame's directions alone. Three, not eight (wave 10, GI-1, measured and not kept): eight took the Cornell
		// box's sliding box from 4.25% to 3.61% in second differences but tripled them under an open sky (0.53% to 1.54%; a prop
		// that stops 0.50% to 1.45%), and the moving red box's bounce rose from 1.07 to 1.19 times the resting one's.
		constexpr uint32_t c_GIHistoryMoverFrames = 3;
		// A mover that stopped keeps its region (short histories about it) for c_GIHistoryMoverRestFrames frames: its probes then
		// hold the light where it stands before their histories grow again. So does one handed over to the static layer at
		// the end of its rest, after the fades (SceneRenderer::PrepareGlobalIllumination).
		constexpr uint32_t c_GIHistoryMoverRestFrames = 8;
		// A lamp that changes its color by a share c of it keeps c_GIHistoryLampFrames / c frames in the histories within its reach
		// (traced GI alone: GlobalIllumination::GetLampHistoryFrames): a flame flickering by a tenth twenty-four, a lamp fading by a
		// hundredth a frame about fifteen.
		constexpr float c_GIHistoryLampFrames = 2.4f;
		// A lamp that never stands still would never let the light settle, and a capture beside a flame waited its limit. One whose
		// color takes the same range in two windows of c_GILampWindowFrames running (their ranges share at least
		// c_GILampWindowOverlap of what both take together) flickers about a brightness the histories hold: the light settles beside
		// it as beside a still one (GlobalIllumination::LampFlicker). A fade's ranges follow each other and share little. Two windows
		// are shorter than a capture waits (EditorViewportCommands.cpp).
		constexpr uint32_t c_GILampWindowFrames = 32;
		constexpr float c_GILampWindowOverlap = 0.6f;
		constexpr glm::vec2 c_GIHistoryMoverReach { 2.0f, 6.0f };
		constexpr uint32_t c_GIHistoryOutputFrames = 3;
		constexpr float c_GIHistoryMoverNoise = 0.1f;
		// Room for every mover's box where it is and where it was, and as many hand-overs (PrepareGlobalIllumination fills them in
		// that order: only hand-overs past those are left out, SceneRendererStats::GIHistoryRegionsLeftOut).
		constexpr uint32_t c_GIMaxHistoryRegions = 3 * c_GIMaxMoverBoxes;
		constexpr uint32_t c_GIHistoryStateTexels = 7; // RGBA16F texels of history state per probe (GI/FieldReduce.comp)
		// Frames the field's history accumulates before GlobalIlluminationSettled, after it started again or after the light's
		// inputs last changed (on top of the bounces' settling): what is drawn then changes by less than c_GISettleChange a
		// frame in every 32 px block of the look-dev rooms ("Bounces settle after a cut").
		constexpr uint32_t c_GIHistorySettleFrames = 48;
		constexpr uint32_t c_GIHistoryRaySettleFrames = 96; // Traced probes', whose cycle is longer
		// What is drawn takes the first whole cycle's mean before the renderer says it settled.
		static_assert(c_GIHistoryCycleDelayFrames + c_GIHistoryTurns <= c_GIHistorySettleFrames, "the first cycle ends before the history settles");
		static_assert(c_GIHistoryRayCycleDelayFrames + c_GIHistoryRayTurns <= c_GIHistoryRaySettleFrames, "the traced probes' first cycle ends before the history settles");
		// The turns of the probes' cycle and the frames their history settles in, traced or marched.
		constexpr uint32_t GetGIHistoryTurns(bool rays) { return rays ? c_GIHistoryRayTurns : c_GIHistoryTurns; }
		constexpr uint32_t GetGIHistoryCycleDelayFrames(bool rays) { return rays ? c_GIHistoryRayCycleDelayFrames : c_GIHistoryCycleDelayFrames; }
		constexpr uint32_t GetGIHistorySettleFrames(bool rays) { return rays ? c_GIHistoryRaySettleFrames : c_GIHistorySettleFrames; }
		// The bounces' wait at the albedo clamp (GetSettleFrames(c_GIMaxBounceAlbedo)), and the whole wait with the history's:
		// what captures allow for.
		constexpr uint32_t c_GIMaxBounceSettleFrames = 38;
		constexpr uint32_t c_GIMaxSettleFrames = c_GIMaxBounceSettleFrames + c_GIHistoryRaySettleFrames;
		constexpr uint32_t GetGIMaxSettleFrames(bool rays) { return c_GIMaxBounceSettleFrames + GetGIHistorySettleFrames(rays); }

		// VoxelWorkItem::Flags
		constexpr uint32_t c_VoxelItemClosed = 1u << 0;      // A closed mesh whose submeshes are all opaque: its triangles add winding steps
		constexpr uint32_t c_VoxelItemAlphaMasked = 1u << 1; // Voxels of class 1 (c_GIMaskedOccupancy)
		constexpr uint32_t c_VoxelItemDoubleSided = 1u << 2; // Lit from either side; adds no normal
		constexpr uint32_t c_VoxelItemMirrored = 1u << 3;    // Negative determinant: normals and winding steps reverse
		constexpr uint32_t c_VoxelItemFillOnly = 1u << 4;    // Outside the region: only its winding steps (closed meshes below it)

		// A box of voxels the frame voxelizes, contiguous in its level's textures (Include/Voxelize.slang).
		struct VoxelRegion
		{
			glm::ivec4 Minimum; // xyz: the region's first voxel, relative to the level's anchor voxel; w: the level
			glm::ivec4 Maximum; // xyz: one past its last voxel; w: its first voxel in the batch's scratch
			glm::ivec4 Texel;   // xyz: the texel of Minimum; w: its first column (x, z) among the batch's
		};
		static_assert(sizeof(VoxelRegion) == 48);

		// A submesh of a proxy instance voxelized into a region.
		struct VoxelWorkItem
		{
			uint32_t Instance;       // Into the render scene GPU copy's instances (world rows, material slot)
			uint32_t MeshSubmeshLOD; // Mesh slot (bits 0-19), submesh (20-27), level of detail (28-31)
			uint32_t Region;         // Into the frame's regions
			uint32_t Flags;          // c_VoxelItem*
		};
		static_assert(sizeof(VoxelWorkItem) == 16);
		constexpr uint32_t c_VoxelItemMaxMeshSlot = (1u << 20) - 1;
		constexpr uint32_t c_VoxelItemMaxSubmesh = 255;

		// c_GIGroupTriangles triangles of a work item, a group of the voxelizer's threads.
		struct VoxelBatch
		{
			uint32_t Item;
			uint32_t FirstTriangle;
		};
		static_assert(sizeof(VoxelBatch) == 8);

		// A material slot as the voxelizer reads it (GIMaterialBuffer): the CPU's means of its maps, so no compute pass reads
		// bindless textures.
		struct GIMaterial
		{
			uint32_t Albedo;   // Linear diffuse albedo as RGB8 (BaseColor.rgb * (1 - Metallic) times its base color map's mean)
			uint32_t Emission; // RGB9E5 of its emission (nits) times its emissive map's mean
			uint32_t Flags;    // c_CullMaterial* (GPUSceneData.h) of the material as drawn
			uint32_t Padding;
		};
		static_assert(sizeof(GIMaterial) == 16);

		// A voxel level as the GI's shaders read it (GlobalIlluminationConstants).
		struct GIVoxelLevelData
		{
			glm::vec4 Origin;        // xyz: the window's minimum corner, camera-relative (m); w: the voxel size (m)
			glm::ivec4 Texel;        // xyz: the minimum corner's texel; w: 1 when the level holds valid voxels
			glm::ivec4 ValidMinimum; // xyz: the valid box's first voxel, relative to the window's minimum corner
			glm::ivec4 ValidMaximum; // xyz: one past its last voxel
			glm::vec4 Anchor;        // xyz: the anchor voxel's world position as a float (regions and voxel coordinates start there); w: the level's Drop
		};
		static_assert(sizeof(GIVoxelLevelData) == 80);

		// The GI's constant buffer (b1 of its compute and overlay layouts; Include/GlobalIllumination.slang).
		struct GlobalIlluminationConstants
		{
			GIVoxelLevelData Levels[c_GIMaxVoxelLevels];
			glm::uvec4 Dimensions; // xyz: voxels per axis of every level; w: the level count
			glm::uvec4 Batch;      // x: the voxels a batch's scratch holds (GlobalIlluminationLayout::BatchVoxels)
			glm::vec4 FieldOrigin; // xyz: the probe field's minimum corner, camera-relative (m); w: cascade 0's spacing (m)
			glm::uvec4 FieldGrid;  // xyz: cascade 0's probes per axis; w: the cascade count
			// A tile texel's solid angle is this over |p|^3, p its point on the octahedron (GlobalIllumination::
			// GetSolidAngleNormalization): x for cascade 0's tiles; yzw unused.
			glm::vec4 SolidAngleNorms;
			// 1 / C_f per face (+X, -X, +Y, -Y, +Z, -Z; [1].zw unused): C_f the sum of cascade 0's directions' cosines to the face
			// times their solid angles, so a uniform radiance reduces to itself on every face (GetFaceCosineSum).
			glm::vec4 FaceWeights[2];
			// Re-injection: x the bounce's gain (GlobalIlluminationSettings::BounceGain; 0 when the frame reads no field of the frame
			// before: one bounce), yzw this frame's camera minus last frame's (m; a camera-relative point plus it is relative to
			// last frame's camera, as the field VoxelInject reads at b3).
			glm::vec4 Bounce;
			// The frame's rotation of the cascades' directions (rows; w unused): GlobalIllumination::GetFrameRotation of the field's
			// history frame, the identity on the first frame of a history.
			glm::vec4 Rotation[3];
			// The field's toroidal storage: cascade-0 probe i (of the grid around the camera) lives at texel (i + FieldTexel) mod
			// the grid of the field's textures (each probe's faces, harmonics, depth tile and history state); w unused.
			glm::ivec4 FieldTexel;
			// xyz: this frame's field minimum less the history's, in probes (probe i held probe i + History.xyz of the history's
			// grid); w: 1 when the history goes on (0: every probe starts again from this frame).
			glm::ivec4 History;
			// x: the longest history this frame, in frames (c_GIHistoryFrames; 1 in a frame the light jumped, growing to
			// c_GIHistoryJumpFrames while the bounces build up after it or after the history started, and c_GIHistoryJumpFrames
			// jumps of the light's change while it changes: SceneRenderer::SettleGlobalIllumination); y: 1 when the layout
			// bounces and keeps the frame's faces for re-injection (FrameField), 0 at Low; z unused; w: the frame's place in the
			// history's whole cycles of turns (GlobalIllumination::GetHistoryCycleFrame; -1: none).
			glm::vec4 HistoryLimits;
			// The history's tuning, as GI/FieldReduce.comp reads it: (c_GIHistoryChange, c_GIHistoryDrift), (c_GIHistoryDriftRate,
			// c_GIHistoryDriftClamp, c_GIHistoryNoiseFrames, c_GIHistoryNoiseClamp), (c_GIHistoryNoiseInitial,
			// c_GIHistoryNoiseFloor, c_GIHistoryMove, c_GIHistoryMoverFrames), (c_GIHistoryMoverReach, c_GIHistoryOutputFrames,
			// c_GIHistoryMoverNoise).
			glm::vec4 HistoryTuning[4];
			// x: the frame's regions where something moves (GIHistoryRegion, at most c_GIMaxHistoryRegions); yzw unused.
			glm::uvec4 HistoryRegions;
			// x: the orphan rays' parent weight (GlobalIlluminationLayout::OrphanWeight; 0: none, a probe's rays past its interval
			// always merge its parents'); yzw unused.
			glm::vec4 Orphan;
			// The near probes (GlobalIlluminationLayout::NearProbes), read by their passes alone (ST_GI_NEAR_PASS: the field's
			// passes declare the constants without them): xyz their grids' minimum corner, camera-relative (near cascade k's probe i
			// at + (i + 0.5) of its spacings), w the finest's spacing (m).
			glm::vec4 NearOrigin;
			glm::ivec4 NearTexel;  // xyz: their textures hold near probe i at texel (i + NearTexel) mod the grid (toroidal); w unused
			// xyz: this frame's near minimum less the history's, in near probes; w: 1 when their history goes on (as History).
			glm::ivec4 NearHistory;
			// Where the last near cascade's probes lie among the top cascade's (their parents): its probe i's center is at
			// NearParent.xyz + (i + 0.5) s / NearParent.w in the top cascade's probe coordinates (its probe j's center at j + 0.5), s
			// the near cascade's spacing and w the top cascade's.
			glm::vec4 NearParent;
		};
		static_assert(sizeof(GlobalIlluminationConstants) == c_GIMaxVoxelLevels * 80 + 32 + 32 + 16 + 32 + 16 + 48 + 16 + 16 + 16 + 64 + 16 + 16 + 64);

		// A box a mover left or reached since the frame before (a moving proxy's bounds there and here), camera-relative:
		// the field's history is short around it (c_GIHistoryMoverNoise, c_GIHistoryMoverFrames; GI/FieldReduce.comp). Traced GI
		// has them for characters and lamps too, those with a share of a whole history that stays (a lamp's flicker: Minimum.w; 0
		// for what moves).
		struct GIHistoryRegion
		{
			glm::vec4 Minimum; // xyz (m); w: the share, which only the traced passes read
			glm::vec4 Maximum; // xyz (m); w unused
		};
		static_assert(sizeof(GIHistoryRegion) == 32);

		// The probe passes' push constants (b2; Include/GIProbes.slang): the cascade a dispatch works on.
		struct GIProbePassParameters
		{
			glm::uvec4 Grid;          // xyz: the cascade's probes per axis; w: the cascade
			glm::uvec4 ParentGrid;    // xyz: the next cascade's probes per axis (0 for the top one); w: its directions per axis
			glm::vec4 Interval;       // x: spacing (m); y: the interval's start, z: its end plus its overlap (m; negative for the top: until the ray leaves); w: lead-in (m)
			uint32_t DirectionsPerAxis;
			uint32_t MinimumLevel;    // The finest voxel level its samples read
			uint32_t Level;           // VoxelInject: the level it lights
			uint32_t SubRays;         // CascadeMarch, CascadeRays: each texel is the mean of SubRays x SubRays rays spread over it (c_GISubRaysHalved)
		};
		static_assert(sizeof(GIProbePassParameters) == 64);

		// The near cascades' push constants (b2; the passes' ST_GI_NEAR_PASS variants, Include/GIProbes.slang): the field's, then Near.
		// Their own struct so that the field's passes push the 64 bytes they always did.
		struct GINearProbePassParameters
		{
			GIProbePassParameters Pass;
			// x: 1 when the parents are the top cascade's probes (the last near cascade), not the next near cascade's; yzw unused.
			glm::uvec4 Near;
		};
		static_assert(sizeof(GINearProbePassParameters) == 80);

		// What the scene passes read of global illumination (b3 of the scene layout; Include/GIField.slang): the field the
		// forward pass gathers for the gi and open views, and voxel levels 0-2 for its visibility. Zero without GI. Its own
		// buffer rather than FrameConstants fields (Docs/Roadmap.md's open item on FrameConstants).
		struct GIFieldConstants
		{
			glm::vec4 FieldOrigin;        // xyz: the field's minimum corner, camera-relative (cascade 0's probe i at + (i + 0.5) spacings); w: s0
			glm::vec4 FieldSize;          // xyz: cascade 0's probes per axis; w: 1 when the field is used this frame (ran, not pending)
			glm::vec4 FieldFade;          // xyz: the half extents around FieldCenter where the field's weight reaches 0 (m); w: the fade (m)
			glm::vec4 VoxelOrigin[3];     // Levels 0-2: xyz the window's minimum corner, camera-relative (m); w: the voxel size, 0 when not valid
			glm::ivec4 VoxelTexel[3];     // xyz: the minimum corner's texel
			glm::ivec4 VoxelValidMinimum[3]; // xyz: the valid box's first voxel, relative to the window's minimum corner
			glm::ivec4 VoxelValidMaximum[3]; // xyz: one past its last voxel
			glm::vec4 VoxelDimensions;    // xyz: voxels per axis; w: 1 when drawn points in gaps the voxels close take the gap's light (GlobalIlluminationSettings::GapLight)
			glm::ivec4 FieldTexel;        // xyz: the field's textures hold probe i at texel (i + FieldTexel) mod the grid (toroidal); w: 1 when drawn points take the never-black floor (GlobalIlluminationSettings::NeverBlack)
			// xyz: the camera the field follows, camera-relative: 0, but in a mirrored view, which is lit by the field of the view it
			// belongs to (SceneRenderer::MoveField); w: 1 when the probes' rays were traced against the triangles
			glm::vec4 FieldCenter;
			// The near probes (GlobalIlluminationLayout::NearProbes), which the gather reads where they reach and the field beyond:
			glm::vec4 NearOrigin;         // xyz: their grid's minimum corner, camera-relative (near probe i at + (i + 0.5) spacings); w: their spacing
			glm::vec4 NearSize;           // xyz: the near probes per axis; w: 1 when they are used this frame (updated, not pending)
			// xyz: the half extents of the box around their reach's center (NearBias.z above FieldCenter) where their weight reaches 0 (m); w: the fade (m)
			glm::vec4 NearFade;
			glm::ivec4 NearTexel;         // xyz: their textures hold near probe i at texel (i + NearTexel) mod the grid (toroidal); w unused
			// x: the lookup point's move along the normal, y: the visibility point's toward the viewer (m); z: the height of their reach's
			// center above FieldCenter (level 0's window's center: below it, GlobalIlluminationLayout::NearProbes::Center); w unused
			glm::vec4 NearBias;
		};
		static_assert(sizeof(GIFieldConstants) == 368);

		// The voxelizer's push constants (b2; Include/Voxelize.slang): a batch of VoxelFrame.
		struct VoxelPassParameters
		{
			uint32_t Level;
			uint32_t FirstRegion;
			uint32_t RegionCount;
			uint32_t FirstGroup;
			uint32_t Voxels;
			uint32_t Columns;
			uint32_t GroupCount;
			uint32_t Flags;     // c_VoxelPass*
		};
		static_assert(sizeof(VoxelPassParameters) == 32);

		// VoxelPassParameters::Flags and VoxelMoverPassParameters::Flags
		constexpr uint32_t c_VoxelPassCells = 1u << 0; // The voxels keep their sub-voxel cells (GlobalIlluminationLayout::Cells)

		// VoxelMover::Flags
		constexpr uint32_t c_VoxelMoverAlphaMasked = 1u << 0; // Its coverage counts c_GIMaskedOccupancy
		constexpr uint32_t c_VoxelMoverDoubleSided = 1u << 1; // Lit from either side

		// A moving proxy's submesh as the dynamic layer takes it (GI/VoxelMovers.comp): the oriented box of its bounds.
		struct VoxelMover
		{
			glm::vec4 Center;   // xyz: the box's center, camera-relative (m)
			glm::vec4 AxisX;    // xyz: its half extent along its first axis (world, rotation and scale included)
			glm::vec4 AxisY;
			glm::vec4 AxisZ;
			uint32_t Albedo;    // As GIMaterial's
			uint32_t Emission;
			uint32_t Flags;     // c_VoxelMover*
			uint32_t Padding;
		};
		static_assert(sizeof(VoxelMover) == 80);

		// VoxelMoverBrick::Movers.z of a brick that fades (0: none): the slot of the backup that holds what its voxels showed when
		// the fade began, plus one; the first and the last of its voxels that fade, three bits an axis; whether this frame takes
		// what they show.
		constexpr uint32_t c_VoxelMoverFadeSlotMask = 0x3FFu;
		constexpr uint32_t c_VoxelMoverFadeLowShift = 10;
		constexpr uint32_t c_VoxelMoverFadeHighShift = 19;
		constexpr uint32_t c_VoxelMoverFadeSnapshot = 1u << 31;

		// A brick of c_GIMoverBrickVoxels^3 voxels of a level that moving boxes reach or whose voxels fade: what the dynamic layer
		// writes this frame and puts back the next.
		struct VoxelMoverBrick
		{
			glm::ivec4 Local;  // xyz: its first voxel, relative to the level's window (voxels outside the window are skipped); w: its slot in the backup
			glm::ivec4 Texel;  // xyz: that voxel's texel; w: the level
			// xy: the frame's boxes that reach it, a bit each; z: its fade (c_VoxelMoverFade*); w: how far its fade is, 0 to 1 of
			// c_GIMoverFadeSeconds (a float's bits): what its fading voxels show goes from what they showed when it began to what
			// they hold, each voxel in its own part of that time
			glm::uvec4 Movers;
		};
		static_assert(sizeof(VoxelMoverBrick) == 48);

		// VoxelMoverPassParameters::Mode
		constexpr uint32_t c_VoxelMoverPassCompose = 0;  // Keep what the bricks hold and write the boxes and the fades
		constexpr uint32_t c_VoxelMoverPassRestore = 1;  // Put back what the bricks held
		constexpr uint32_t c_VoxelMoverPassSnapshot = 2; // Take what the bricks whose fade starts show

		// The dynamic layer's push constants (b2; GI/VoxelMovers.comp).
		struct VoxelMoverPassParameters
		{
			uint32_t Level;
			uint32_t FirstBrick;
			uint32_t BrickCount;
			uint32_t Mode;      // c_VoxelMoverPass*
			uint32_t Flags;     // c_VoxelPass*
			uint32_t Padding0;
			uint32_t Padding1;
			uint32_t Padding2;
		};
		static_assert(sizeof(VoxelMoverPassParameters) == 32);

		// The voxels view's push constants (b2; GI/VoxelView.frag): display colors, RGBA8 sRGB packed (red in the low byte).
		struct VoxelViewParameters
		{
			uint32_t TwoSided;   // Two-sided voxels
			uint32_t Background; // Where the march hits nothing
			uint32_t Padding0;
			uint32_t Padding1;
		};
		static_assert(sizeof(VoxelViewParameters) == 16);

	}

}
