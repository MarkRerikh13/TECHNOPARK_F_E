/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;

	/**
	 * WHICH TRIANGLES ARE THE RENDERED ROAD, AND WHO WON EACH ONE.
	 *
	 * The same question FRoadSnapshotOp::CaptureBaseMesh answers when it fills TriangleZones / TriangleOwners:
	 * driving polygons in priority order, then sidewalk polygons, first writer wins, plus the junction "eyes"
	 * that no polygon claims and FDriveSurfaceOp nevertheless paves.
	 *
	 * THE SELECTION RULE IS NOT RESTATED HERE — it comes from RegionUtils::GatherSurfacePolygonsSorted and
	 * RegionUtils::GetFilledIslandTriangles, which is where "what counts as driveable surface" lives and must
	 * keep living. What this adds is only the first-writer loop over them, in a form a per-TRIANGLE query can
	 * use: the snapshot's version of that loop writes four packed channels in POLYGON order, and that order is
	 * observable from outside (it numbers the zone slots `Get Road Surface` reports), so it is deliberately not
	 * refactored into this one. That the two agree is checked rather than assumed — see
	 * MetaRoad.Surface.EmittedSurfaceAgreesWithTheSnapshot.
	 */
	struct FEmittedSurface
	{
		/** Per TID: the polygon that won it, or null. Null covers BOTH "not surface at all" and "a junction
		 *  eye" — IsEmitted distinguishes them, because an eye is paved and a hole is not. */
		TArray<const FProceduralPolygon*> Owner;

		/** One bit per triangle: is this triangle part of the rendered road? */
		TBitArray<> Emitted;

		bool IsEmitted(int32 TID) const
		{
			return Emitted.IsValidIndex(TID) && Emitted[TID];
		}

		/** The winner, or null for a junction eye (which is emitted and owned by nobody). */
		const FProceduralPolygon* OwnerOf(int32 TID) const
		{
			return Owner.IsValidIndex(TID) ? Owner[TID] : nullptr;
		}
	};

	/** Resolve the rendered surface of a finished build. Cheap enough to call once per layer op. */
	METAROADMESHBUILD_API FEmittedSurface ResolveEmittedSurface(const FRoadTriangulationData& Data);
}
