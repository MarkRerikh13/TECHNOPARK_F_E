/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h" // TConstArrayView

namespace MetaRoad
{

/**
 * THE HISTOGRAM. How many decals are stacked on one triangle -- the whole distribution, not an average, because a
 * mesh decal in MD_DeferredDecal costs one layer of overdraw per copy and the distribution is what chooses N.
 * Counted per base-mesh triangle, the unit the budget can act on (FDecalsOp emits or withholds triangles). The
 * junction interior is not counted: one submesh over triangles no polygon claims, disjoint from every lane decal,
 * with no polygon and so no priority for a budget to weigh [D11].
 */
struct FDecalOverlapStats
{
	/** Triangles carrying at least one decal. */
	int32 Triangles = 0;

	/** (polygon, triangle) pairs emitted -- the layer count the GPU actually pays for. */
	int32 Claims = 0;

	/** The deepest stack found, and one triangle that has it. Ties go to the lowest TID, so the report is the
	 *  same between two builds of the same road. */
	int32 WorstCover = 0;
	int32 WorstTID = INDEX_NONE;

	/** Buckets[k] == triangles covered exactly (k + 1) times, sized to WorstCover. The tail is never lumped
	 *  into an "x4+": a lumped tail hides precisely the numbers that would choose N. */
	TArray<int32> Buckets;

	/** Claims a cap of N would refuse to emit: sum over k > N of (k - N) * (triangles covered k times). The
	 *  saving the histogram alone predicts; the cut's DroppedClaims is reached by different code over the same
	 *  data [D11]. */
	//~ METAROADMESHBUILD_API on these exports only so MetaRoadTests can ask the histogram what it says
	//~ (MetaRoad.Decal.OverlapHistogram). They stay private to the build core; the test reaches in, the
	//~ rule does not move out -- same direction as the density tier's PrivateIncludePaths entry.
	METAROADMESHBUILD_API int32 ClaimsOverCap(int32 Cap) const;

	/** Triangles covered more than Cap times: what the budget's exceptions left over the cap, and, asked with
	 *  Cap + 1, what sits above the ceiling no rule may exceed. */
	METAROADMESHBUILD_API int32 TrianglesOverCap(int32 Cap) const;
};

/** Pure: the histogram of a per-TID cover array. No world, no mesh -- TriCoverCount is the whole input. */
METAROADMESHBUILD_API FDecalOverlapStats MeasureDecalOverlap(TConstArrayView<uint8> TriCoverCount);

/**
 * The one-line build report, beside `surface tilt` and `lane Alpha0`. It always spells out the worst, including
 * when the worst is 1 and there is no overlap anywhere: a diagnostic that prints nothing when it finds nothing
 * cannot be told apart from one that did not run.
 *
 * @param WorstAt world position of Stats.WorstTID, or zero when there is none.
 */
METAROADMESHBUILD_API FString DescribeDecalOverlap(const FDecalOverlapStats& Stats, const FVector& WorstAt);

} // namespace MetaRoad
