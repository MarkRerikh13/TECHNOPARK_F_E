/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "DecalCutSelection.h" // FDecalRutCoincidenceRule, FDecalCutPlan
#include "DecalEndKinship.h"
#include "DecalKeys.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;
	struct FRoadVertexInfo;
	struct FDecalClaimTable;

/** The switches and numbers the colour field reads. Every one is a UPROPERTY of the decal tool; see there. */
struct FDecalColorRules
{
	bool bDimOnOverlap = true;
	bool bDimOnKinOverlap = true;
	bool bDimOnStrangerOverlap = true;
	bool bKinshipAtEnds = true;
	bool bDimAtCuts = true;
	bool bDimOnLaneWidth = true;
	bool bAverageAcrossTriangles = true;
	double LaneWidthMin = 300.0;
	double LaneWidthMax = 450.0;
	double LaneWidthFalloff = 150.0;
	FDecalRutCoincidenceRule Coincidence;
};

/**
 * THE COLOUR FIELD. How much of one decal's strength each corner of each decal draws, resolved per vertex: the
 * strongest of three weakenings (Weakest) -- shared with a coincident copy, outside the authored width band, near
 * a seam the budget cut -- averaged per vertex within one lane. A cut seam takes the exact corner value (there the
 * error draws a line) and the two sides of another lane's end are averaged apart, which holds the sum at one on
 * a cap ring [D9]. Built once; the mesh writer and every probe ask this one object, so they cannot disagree [D10].
 */
class FDecalColorField
{
public:
	FDecalColorField(
		const FRoadTriangulationData& InData,
		const FDecalClaimTable& InTable,
		const FDecalCutPlan& InPlan,
		const FDecalEndKinship& InKinship,
		const FDecalColorRules& Rules);

	/** The per-vertex means over every kept claim, and the spread each (decal, vertex) shows across its own
	 *  triangles. Without it every vertex resolves to 0 -- the field of a build that does not want the mask. */
	void Build();

	/** 1/N of one decal's strength at this corner, N weighed by rut coincidence and by the cut's fade. */
	float Share(const FProceduralPolygon* Poly, int32 TID, int32 VID) const;
	/** How much this vertex is faded for sitting on a lane outside the authored width band. */
	float WidthMask(const FProceduralPolygon* Poly, int32 VID) const;
	/** The cut fade at a (polygon, vertex), 0 where the budget cut nothing away. */
	float SeamFadeAt(const FProceduralPolygon* Poly, int32 VID) const;
	/** How much this decal is weakened at one corner: the strongest of the three reasons. */
	float Weakest(const FProceduralPolygon* Poly, int32 TID, int32 VID) const;
	/** The one resolver of a vertex's final weakening: exact at a cut seam, the mean elsewhere. */
	float Resolve(const FProceduralPolygon* Poly, int32 TID, int32 VID) const;

	/** How much two decals' ruts land on one another at this vertex; see FDecalRutCoincidenceRule. */
	float Coincidence(const FProceduralPolygon* A, const FProceduralPolygon* B, int32 VID) const;
	/** Do two decals meet at a joint, at either of their ends -- a property of the pair, not of where you stand. */
	bool AreConnected(int32 SlotA, int32 SlotB) const;
	/** Does this triangle lie on the near side of somebody else's end, as seen from this decal at this vertex? */
	bool BeforeSomeonesEnd(int32 Slot, int32 TID, int32 VID) const;

	/** Per (decal, vertex): the least and the most its own triangles asked for -- the steps probe's input. */
	const TMap<FDecalLaneVertexKey, TPair<float, float>>& Spread() const { return WeakestRange; }

private:
	const FRoadTriangulationData& Data;
	const FDecalClaimTable& Table;
	const FDecalCutPlan& CutPlan;
	const FDecalEndKinship& Kinship;

	const bool bDimOnOverlap;
	const bool bDimOnKinOverlap;
	const bool bDimOnStrangerOverlap;
	const bool bKinshipAtEnds;
	const bool bDimAtCuts;
	const bool bDimOnLaneWidth;
	const bool bAverageAcrossTriangles;
	const double BandMin;
	const double BandMax;
	const double BandFalloff;
	const FDecalRutCoincidenceRule CoincidenceRule;

	TMap<int32, TArray<int32, TInlineAllocator<2>>> RingOwnersAtVertex;              // whose cap ring passes through a vertex
	TMap<FDecalLaneVertexKey, TPair<double, double>> WeakestSum;                      // per (slot,VID): sum of value x weight, sum of weight
	TMap<FDecalLaneVertexKey, TPair<double, double>> WeakestSumBeforeEnd;             // the same, on the near side of another lane's end
	TMap<FDecalLaneVertexKey, TPair<float, float>> WeakestRange;                      // per (slot,VID): min/max across its triangles
};

} // namespace MetaRoad
