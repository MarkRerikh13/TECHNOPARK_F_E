/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Polygon2.h"
#include "VectorTypes.h"

namespace MetaRoad
{
	struct FProceduralPolygon;
	struct FRoadTriangulationData;

/**
 * FRoadPolygonIndex -- which polygon covers a point.
 *
 * A bucket grid over polygon BOUNDS, so a containment test only runs against the handful of polygons whose box
 * reaches the query cell instead of against all of them. Sibling of FRoadSegmentIndex in mechanism — but NOT
 * in purity, and the difference is worth stating because the file used to claim otherwise. FindOwner is the
 * bare geometric question; IsInSimpleFillHole below is POLICY, and deliberately so: it answers only for
 * ERoadPolygonType::Simple, because a closed-loop lane's Holes[0] is the junction eye rather than a cut-out.
 * Read the two accessors as two kinds of answer, not as one index with two spellings.
 *
 * The question is worth an index because of one hard rule: every graph vertex must carry at least one
 * FRoadVertexInfo or the height pass fails the build outright ("Mesh is broken"). Every pass that generates a
 * vertex therefore has to name an owning polygon for it, and does so per point.
 */
class FRoadPolygonIndex
{
public:
	/** Indexes every FILLING polygon (an open feature line claims no triangles, so it can own nothing). */
	void Build(const FRoadTriangulationData& Data, double CellSize);

	/** Index of the first polygon (lowest index) containing P with none of its holes doing so, else INDEX_NONE. */
	int32 FindOwner(const FVector2d& P) const;

	/**
	 * Is P inside a hole of a SIMPLE fill -- i.e. inside a region an author deliberately cut out?
	 *
	 * Separate from FindOwner because the two answers differ in kind: FindOwner's INDEX_NONE means "nobody claims
	 * this, use the fallback" (the junction "eye"), while this means "a polygon deliberately does NOT claim this,
	 * and the fallback would hand it the very polygon that cut it out" -- FindCornerOwner inspects the source
	 * triangle's corners, which around a hole ARE that fill's own hole-ring vertices.
	 *
	 * SIMPLE fills only, on purpose. A closed-loop RoadLane also carries a Holes[0] -- its inner lane edge, whose
	 * interior IS the junction eye the density pass is meant to reach. Widening this to every polygon type is a
	 * separate (real) fix with its own fingerprint impact.
	 */
	bool IsInSimpleFillHole(const FVector2d& P) const;

	/** Index of a polygon this index knows about, or INDEX_NONE for a polyline / degenerate one. */
	int32 IndexOf(const FProceduralPolygon* Poly) const;

private:
	struct FEntry
	{
		int32 PolyIndex = INDEX_NONE;
		const FProceduralPolygon* Poly = nullptr;
		TArray<UE::Geometry::FPolygon2d> Holes;
		bool bSimpleFill = false;   // see IsInSimpleFillHole
	};

	FIntPoint ToCell(const FVector2d& P) const
	{
		return FIntPoint(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell));
	}

	double Cell = 100.0;
	TArray<FEntry> Entries;
	TMap<FIntPoint, TArray<int32>> Cells;
	TMap<const FProceduralPolygon*, int32> PolyToEntry;
};

} // namespace MetaRoad
