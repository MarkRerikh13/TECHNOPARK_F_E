/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadTypes.h"                 // FRoadZoneType
#include "Utils/RoadSurfaceStamp.h"        // MetaRoad::IRoadSurfaceSource
#include "RoadEmittedSurface.h"

namespace MetaRoad
{
	struct FRoadTriangulationData;

	/**
	 * THE ROAD SURFACE AS IT IS *DURING* THE BUILD — the second implementation of IRoadSurfaceSource.
	 *
	 * The first one reads a committed FRoadSnapshot through FRoadProjector, which a layer op cannot do: the
	 * snapshot is produced by FRoadSnapshotOp, a sibling layer running on its own background compute, and may
	 * not exist at all (its channel is opt-in). What a layer op DOES have is the finished
	 * FRoadTriangulationData, which is the same geometry one stage earlier.
	 *
	 * IT IS SAFE TO READ HERE, AND THAT IS NOT AN ACCIDENT OF TIMING: FRoadComputePipeline::ApplyGroundSnap
	 * runs on the game thread after the triangulation result is set and BEFORE any layer op consumes it, so
	 * this sees the FINAL surface — gutter, surface noise, cotan smoothing and Snap to Ground all applied. A
	 * build STAGE would see none of the last two, and an overlay stamped there would float once the road was
	 * snapped to terrain.
	 *
	 * THE ONE THING IT MUST DO THAT THE PROJECTOR DOES NOT IS THE KERB LIFT. FRoadProjector bakes it into the
	 * triangle corners at ingest; here Vertices3d is street level EVERYWHERE, because FSidewalksOp displaces
	 * its OWN layer along the normal rather than raising the shared surface. So the corners are lifted on the
	 * way in, through MetaRoad::ResolveVertexLift and from the polygon that WON the triangle — the per-triangle
	 * reading, which is what keeps a kerb a vertical step instead of a ramp. Skip it and an overlay on a
	 * pavement sinks by exactly one kerb height, silently.
	 *
	 * Corners and zones are resolved ONCE in the constructor rather than per query: the stamp asks for the same
	 * triangle from every region that overlaps it, and the lift is a map lookup per corner.
	 */
	class FRoadTriangulationSurfaceSource final : public IRoadSurfaceSource
	{
	public:
		/**
		 * @param InData          the finished build
		 * @param InIslandZoneType the type a junction's interior is painted with (Drive Surface > Island Zone
		 *                         Type). Read, never authored here — a second setting would let an overlay
		 *                         filter against a different zone than the asphalt it lies on.
		 */
		FRoadTriangulationSurfaceSource(const FRoadTriangulationData& InData, const FRoadZoneType& InIslandZoneType);

		virtual bool HasSurface() const override { return !Triangles.IsEmpty(); }
		virtual void QueryTriangles(const FBox2D& Bounds, TArray<int32>& OutIndices) const override;
		virtual void GetTriangle(int32 Index, FVector& A, FVector& B, FVector& C) const override;
		virtual const FRoadZoneType& GetZone(int32 Index) const override;

		/** How many triangles of the base mesh are rendered road — the pool an overlay can land on. */
		int32 Num() const { return Triangles.Num(); }

	private:
		/** One emitted triangle, world space, kerb lift applied. The index INTO this array is the handle the
		 *  IRoadSurfaceSource contract hands out; it is not a TID, and nothing outside needs it to be. */
		struct FEntry
		{
			FVector A, B, C;
			FRoadZoneType Zone;
		};

		TArray<FEntry> Triangles;

		/** Uniform XY bucket grid, cell CellSizeCm. A triangle is registered in every cell its bounds touch, so
		 *  a query returns a superset and may return one triangle from several cells -- deduplicated on the way
		 *  out, because a duplicate would be stamped twice and lay coincident geometry. */
		TMap<FIntPoint, TArray<int32>> Grid;

		static constexpr double CellSizeCm = 500.0;

		FIntPoint CellOf(const FVector2D& P) const
		{
			return FIntPoint(FMath::FloorToInt32(P.X / CellSizeCm), FMath::FloorToInt32(P.Y / CellSizeCm));
		}
	};
}
