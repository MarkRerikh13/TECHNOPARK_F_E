/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "DecalKeys.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;

/**
 * Who claims which triangle, and which of those claims the budget lets through.
 *
 * A decal is a polygon that wants a decal somewhere along it; its slot is its index in Polys. A claim is one
 * (triangle, decal) pair the emit loop would draw. The table is built once, before the budget, from the same
 * two gates the mesh writer applies, so "is this claim drawn" is one lookup: IsKept. Cover is the road as
 * authored and is never pruned: the overlap histogram measures it and every rule asking "who else is here"
 * reads it. Kept is what ships: Cover until the budget commits, the survivors after.
 */
struct FDecalClaimTable
{
	TArray<const FProceduralPolygon*> Polys;             // slot -> decal polygon, in Data.Polygons order
	TMap<const FProceduralPolygon*, int32> SlotOf;       // the way back from a polygon to its slot

	TMap<int32, TArray<int32, TInlineAllocator<4>>> Cover; // TID -> every slot that claims it, in slot order
	TArray<uint8> CoverCount;                              // per TID, saturating at 255 -- the histogram's input

	TSet<FDecalClaimKey> Dropped;                          // the budget's decision: claims not to emit
	TMap<int32, TArray<int32, TInlineAllocator<4>>> Kept;  // TID -> the slots still drawn, Cover's order; == Cover until Commit
	TArray<uint8> KeptCount;                               // per TID: Kept[TID].Num(), saturating

	/** The slot of a polygon, or INDEX_NONE when it is not a decal polygon of this build. */
	int32 Slot(const FProceduralPolygon* Poly) const;

	/** Claimed at all -- authored, before any budget. */
	bool IsClaimed(int32 TID, int32 Slot) const;

	/** Claimed and not dropped: the one question the colour, the probes and the mesh writer ask. */
	bool IsKept(int32 TID, int32 Slot) const { return IsClaimed(TID, Slot) && !Dropped.Contains(FDecalClaimKey(TID, Slot)); }

	/** The slots still drawn over a triangle, or null where nothing is. */
	const TArray<int32, TInlineAllocator<4>>* KeptAt(int32 TID) const { return Kept.Find(TID); }

	/** The budget's verdict: every claim not in KeptClaims is dropped; Kept and KeptCount become the survivors. */
	void Commit(const TSet<FDecalClaimKey>& KeptClaims);

	/** A decal by name -- spline and lane -- so a position in a log becomes "the ramp's lane against the main
	 *  road's" without a map and a ruler. */
	FString Describe(int32 Slot) const;
};

/**
 * The claims of a build: every surface polygon WantsPolygon admits, and of its triangles the ones WantsTriangle
 * admits (the RoadZone attribute varies the zone along S, so a lane may carry a decal on only part of its
 * length). Runs whether or not the overlap mask is wanted: it is also the only measurement of how many decal
 * layers a pixel pays for.
 */
FDecalClaimTable BuildDecalClaimTable(
	const FRoadTriangulationData& Data,
	TFunctionRef<bool(const FProceduralPolygon&)> WantsPolygon,
	TFunctionRef<bool(const FProceduralPolygon&, int32 TID)> WantsTriangle);

} // namespace MetaRoad
