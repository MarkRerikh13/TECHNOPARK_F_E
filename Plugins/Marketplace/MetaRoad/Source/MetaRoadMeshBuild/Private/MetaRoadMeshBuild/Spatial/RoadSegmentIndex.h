/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "VectorTypes.h"

namespace MetaRoad
{

/**
 * FRoadSegmentIndex -- a uniform bucket grid over 2D segments, answering "what is near this point?".
 *
 * Deliberately NOT the arrangement's PointHash: that one is sized BoundsHint.MaxDim()/64, so on a city-sized
 * actor a small-radius query degrades into a linear scan of one enormous cell. It also stores POINTS, while a
 * segment has to live in every cell its AABB touches.
 *
 * It stores geometry and nothing else. Callers keep their own payload in an array parallel to the one they
 * built it from, and queries hand back INDICES into that array -- which is what lets the edge-profile builder
 * (segments carry cross-section settings) and the surface refiner (segments are just clearance obstacles)
 * share one implementation without either of them learning about the other's data.
 */
class FRoadSegmentIndex
{
public:
	/** Index Count segments; GetEndpoints(i) must return the i-th segment's two ends. CellSize is clamped up
	 *  to 1 cm -- a degenerate cell size would put every segment in every cell. */
	void Build(int32 Count, TFunctionRef<void(int32, FVector2d&, FVector2d&)> GetEndpoints, double CellSize);

	/** Convenience overload for the common case of a flat array of endpoint pairs. */
	void Build(TArrayView<const TPair<FVector2d, FVector2d>> Segments, double CellSize);

	bool IsEmpty() const { return Cells.IsEmpty(); }
	int32 Num() const { return Endpoints.Num(); }

	void GetSegment(int32 Index, FVector2d& OutA, FVector2d& OutB) const
	{
		OutA = Endpoints[Index].Key;
		OutB = Endpoints[Index].Value;
	}

	/** Unique segment indices whose cell overlaps the query disc. COARSE -- the caller still measures. */
	void Query(const FVector2d& P, double Radius, TArray<int32>& OutIndices) const;

	double DistanceTo(int32 Index, const FVector2d& P) const;
	FVector2d ClosestPointOn(int32 Index, const FVector2d& P) const;

	/**
	 * The nearest segment ACCEPTED BY Filter, at any distance -- escalating the radius until the disc is fully
	 * inside the cells looked at, because otherwise a nearer segment could sit just outside the queried band.
	 *
	 * Filter is not an optimisation, it is the point: a caller that has segments carrying no usable payload
	 * must be able to skip them, or neighbouring query points pick different nearest segments and the
	 * difference shows up as noise in whatever the payload drives.
	 *
	 * @return the index, or INDEX_NONE when nothing passed the filter within MaxRadius.
	 */
	int32 FindNearest(const FVector2d& P, double StartRadius, double MaxRadius,
	                  TFunctionRef<bool(int32)> Filter, double* OutDistance = nullptr) const;

	/** True when some segment accepted by Filter lies strictly closer than Distance. Stops at the first hit --
	 *  no ordering, no escalation, one bucket sweep. */
	bool HasSegmentWithin(const FVector2d& P, double Distance, TFunctionRef<bool(int32)> Filter) const;

private:
	FIntPoint ToCell(const FVector2d& P) const
	{
		return FIntPoint(FMath::FloorToInt32(P.X / CellSize), FMath::FloorToInt32(P.Y / CellSize));
	}

	double CellSize = 100.0;
	TArray<TPair<FVector2d, FVector2d>> Endpoints;
	TMap<FIntPoint, TArray<int32>> Cells;
};

} // namespace MetaRoad
