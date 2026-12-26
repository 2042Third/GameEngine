#pragma once

#include "Animation/SkinnedMeshTestUtils.h"
#include "Animation/TestSkinningPoses.h"
#include "Renderer/SceneRendererTestUtils.h"
#include "Strata/Renderer/Mesh.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Scenes of skinned meshes in poses a test sets, and the same scenes of meshes skinned on the CPU to compare them with.
namespace Strata::Tests
{

	// A skinned mesh as it was before its upload, which lets go of all but its positions and indices.
	struct SkinSource
	{
		Ref<Mesh> Skinned;
		std::vector<glm::vec3> Positions;
		std::vector<MeshVertexAttributes> Attributes;
		std::vector<MeshSkinVertex> Skin;

		explicit SkinSource(Ref<Mesh> mesh)
			: Skinned(std::move(mesh)), Positions(Skinned->GetPositions()), Attributes(Skinned->GetAttributes()), Skin(Skinned->GetSkinVertices())
		{
		}

		// The palette of a pose whose animator is the mesh's own entity.
		std::vector<glm::mat4> GetPalette(const std::vector<glm::mat4>& pose) const
		{
			std::vector<glm::mat4> palette(pose.size());
			for (size_t joint = 0; joint < pose.size(); joint++)
				palette[joint] = pose[joint] * Skinned->GetSkinBinding()->InverseBindMatrices[joint];
			return palette;
		}

		// The mesh in a pose, skinned on the CPU, as one without a skin.
		Ref<Mesh> Pose(const std::vector<glm::mat4>& palette) const
		{
			return SkinOnCPU(Positions, Attributes, Skin, *Skinned, palette);
		}
	};

	// A chain of `joints` that sways: every joint turns by an angle of its own that goes on with `time` (no pose twice).
	inline std::vector<glm::mat4> SwayingChain(uint32_t joints, float time, float jointLength = 1.0f, float swing = 0.6f)
	{
		std::vector<glm::mat4> model(joints);
		for (uint32_t joint = 0; joint < joints; joint++)
		{
			const float phase = time + static_cast<float>(joint) * 0.9f;
			glm::mat4 local = joint == 0 ? glm::mat4(1.0f) : glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, jointLength, 0.0f));
			local = glm::rotate(local, swing * std::sin(phase), glm::normalize(glm::vec3(std::cos(phase * 0.7f), 0.3f, 1.0f)));
			model[joint] = joint == 0 ? local : model[joint - 1] * local;
		}
		return model;
	}

	// Entities that show one skinned mesh, each its own animator, in the poses the test sets.
	class CharacterScene
	{
	public:
		CharacterScene(SceneTestAssets& assets, SkinSource source, AssetHandle material = UUID::Null())
			: m_Assets(assets), m_Source(std::move(source)), m_Mesh(assets.Add(m_Source.Skinned, "Character")), m_Material(material)
		{
			AddNeutralPostProcess(Contents);
			REQUIRE(Contents.RegisterService<ISkinningPoses>(Poses));
		}

		~CharacterScene()
		{
			Contents.UnregisterService<ISkinningPoses>(Poses);
		}

		CharacterScene(const CharacterScene&) = delete;
		CharacterScene& operator=(const CharacterScene&) = delete;

		Entity Add(const glm::vec3& position, const glm::vec3& rotation = glm::vec3(0.0f), const glm::vec3& scale = glm::vec3(1.0f))
		{
			Entity entity = AddMesh(Contents, m_Mesh, m_Material, position, "Character " + std::to_string(Characters.size()));
			entity.GetComponent<TransformComponent>().Rotation = glm::quat(rotation);
			entity.GetComponent<TransformComponent>().Scale = scale;
			entity.MarkModified<TransformComponent>();
			entity.AddComponent<SkinComponent>().Animator = entity.GetComponent<IDComponent>().ID;
			Characters.push_back(entity);
			return entity;
		}

		void SetPose(Entity entity, std::vector<glm::mat4> pose)
		{
			Poses.Poses[entity.GetHandle()] = std::move(pose);
			Poses.Versions[entity.GetHandle()] = ++Poses.Version;
		}

		// The characters in their poses of now (the bind pose without one), skinned on the CPU.
		Ref<Scene> BuildReference() const
		{
			Ref<Scene> reference = CreateRef<Scene>("Reference");
			AddNeutralPostProcess(*reference);
			for (Entity entity : Characters)
			{
				if (!entity.IsValid())
					continue;
				const auto pose = Poses.Poses.find(entity.GetHandle());
				const std::vector<glm::mat4> bind(m_Source.Skinned->GetSkinBinding()->Joints.size(), glm::mat4(1.0f));
				const Ref<Mesh> posed = m_Source.Pose(pose != Poses.Poses.end() ? m_Source.GetPalette(pose->second) : bind);
				Entity copy = AddMesh(*reference, m_Assets.Add(posed, "Reference"), m_Material, glm::vec3(0.0f), "Reference");
				copy.GetComponent<TransformComponent>() = entity.GetComponent<TransformComponent>();
				copy.MarkModified<TransformComponent>();
			}
			return reference;
		}

		AssetHandle GetMesh() const { return m_Mesh; }
		const SkinSource& GetSource() const { return m_Source; }
	public:
		Scene Contents;
		TestSkinningPoses Poses;
		std::vector<Entity> Characters;
	private:
		SceneTestAssets& m_Assets;
		SkinSource m_Source;
		AssetHandle m_Mesh;
		AssetHandle m_Material;
	};

}
