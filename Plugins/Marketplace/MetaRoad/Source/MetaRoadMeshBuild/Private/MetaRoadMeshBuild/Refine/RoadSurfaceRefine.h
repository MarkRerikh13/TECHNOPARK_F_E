/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadSurfacePointSink.h"

class FProgressCancel;

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FRoadDensityParams;
	class FRoadSizingField;

/**
 * FRoadSurfaceRefineParams -- the QUALITY constants, private to the refiner and derived from the shared
 * density params. Nothing else needs them; the row producer has its own, differently shaped, set.
 */
struct FRoadSurfaceRefineParams
{
	/**
	 * The COARSE target edge length -- the user's TargetEdgeLength, unscaled. 0 = inactive.
	 *
	 * The refiner's quality radii are no longer stored, because they are no longer constants: RTarget, RPack
	 * and DSeg are all fixed RATIOS of the target size AT A POINT, and the size comes from FRoadSizingField.
	 * The ratios themselves are unchanged and live in one place in the .cpp -- see FLocalSize::FromH.
	 *
	 * SO THIS IS AN ACTIVITY FLAG, not the size law's ceiling any more. The pass reads every size, coarse end
	 * included, from the FRoadSizingField it is handed; nothing here is consulted for a size. It kept a FineH
	 * and a GradingSlope beside it for a while after that stopped being true -- a third copy of the law whose
	 * FineH was even clamped differently from the field's, and which no line of the refiner read.
	 */
	double CoarseH = 0.0;

	/**
	 * Seed lattice pitch as a fraction of the LOCAL target size.
	 *
	 * DELIBERATELY BELOW 1, exactly as the Aligned row pitch is: a triangular lattice of side h produces
	 * Delaunay triangles of circumradius h/sqrt(3), which at h == the local target IS RTarget to the last bit,
	 * and the size criterion then decides on rounding noise. See From() for the full arithmetic -- it is the
	 * whole reason this factor exists, and it now multiplies a local size rather than a global one.
	 */
	double SeedFactor = 0.95;

	/**
	 * DIAGNOSTIC multiplier on the size criterion: a triangle is refined when Radius > RTarget * this. 1.0 =
	 * the exact predicate, which is what ships; meta.road.RefineRadiusEpsilon moves it.
	 *
	 * It exists to settle "is this pass tripping over an exact threshold?" without a rebuild, which is the
	 * question the seed-lattice margin was added to answer. It is NOT the fix -- the fix is to keep the input
	 * off the threshold in the first place (SeedPitch), because a tolerance only hides a degeneracy that also
	 * shows up in the packing test.
	 */
	double RadiusTolerance = 1.0;

	/** Repair rounds after the seed. Each one costs a full FDelaunay2::Triangulate -- 5.6 has no incremental
	 *  vertex insertion (Delaunay2.h:184 is a live TODO), so there is no cheaper way to re-measure. */
	int32 MaxRounds = 3;

	bool IsActive() const { return CoarseH > 0.0; }

	//~ EXPORTED for MetaRoadTests, same fence as FRoadDensityParams::FromSettings: the header stays private so
	//~ nobody outside derives a size, but the seed margin is the one constant in this feature that looks
	//~ arbitrary and would be "simplified" back to 1.0, so its regression test has to read the REAL SeedFactor
	//~ rather than a copy of the literal.
	static METAROADMESHBUILD_API FRoadSurfaceRefineParams From(const FRoadDensityParams& Density);
};

/**
 * What the pass did, split by PHASE -- the seed lattice and the repair rounds fail in different ways and the
 * total hides which one is misbehaving.
 *
 * A healthy Refined build is nearly all Seed: the lattice is finer than the criterion, so the rounds only have
 * the fringe where it meets a boundary left to do. Repair running away instead (or Rounds hitting MaxRounds on
 * an ordinary fill) means triangles keep coming back over RTarget -- which is what an input sitting exactly ON
 * the threshold looks like from here.
 */
struct FRoadSurfaceRefineStats
{
	int32 SeedInserted = 0;
	int32 RepairInserted = 0;

	/** Repair rounds that actually placed something. */
	int32 Rounds = 0;

	/**
	 * The round loop stopped at MaxRounds with the last round still placing points, i.e. it did NOT converge --
	 * as opposed to the normal exit, a round that accepts nothing.
	 *
	 * Reported because the cap is otherwise a SILENT truncation, and "3 rounds" reads like a healthy number
	 * rather than like "we ran out". It does not by itself mean anything is wrong: a fourth round may well have
	 * accepted nothing too. It means the log cannot tell you, and that difference has cost debugging time here
	 * before.
	 */
	bool bRoundsExhausted = false;

	int32 Total() const { return SeedInserted + RepairInserted; }
};

/**
 * SurfaceRefine -- fill a surface with well-shaped triangles at a chosen size, direction-blind.
 *
 * A world-anchored triangular seed, then up to MaxRounds of circumcentre insertion into oversized filled
 * triangles. Everything goes through the shared FRoadSurfacePointSink, so this pass adds only ISOLATED
 * vertices and touches no edge -- which is its entire safety argument.
 *
 * WHY THE TRIANGLES COME OUT WELL SHAPED. For any triangle, sin(theta_min) = e_min / (2R). The pass enforces
 * R <= RTarget for every triangle it can repair, and e_min >= RPack for every edge it creates. With
 * RPack == RTarget that gives sin(theta_min) >= 1/2, i.e. theta_min >= 30 degrees, and e_max <= 1.155*H.
 *
 * UNDER GRADING THAT BOUND WEAKENS, BY A KNOWN AMOUNT. Both radii are still equal at any single point, but a
 * triangle can now take its shortest edge from a fine region and its circumradius from a coarse one. Because
 * the size law is Slope-Lipschitz (it is built from a distance, and a distance is 1-Lipschitz), the damage is
 * bounded: sin(theta_min) >= (1 - Slope/sqrt(3))/2, i.e. ~20.8 degrees at the steepest slope the settings
 * allow and exactly 30 degrees at Slope 0. FRoadDensityParams::ResolveGrading derives it and clamps the slope
 * so it stays a guarantee.
 *
 * THE GUARANTEE IS CONDITIONAL ON THE INPUT, and honestly so. Two vertices the pass did not create and that
 * sit closer together than RPack still bound a sliver: two roads crossing at a shallow angle, a welded mark
 * line a few centimetres off a lane edge, a lane tapering to zero width. The pass never creates a new one --
 * that is the strongest claim available without deleting input vertices, which the hug contract forbids.
 *
 * IT KNOWS NOTHING ABOUT THE DENSITY MODE, and that is deliberate. In Aligned mode the row producer runs first
 * and builds a grid fine enough that neither the seed nor any repair round finds anything to do inside it (see
 * FRoadDensityParams::FromSettings for the arithmetic) -- so this pass needs no exemption, and it still
 * repairs anywhere the rows under-delivered. An exemption would have made every such gap permanent.
 *
 * @return the vertices inserted, split into the seed phase and the repair rounds.
 */
namespace SurfaceRefine
{
	/** @param Sizing the size law, already built (uniform is a valid state, not a missing one). */
	FRoadSurfaceRefineStats Run(FRoadTriangulationData& Data, FRoadSurfacePointSink& Sink,
	                            const FRoadSurfaceRefineParams& Params, const FRoadSizingField& Sizing,
	                            FProgressCancel* Progress);
}

} // namespace MetaRoad
