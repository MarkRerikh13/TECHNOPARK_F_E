/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/RoadSurfaceDensity.h"

namespace MetaRoad
{
	struct FRoadTriangulationParams;

/**
 * FRoadDensityParams -- what the whole densification agrees on, derived from the user settings ONCE.
 *
 * THE ONE PLACE THE SETTINGS ARE COMBINED. Two producers and the boundary conditioner all need the same H and
 * the same notion of "off"; deriving it separately in each was how the previous scheme grew a second dial that
 * could contradict the first. Everything narrower than this -- the refiner's quality radii, the row producer's
 * pitch and admission radii -- is derived FROM this, privately, by whoever needs it.
 */
struct FRoadDensityParams
{
	/**
	 * Grid pitch / conditioner max edge length, cm. 0 = the whole feature is off and the build is bit-identical
	 * to before it existed.
	 *
	 * NOT simply the user's TargetEdgeLength in Aligned mode -- see FromSettings for why it is smaller there.
	 */
	double H = 0.0;

	/**
	 * The user's TargetEdgeLength, unscaled.
	 *
	 * The refiner derives EVERYTHING of its own from this and never from H -- its quality radii and its seed
	 * pitch alike. That is not a shortcut, it is what makes the two modes share one refiner: deriving the
	 * criterion from a scaled H cancels the scaling. See FRoadSurfaceRefineParams::From. The row producer is
	 * the one that works in H, because H *is* its pitch.
	 */
	double UserTargetEdgeLength = 0.0;

	/**
	 * Target edge length AT the outer contour, cm -- the FINE end of the ramp.
	 *
	 * Always set, and equal to UserTargetEdgeLength when grading is off, so every consumer has ONE code path:
	 * an ungraded build is the special case h(P) == const, not a separate branch. IsGraded() exists for the
	 * places that can skip building a spatial index, never for the places that compute a size.
	 */
	double EdgeH = 0.0;

	/**
	 * Slope of the size ramp, dimensionless:  h(P) = clamp(EdgeH + Slope*dist(P, contour), EdgeH, H).
	 * 0 = uniform.
	 *
	 * THE ONE QUALITY KNOB, because it is what the 30-degree guarantee degrades with. A distance-based size
	 * function is Slope-Lipschitz by construction, which gives sin(thetaMin) >= (1 - Slope/sqrt(3))/2 -- see
	 * FromSettings. That is also why it is clamped rather than trusted.
	 */
	double GradingSlope = 0.0;

	/** The steepest ramp allowed: at 0.5 the angle floor is ~20.8 degrees, which is the least this pipeline is
	 *  willing to promise. A step function (infinite slope) has no floor at all. */
	static constexpr double MaxGradingSlope = 0.5;


	ESurfaceDensityMode Mode = ESurfaceDensityMode::Refined;

	/**
	 * Does a lane running out MID-ROAD count as an edge of the asphalt? Mirrors the user setting of the same
	 * name, and it lives here because it genuinely steers density: the sizing field excuses exempt cap
	 * polylines from attracting any (FRoadSizingField::BuildForScope).
	 *
	 * It is carried through this struct rather than read from FRoadTriangulationParams at the point of use for
	 * the reason this struct exists at all -- one place combines the settings. That it reads like a Cross
	 * Section property is a UI accident worth knowing about, not a reason for density to source it privately:
	 * the classification is shared with the gutter deliberately, so that density does not land where nothing
	 * bends. The gutter's own master switch (bEdgeProfile) is NOT shared, and must not be.
	 */
	bool bLaneCutsAreEdges = true;

	/** Runaway backstop shared by EVERY producer: a tiny H over a city-sized scope would otherwise allocate for
	 *  hours. One budget, spent by whoever runs first. */
	int32 MaxNewVertices = 500000;

	bool IsActive() const { return H > 0.0; }

	/**
	 * True only when the size actually varies. Use it to skip BUILDING a spatial index, never to branch a size
	 * computation -- EdgeH and GradingSlope are valid either way.
	 *
	 * Deliberately says nothing about the COARSE end. That end is H for the conditioner and
	 * UserTargetEdgeLength for the refiner, and conflating the two is exactly the mistake the Aligned factor
	 * already punishes once (see FromSettings); each consumer passes its own.
	 */
	bool IsGraded() const { return IsActive() && GradingSlope > 0.0 && EdgeH > 0.0; }

	/**
	 * The FINEST max-edge-length this scope would ever hand the boundary conditioner, in the conditioner's own
	 * units. Ungraded that is H; graded it is the fine end of the ramp, scaled the same way H is.
	 *
	 * EXISTS FOR ONE CALLER: the cross-scope agreement on a shared end cap (FRoadExternalSeamDensity), which
	 * reduces this over the roads meeting at a joint. Two scopes must arrive at the same number from the same
	 * settings, so the conversion has to be spelled once rather than re-derived at the joint.
	 *
	 * IN CONDITIONER UNITS, AND THAT IS THE WHOLE POINT. Aligned resolves H = UserTargetEdgeLength * 0.7757
	 * while Refined uses it verbatim, so comparing the AUTHORED Triangle Size across a joint would apply that
	 * factor on one side and not the other.
	 *
	 * The ungraded branch returns H bit-exactly rather than going through the same multiply. EdgeH equals
	 * UserTargetEdgeLength there, so EdgeH * (H / UserTargetEdgeLength) is H only up to an ulp -- and one ulp
	 * changes ceil(L/H) whenever L/H sits on an integer, which is precisely the case a cap of whole metres
	 * against a round Triangle Size lands in.
	 */
	double ConditionerFinestH() const
	{
		if (!IsActive())
		{
			return 0.0;
		}
		if (!IsGraded() || UserTargetEdgeLength <= 0.0)
		{
			return H;
		}
		return EdgeH * (H / UserTargetEdgeLength);
	}

	//~ EXPORTED, though the header stays private. The two are different fences: the header's LOCATION is what
	//~ keeps callers from deriving their own sizes (the reason this struct exists), while the export table only
	//~ decides what can be LINKED. MetaRoadTests reaches in through a PrivateIncludePaths entry and needs the
	//~ symbol; nothing else can even include this file.
	static METAROADMESHBUILD_API FRoadDensityParams FromSettings(const FRoadTriangulationParams& Params);

private:
	/** The grading half of FromSettings, split out only because the Lipschitz argument it carries is long. */
	static void ResolveGrading(FRoadDensityParams& P, const FRoadTriangulationParams& Params);
};

} // namespace MetaRoad
