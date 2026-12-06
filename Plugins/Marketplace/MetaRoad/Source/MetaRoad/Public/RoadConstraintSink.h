/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{

/**
 * The only thing a lane-attribute hook may do to the arrangement: add ONE UNTRACKED constrained edge.
 *
 * WHY THIS IS NOT JUST "PASS THE ARRANGEMENT". FProceduralPolygon holds a public, non-const reference to the
 * whole FRoadTriangulationData, and the curb-cut attribute -- a file in Attributes/, in a different module
 * from the build entirely -- reached through it to call Arrangement->Insert directly. So the publicness of
 * that reference was not an oversight to be tidied away; it was a dependency, and this interface replaces it.
 *
 * Deliberately NOT the whole FArrangement2d, and deliberately not a TRACKED insert. A tracked polyline gets a
 * PID, and FindPolyline recovers a polygon's own boundary by walking PID chains -- so a hook that could
 * insert one would silently divert the host polygon's recovered boundary. Untracked (GID = Other, PID = -1)
 * is the "rung" idiom: it constrains the triangulation without joining any chain, which is exactly what a
 * curb cut needs and the most a hook has any business doing.
 */
/**
 * One curb cut a LANE-hosted attribute applied, as the snapshot needs to store it.
 *
 * Assembled by the hook because the hook is the only place that knows all of it at once: the attribute owns
 * the cut's shape, and the polygon it was handed owns the lane's identity. Deriving it anywhere else would be
 * a second spelling of the same resolution, and the two would drift exactly where nobody looks.
 */
struct FRoadLaneCurbCutRecord
{
	/** World location at the centre of the cut, on the lane's inner edge. */
	FVector Location = FVector::ZeroVector;

	/** Absolute arc length of the cut's centre along the owning spline. */
	double SOffset = 0.0;

	/** Half the cut's full extent along S, falloffs included — so |S - SOffset| <= this IS "on the ramp". */
	double HalfLength = 0.0;

	int32 SplineIndex = INDEX_NONE;
	int32 SectionIndex = INDEX_NONE;
	/** Signed, the plugin convention. */
	int32 LaneIndex = 0;
};

class METAROAD_API IRoadConstraintSink
{
public:
	virtual ~IRoadConstraintSink() = default;

	/** One untracked constrained edge between two world-XY points. */
	virtual void AddConstraintEdge(const FVector2D& A, const FVector2D& B) = 0;

	/**
	 * Report a curb cut this hook just applied. Writes NO geometry.
	 *
	 * NOT the widening the class comment warns against, and the difference is the point: that warning is about
	 * ARRANGEMENT WRITES — a tracked insert would divert a polygon's recovered boundary, which is a corruption
	 * a hook has no business being able to cause. This adds nothing to the graph and can invalidate nothing.
	 *
	 * It is here because a lane-hosted cut is otherwise UNRECORDED: unlike the ring hosts, which register an
	 * FRoadCurbCutSite, the lane host folds the ramp straight into per-vertex heights and keeps no trace. And
	 * it cannot be recovered afterwards either — a cut is ~200 cm of road while the snapshot's stations are
	 * ~500 cm apart, so the ramp falls between them and the stored heights read as if it were not there.
	 */
	virtual void RecordLaneCurbCut(const FRoadLaneCurbCutRecord& Record) = 0;
};

} // namespace MetaRoad
