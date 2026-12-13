#include <doctest/doctest.h>

#include "Strata/Asset/BuiltinAssets.h"
#include "Strata/Renderer/MeshFactory.h"
#include "Strata/Renderer/RenderDecals.h"
#include "Strata/Renderer/RenderScene.h"
#include "Strata/Renderer/RendererComponents.h"
#include "Strata/Scene/Components.h"
#include "Strata/Scene/Entity.h"
#include "Strata/Scene/Scene.h"

#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <bit>
#include <cmath>
#include <limits>
#include <string>
#include <vector>

// Decals as render scene records (RenderDecals): their data from the entity and component, their drawing order, the material
// slots they hold, and the instance flag of mesh renderers that receive none.

using namespace Strata;

namespace
{

	Entity AddDecal(Scene& scene, const glm::vec3& position, AssetHandle material, int32_t sortOrder = 0)
	{
		Entity entity = scene.CreateEntity("Decal");
		entity.GetComponent<TransformComponent>().Translation = position;
		DecalComponent& decal = entity.AddComponent<DecalComponent>();
		decal.Material = material;
		decal.SortOrder = sortOrder;
		return entity;
	}

	void CheckRenderScene(const RenderScene& renderScene)
	{
		std::string error;
		CHECK_MESSAGE(renderScene.Validate(&error), error);
	}

	glm::vec3 ToBox(const RenderData::DecalData& data, const glm::vec3& point)
	{
		const glm::vec3 offset = point - glm::vec3(data.AxisX.w, data.AxisY.w, data.AxisZ.w);
		return glm::vec3(glm::dot(glm::vec3(data.AxisX), offset), glm::dot(glm::vec3(data.AxisY), offset), glm::dot(glm::vec3(data.AxisZ), offset));
	}

}

TEST_SUITE("Renderer.Decals")
{
	TEST_CASE("A decal's data maps its box to [-0.5, 0.5] and carries its fades, switches and material slot")
	{
		DecalComponent decal;
		decal.Size = glm::vec3(2.0f, 0.5f, 4.0f);
		decal.Opacity = 0.75f;
		decal.NormalFade = 60.0f;
		decal.EdgeFade = 0.25f;
		decal.AffectsNormal = false;
		decal.AffectsEmission = false;
		decal.FadeStart = 10.0f;
		decal.FadeEnd = 30.0f;
		const glm::mat4 world = glm::translate(glm::mat4(1.0f), glm::vec3(1.0f, 2.0f, 3.0f));
		RenderData::DecalData data;
		glm::vec4 bounds(0.0f);
		REQUIRE(RenderDecals::MakeData(world, decal, 7, data, bounds));
		CHECK(glm::all(glm::epsilonEqual(ToBox(data, glm::vec3(2.0f, 2.25f, 5.0f)), glm::vec3(0.5f), 1e-6f)));
		CHECK(glm::all(glm::epsilonEqual(ToBox(data, glm::vec3(0.0f, 1.75f, 1.0f)), glm::vec3(-0.5f), 1e-6f)));
		CHECK(glm::vec3(bounds) == glm::vec3(1.0f, 2.0f, 3.0f));
		CHECK(bounds.w == doctest::Approx(0.5f * std::sqrt(4.0f + 0.25f + 16.0f)));
		CHECK(data.Fades.x == 0.75f);
		CHECK(data.Fades.y == doctest::Approx(0.5f));
		CHECK(data.Fades.z == doctest::Approx(8.0f)); // Over a quarter of the half depth (0.125 in box units)
		CHECK(data.Fades.w == 30.0f);
		CHECK(data.Material.x == 7u);
		CHECK(data.Material.y == (RenderData::c_DecalAffectsColor | RenderData::c_DecalAffectsSurface));
		CHECK(std::bit_cast<float>(data.Material.z) == 10.0f);

		// Out-of-range values are clamped: no fade with distance without an end, the start within [0, end].
		decal.Opacity = 3.0f;
		decal.NormalFade = 120.0f;
		decal.EdgeFade = 0.0f;
		decal.FadeStart = 50.0f;
		decal.FadeEnd = 0.0f;
		REQUIRE(RenderDecals::MakeData(world, decal, 0, data, bounds));
		CHECK(data.Fades.x == 1.0f);
		CHECK(data.Fades.y == doctest::Approx(std::cos(glm::radians(DecalComponent::c_MaxNormalFade))));
		CHECK(data.Fades.z == 0.0f);
		CHECK(data.Fades.w == 0.0f);
		CHECK(data.Material.z == 0u);
		decal.FadeStart = 50.0f;
		decal.FadeEnd = 20.0f;
		REQUIRE(RenderDecals::MakeData(world, decal, 0, data, bounds));
		CHECK(std::bit_cast<float>(data.Material.z) == 20.0f);
	}

	TEST_CASE("A mirrored decal keeps its image unmirrored; a flat or non-finite one cannot draw")
	{
		DecalComponent decal;
		RenderData::DecalData plain;
		RenderData::DecalData mirrored;
		glm::vec4 bounds(0.0f);
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, plain, bounds));
		// Mirrored along Z: the mirror moves onto the box's X axis, so u and v keep their handedness with the projection's normal.
		REQUIRE(RenderDecals::MakeData(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, 1.0f, -1.0f)), decal, 0, mirrored, bounds));
		CHECK(glm::vec3(mirrored.AxisX) == -glm::vec3(plain.AxisX));
		CHECK(glm::vec3(mirrored.AxisZ) == -glm::vec3(plain.AxisZ));
		CHECK(glm::vec3(mirrored.AxisY) == glm::vec3(plain.AxisY));

		CHECK_FALSE(RenderDecals::MakeData(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, 0.0f, 1.0f)), decal, 0, plain, bounds));
		glm::mat4 broken(1.0f);
		broken[3][0] = std::numeric_limits<float>::quiet_NaN();
		CHECK_FALSE(RenderDecals::MakeData(broken, decal, 0, plain, bounds));
		decal.Size.x = std::numeric_limits<float>::infinity();
		CHECK_FALSE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, plain, bounds));
		// A size of 0 is the smallest box, still drawn.
		decal.Size = glm::vec3(0.0f);
		CHECK(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, plain, bounds));
	}

	TEST_CASE("Decal records are kept in drawing order from their components and transforms, holding their materials' slots")
	{
		Scene scene("Decals");
		const AssetHandle stain;
		const AssetHandle sign;
		Entity top = AddDecal(scene, glm::vec3(0.0f), stain, 5);
		Entity bottom = AddDecal(scene, glm::vec3(1.0f, 0.0f, 0.0f), sign, -2);
		Entity middle = AddDecal(scene, glm::vec3(2.0f, 0.0f, 0.0f), stain, 0);
		Entity unset = AddDecal(scene, glm::vec3(3.0f, 0.0f, 0.0f), UUID::Null());
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		const RenderDecals& decals = renderScene.GetDecals();
		REQUIRE(decals.GetCount() == 3); // Without a material a decal has no record
		CHECK(decals.GetEntity(0) == bottom.GetHandle());
		CHECK(decals.GetEntity(1) == middle.GetHandle());
		CHECK(decals.GetEntity(2) == top.GetHandle());
		CHECK(decals.Find(unset.GetHandle()) == RenderDecals::c_InvalidIndex);
		const uint32_t stainSlot = renderScene.FindMaterialSlot(stain);
		REQUIRE(stainSlot != RenderScene::c_InvalidIndex);
		CHECK(decals.GetData()[1].Material.x == stainSlot);
		CHECK(decals.GetData()[2].Material.x == stainSlot);
		CHECK(renderScene.GetMaterialHandle(decals.GetData()[0].Material.x) == sign);
		CHECK(decals.GetData()[1].AxisX.w == 2.0f);
		CheckRenderScene(renderScene);

		// A static sync changes nothing; a move, a new order and a material follow at the next sync.
		uint64_t version = decals.GetVersion();
		renderScene.Sync(nullptr);
		CHECK(decals.GetVersion() == version);
		middle.GetComponent<TransformComponent>().Translation.y = 4.0f;
		middle.MarkModified<TransformComponent>();
		renderScene.Sync(nullptr);
		CHECK(decals.GetVersion() != version);
		CHECK(decals.GetData()[decals.Find(middle.GetHandle())].AxisY.w == 4.0f);
		scene.GetRegistry().patch<DecalComponent>(bottom.GetHandle(), [](DecalComponent& decal) { decal.SortOrder = 10; });
		scene.GetRegistry().patch<DecalComponent>(unset.GetHandle(), [&](DecalComponent& decal) { decal.Material = sign; });
		renderScene.Sync(nullptr);
		REQUIRE(decals.GetCount() == 4);
		CHECK(decals.GetEntity(3) == bottom.GetHandle());
		CHECK(decals.GetData()[decals.Find(unset.GetHandle())].Material.x == renderScene.FindMaterialSlot(sign));
		CheckRenderScene(renderScene);

		// Equal orders go by the entity's ID.
		scene.GetRegistry().patch<DecalComponent>(top.GetHandle(), [](DecalComponent& decal) { decal.SortOrder = 0; });
		renderScene.Sync(nullptr);
		const uint32_t first = decals.Find(middle.GetHandle()) < decals.Find(top.GetHandle()) ? decals.Find(middle.GetHandle()) : decals.Find(top.GetHandle());
		CHECK(static_cast<uint64_t>(scene.GetRegistry().get<IDComponent>(decals.GetEntity(first)).ID)
			< static_cast<uint64_t>(scene.GetRegistry().get<IDComponent>(decals.GetEntity(first + 1)).ID));
		CheckRenderScene(renderScene);

		// Inactive decals have no record until they are active again; removed and destroyed ones give their slots back.
		middle.SetActive(false);
		renderScene.Sync(nullptr);
		CHECK(decals.Find(middle.GetHandle()) == RenderDecals::c_InvalidIndex);
		middle.SetActive(true);
		renderScene.Sync(nullptr);
		CHECK(decals.Find(middle.GetHandle()) != RenderDecals::c_InvalidIndex);
		bottom.RemoveComponent<DecalComponent>();
		scene.DestroyEntity(unset);
		renderScene.Sync(nullptr);
		CHECK(decals.GetCount() == 2);
		CHECK(renderScene.FindMaterialSlot(sign) == RenderScene::c_InvalidIndex);
		CHECK(renderScene.FindMaterialSlot(stain) == stainSlot);
		CheckRenderScene(renderScene);

		// A write without a signal is a difference Validate names (Debug syncs assert on it).
		top.GetComponent<DecalComponent>().Opacity = 0.5f;
		std::string error;
		CHECK_FALSE(renderScene.Validate(&error));
		CHECK(error.find("decal record") != std::string::npos);
		top.MarkModified<DecalComponent>();
		renderScene.Sync(nullptr);
		CheckRenderScene(renderScene);

		// A copied scene's clone has the same records, and each follows its own scene.
		Ref<Scene> source = CreateRef<Scene>("Source");
		Entity puddle = AddDecal(*source, glm::vec3(0.0f), stain);
		RenderScene::Get(*source).Sync(nullptr);
		Ref<Scene> copy = Scene::Copy(source);
		RenderScene* clone = RenderScene::Find(*copy);
		REQUIRE(clone);
		CHECK(clone->GetDecals().GetCount() == 1);
		Entity copiedPuddle = copy->GetEntityByUUID(puddle.GetUUID());
		copy->GetRegistry().patch<DecalComponent>(copiedPuddle.GetHandle(), [](DecalComponent& decal) { decal.Opacity = 0.25f; });
		clone->Sync(nullptr);
		CHECK(clone->GetDecals().GetData()[0].Fades.x == 0.25f);
		CHECK(RenderScene::Get(*source).GetDecals().GetData()[0].Fades.x == 1.0f);
		CheckRenderScene(*clone);
	}

	TEST_CASE("A long decal streams its textures by its longer side")
	{
		DecalComponent decal;
		decal.Size = glm::vec3(4.0f, 1.0f, 0.5f); // A road line: 4 m along X, 0.5 m along Z
		RenderData::DecalData data;
		glm::vec4 bounds(0.0f);
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, data, bounds));
		// One texture width per 4 m: a texel spreads over the most pixels along the length, which needs the finest level.
		CHECK(RenderDecals::GetTextureUnitsPerMeter(data) == doctest::Approx(0.25f));
		decal.Size = glm::vec3(0.5f, 1.0f, 4.0f);
		REQUIRE(RenderDecals::MakeData(glm::rotate(glm::mat4(1.0f), 1.0f, glm::vec3(0.0f, 1.0f, 0.0f)), decal, 0, data, bounds));
		CHECK(RenderDecals::GetTextureUnitsPerMeter(data) == doctest::Approx(0.25f));
	}

	TEST_CASE("A decal that changes nothing is told apart: every switch off, or no opacity")
	{
		DecalComponent decal;
		RenderData::DecalData data;
		glm::vec4 bounds(0.0f);
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, data, bounds));
		CHECK(RenderDecals::ChangesSurfaces(data));
		decal.Opacity = 0.0f;
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, data, bounds));
		CHECK_FALSE(RenderDecals::ChangesSurfaces(data));
		decal.Opacity = 1.0f;
		decal.AffectsColor = false;
		decal.AffectsNormal = false;
		decal.AffectsSurface = false;
		decal.AffectsEmission = false;
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, data, bounds));
		CHECK_FALSE(RenderDecals::ChangesSurfaces(data));
		decal.AffectsEmission = true;
		REQUIRE(RenderDecals::MakeData(glm::mat4(1.0f), decal, 0, data, bounds));
		CHECK(RenderDecals::ChangesSurfaces(data));
	}

	TEST_CASE("A decal under a parent follows it, also when a sync reads every transform")
	{
		Scene scene("Parents");
		const AssetHandle stain;
		Entity prop = scene.CreateEntity("Prop");
		Entity decal = AddDecal(scene, glm::vec3(0.0f, 1.0f, 0.0f), stain);
		scene.SetParent(decal, prop, false);
		Entity sleeping = AddDecal(scene, glm::vec3(0.0f), stain);
		sleeping.SetActive(false);
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		const RenderDecals& decals = renderScene.GetDecals();
		REQUIRE(decals.Find(decal.GetHandle()) != RenderDecals::c_InvalidIndex);
		CHECK(decals.Find(sleeping.GetHandle()) == RenderDecals::c_InvalidIndex);

		// The parent moves: the decal's record follows at the next sync (its world transform changed, not its own component).
		prop.GetComponent<TransformComponent>().Translation = glm::vec3(5.0f, 0.0f, 0.0f);
		prop.MarkModified<TransformComponent>();
		renderScene.Sync(nullptr);
		const RenderData::DecalData& moved = decals.GetData()[decals.Find(decal.GetHandle())];
		CHECK(glm::vec3(moved.AxisX.w, moved.AxisY.w, moved.AxisZ.w) == glm::vec3(5.0f, 1.0f, 0.0f));
		CheckRenderScene(renderScene);

		// More changes than the scene logs (Scene::c_MaxTransformChanges): the sync reads every decal, those without a record too.
		std::vector<Entity> crowd;
		for (size_t index = 0; index <= Scene::c_MaxTransformChanges; index++)
			crowd.push_back(scene.CreateEntity("Crowd"));
		renderScene.Sync(nullptr);
		for (Entity entity : crowd)
		{
			entity.GetComponent<TransformComponent>().Translation.y = 1.0f;
			entity.MarkModified<TransformComponent>();
		}
		prop.GetComponent<TransformComponent>().Translation = glm::vec3(-3.0f, 0.0f, 0.0f);
		prop.MarkModified<TransformComponent>();
		sleeping.SetActive(true);
		renderScene.Sync(nullptr);
		const RenderData::DecalData& again = decals.GetData()[decals.Find(decal.GetHandle())];
		CHECK(glm::vec3(again.AxisX.w, again.AxisY.w, again.AxisZ.w) == glm::vec3(-3.0f, 1.0f, 0.0f));
		CHECK(decals.Find(sleeping.GetHandle()) != RenderDecals::c_InvalidIndex);
		CheckRenderScene(renderScene);
	}

	TEST_CASE("Thousands of decals come, change places and go in one sync each, in drawing order")
	{
		Scene scene("Many");
		const AssetHandle stain;
		const AssetHandle sign;
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		std::vector<Entity> entities;
		constexpr int32_t c_Count = 3000;
		for (int32_t index = 0; index < c_Count; index++)
			entities.push_back(AddDecal(scene, glm::vec3(static_cast<float>(index), 0.0f, 0.0f), index % 3 == 0 ? sign : stain, (index * 7919) % 41 - 20));
		renderScene.Sync(nullptr);
		const RenderDecals& decals = renderScene.GetDecals();
		CHECK(decals.GetCount() == static_cast<uint32_t>(c_Count));
		CheckRenderScene(renderScene);

		// Destroyed decals leave holes until the next sync, which drops them in one pass.
		for (int32_t index = 0; index < c_Count; index += 2)
			scene.DestroyEntity(entities[static_cast<size_t>(index)]);
		CHECK(decals.GetCount() == static_cast<uint32_t>(c_Count));
		uint32_t holes = 0;
		for (uint32_t record = 0; record < decals.GetCount(); record++)
			holes += decals.GetEntity(record) == entt::null ? 1u : 0u;
		CHECK(holes == static_cast<uint32_t>(c_Count / 2));
		CheckRenderScene(renderScene);
		renderScene.Sync(nullptr);
		CHECK(decals.GetCount() == static_cast<uint32_t>(c_Count / 2));
		CheckRenderScene(renderScene);

		// New orders for some, a new material and a move for others, and new decals, all in one sync.
		for (int32_t index = 1; index < c_Count; index += 2)
		{
			Entity entity = entities[static_cast<size_t>(index)];
			if (index % 4 == 1)
				scene.GetRegistry().patch<DecalComponent>(entity.GetHandle(), [index](DecalComponent& decal) { decal.SortOrder = 20 - index % 37; });
			else if (index % 8 == 3)
				scene.GetRegistry().patch<DecalComponent>(entity.GetHandle(), [&](DecalComponent& decal) { decal.Material = sign; });
			else
			{
				entity.GetComponent<TransformComponent>().Translation.z = 2.0f;
				entity.MarkModified<TransformComponent>();
			}
		}
		for (int32_t index = 0; index < 500; index++)
			AddDecal(scene, glm::vec3(0.0f, static_cast<float>(index), 0.0f), stain, index % 9 - 4);
		renderScene.Sync(nullptr);
		CHECK(decals.GetCount() == static_cast<uint32_t>(c_Count / 2 + 500));
		CheckRenderScene(renderScene);

		// A decal added and then given another order within one sync's window has one record.
		Entity late = AddDecal(scene, glm::vec3(0.0f), stain, 3);
		scene.GetRegistry().patch<DecalComponent>(late.GetHandle(), [](DecalComponent& decal) { decal.SortOrder = -3; });
		late.GetComponent<TransformComponent>().Translation.x = 1.0f;
		late.MarkModified<TransformComponent>();
		renderScene.Sync(nullptr);
		CHECK(decals.GetCount() == static_cast<uint32_t>(c_Count / 2 + 501));
		CheckRenderScene(renderScene);

		// All of them gone: no record and no slot left.
		std::vector<Entity> remaining;
		for (const entt::entity handle : scene.GetRegistry().view<DecalComponent>())
			remaining.push_back(Entity(handle, &scene));
		scene.DestroyEntities(remaining);
		renderScene.Sync(nullptr);
		CHECK(decals.GetCount() == 0);
		CHECK(renderScene.FindMaterialSlot(stain) == RenderScene::c_InvalidIndex);
		CHECK(renderScene.FindMaterialSlot(sign) == RenderScene::c_InvalidIndex);
		CheckRenderScene(renderScene);
	}

	TEST_CASE("A mesh renderer that receives no decals flags its instances, and changing it is a proxy change")
	{
		Scene scene("ReceiveDecals");
		Entity cube = scene.CreateEntity("Cube");
		cube.AddComponent<MeshRendererComponent>().Mesh = BuiltinAssets::CubeMesh;
		RenderScene& renderScene = RenderScene::Get(scene);
		renderScene.Sync(nullptr);
		renderScene.SetMeshLayout(renderScene.GetMeshesWithoutBounds()[0], *MeshFactory::CreateCube());
		const uint32_t proxy = renderScene.FindProxy(cube.GetHandle());
		const auto instanceFlags = [&]() { return renderScene.GetInstances()[renderScene.GetFirstInstance(proxy)].Flags; };
		CHECK((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::NoDecals) == 0);
		CHECK(instanceFlags() == 0u);

		const uint64_t before = renderScene.GetProxyVersion();
		cube.GetComponent<MeshRendererComponent>().ReceiveDecals = false;
		cube.MarkModified<MeshRendererComponent>();
		CHECK(renderScene.Sync(nullptr) == 1);
		CHECK((renderScene.GetProxyFlags(proxy) & RenderProxyFlags::NoDecals) != 0);
		// Not a flag of the GPU's proxy records, whose override slot starts above them.
		CHECK((RenderProxyFlags::NoDecals & RenderProxyFlags::GPUFlags) == 0);
		CHECK(instanceFlags() == RenderData::c_InstanceNoDecals);
		std::vector<uint32_t> changes;
		REQUIRE(renderScene.GetProxyChanges(before, changes));
		CHECK(changes == std::vector<uint32_t> { proxy });
		CheckRenderScene(renderScene);

		// An unsignaled write is a difference Validate names.
		cube.GetComponent<MeshRendererComponent>().ReceiveDecals = true;
		std::string error;
		CHECK_FALSE(renderScene.Validate(&error));
		cube.MarkModified<MeshRendererComponent>();
		renderScene.Sync(nullptr);
		CHECK(instanceFlags() == 0u);
		CheckRenderScene(renderScene);
	}
}
