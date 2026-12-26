#ifndef STRATA_PLANAR_MOTION_SLANG
#define STRATA_PLANAR_MOTION_SLANG

// What Effects/PlanarSurfaces.comp writes for a pixel whose reflected image has no known motion (none, or one whose picture is new);
// motion is in UV units, never more than a few.
#define ST_NO_REFLECTED_MOTION 1000.0

// And for one whose image no place of moving ripples showed a frame ago (where waves fold it): outside every history.
#define ST_LOST_REFLECTED_MOTION -1000.0

bool HasReflectedMotion(float2 motion)
{
	return motion.x < 0.5 * ST_NO_REFLECTED_MOTION;
}

bool IsReflectionLost(float2 motion)
{
	return motion.x < 0.5 * ST_LOST_REFLECTED_MOTION;
}

#endif
