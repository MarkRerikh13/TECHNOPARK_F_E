/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadLaneAlignedRows.h" // FRoadAlignedRowStats
#include "RoadSurfaceRefine.h"   // FRoadSurfaceRefineStats

class FProgressCancel;

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FRoadDensityParams;

/**
 * SurfaceDensify -- run the density producers for the chosen mode, in the right order, once.
 *
 * The one entry point BuildStages::RefineSurfaces calls. It exists so the stage file stays what its header
 * promises -- the ORDER of the build and nothing else -- instead of growing knowledge of which strategies
 * exist and how they compose.
 *
 * What it owns, and why none of it belongs in a producer:
 *   * the shared FRoadSurfacePointSink, built ONCE: both producers query the same segment and polygon
 *     indices and spend the same budget, so two roads' worth of index building is saved and neither producer
 *     can quietly spend the whole runaway backstop;
 *   * the ORDER -- rows first, refinement second. Refinement is the finisher: it repairs whatever the rows
 *     could not reach, which is what lets Aligned degrade to Refined locally instead of leaving bare strips;
 *   * the single Data.Vertices3d.SetNum, after EVERY producer. Doing it per producer is how a half-grown
 *     array reaches the claim stage and gets indexed out of bounds.
 */
namespace SurfaceDensify
{
	struct FResult
	{
		/** The refiner's own count, split into the seed lattice and the repair rounds. */
		FRoadSurfaceRefineStats Refine;

		/** Everything the row producer reported, including WHY lanes came out without rows. Meaningful in
		 *  Aligned mode only. */
		FRoadAlignedRowStats Rows;

		bool bBudgetExhausted = false;

		/** The size actually VARIED. Not the same as "the settings asked for grading": Aligned forces uniform,
		 *  a scope with no contour falls back to uniform, and meta.road.RefineGrading 0 turns it off for an
		 *  A/B. The log reports what happened, not what was requested. */
		bool bGraded = false;

		int32 Total() const { return Rows.Inserted + Refine.Total(); }
	};

	FResult Run(FRoadTriangulationData& Data, const FRoadDensityParams& Params, FProgressCancel* Progress);
}

} // namespace MetaRoad
