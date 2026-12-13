#pragma once

#include "Strata/Renderer/Material.h"
#include "Strata/Renderer/Texture.h"

namespace Strata
{

	// The built-in blockout material (BuiltinAssets::BlockoutMaterial) that the editor's Create menu gives its cubes and
	// planes: a light gray grid of meters, with lines every quarter meter, laid by the box projection in the entity's own
	// axes (MaterialUVProjection::BoxObject, a tile per meter), so a block of any size shows its size in meters.
	namespace BlockoutMaterial
	{
		// The grid's texture (BuiltinAssets::BlockoutGridTexture): one meter of c_GridTexels x c_GridTexels sRGB texels and
		// its mip chain.
		constexpr uint32_t c_GridTexels = 128;
		Ref<Texture> CreateGridTexture();

		// The material's properties, reading the grid through BuiltinAssets::BlockoutGridTexture.
		MaterialProperties GetProperties();
	}

}
