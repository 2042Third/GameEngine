#ifndef STRATA_PLANAR_MOTION_SLANG
#define STRATA_PLANAR_MOTION_SLANG

// What Effects/PlanarSurfaces.comp writes for a pixel whose reflected image has no known motion (none, or one whose picture is new);
// motion is in UV units, never more than a few.
#define ST_NO_REFLECTED_MOTION 1000.0

bool HasReflectedMotion(float2 motion)
{
	return motion.x < 0.5 * ST_NO_REFLECTED_MOTION;
}

#endif
