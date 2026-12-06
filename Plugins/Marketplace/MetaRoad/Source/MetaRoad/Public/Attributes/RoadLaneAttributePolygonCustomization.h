/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Attributes/RoadLaneAttributeDescriptor.h"
#include "RoadConstraintSink.h" // the ONLY way a hook may write to the arrangement
#include "RoadCurbCut.h"                      // FRoadCurbCut (GetRingCurbCut -- the scope-wide site payload)
#include "RoadLaneAttributePolygonCustomization.generated.h"

class URoadSplineComponent;

namespace MetaRoad
{
	struct FProceduralPolygon_RoadLane;

	/**
	 * True when this spline's CENTRE LINE is the boundary of a sidewalk ring — a closed spline whose
	 * FRoadLayout::LoopedRoadZone is a FRoadZoneSidewalk. That ring (FProceduralPolygon_RoadLoop) is the
	 * closed-ring host for sidewalk-height / curb-cut keys authored on FRoadLaneSection::Attributes, so it is
	 * the single condition under which those descriptors accept MetaRoad::ZeroLaneIndex.
	 */
	METAROAD_API bool IsSidewalkLoopHost(const URoadSplineComponent* Spline);

	/**
	 * Which R direction points INTO a closed spline's island: -1 when the ring runs counter-clockwise in XY
	 * (interior to the LEFT of travel, and +R is to the right), +1 when clockwise. Same answer as the sign
	 * FProceduralPolygon_RoadLoop caches from its sampled ring, but from a coarse sampling so the editor can
	 * draw the cut without waiting for a build.
	 */
	METAROAD_API double GetLoopInwardSignR(const URoadSplineComponent* Spline);
}

/** One point of a ring-cut contour, in the ring's own parametric frame. */
struct FRoadRingCutPoint
{
	/** Position along the ring [cm] — spline S for the looped road zone, arc length for a plain ring. */
	double S = 0.0;
	/** Distance toward the ring's INTERIOR [cm]; 0 = on the ring. */
	double InwardDistance = 0.0;
};

/**
 * The extra geometry a closed-ring host must carve so a curb cut has topology: the inner chain at the cut's
 * full depth plus the rungs joining it back to the ring — the ring counterpart of what
 * FRoadLaneAttributeCurbCutValue::OnPolygonCreated inserts across a lane.
 *
 * Deliberately PARAMETRIC (S + inward distance) rather than world-space: only the host knows how to turn that
 * into XY (the looped road zone reads its spline frame; a plain ring offsets its polyline), and only the host
 * can tell whether a point still lies inside its own boundary. A contour point that escapes the ring ends up
 * with no polygon Info at all and hard-fails the build, so REJECTING such points is the host's job.
 */
struct FRoadRingCutContour
{
	/** Densified chain at the cut's inward extent. */
	TArray<FRoadRingCutPoint> InnerChain;

	/** Rungs ring -> inner chain, as consecutive PAIRS (outer, inner). */
	TArray<FRoadRingCutPoint> Rungs;

	bool IsEmpty() const { return InnerChain.Num() < 2 && Rungs.Num() < 2; }
};

/**
 * FRoadLaneAttributePolygonCustomizationValue
 *
 * Extension point for attribute values that reshape the TRIANGULATION rather than adding their own mesh:
 * they add sampling positions, insert constraint edges, and modulate the sidewalk lift.
 *
 * Two host families, one per geometry model:
 *   - LANE (FProceduralPolygon_RoadLane) — the original: parameterized by (SOffset, lane-relative Alpha).
 *     The lift is modulated IN PLACE through GetHeightOffset.
 *   - RING — a closed fill boundary: the looped road zone (FProceduralPolygon_RoadLoop) and sidewalk-spline
 *     fills (FProceduralPolygon_Simple). Parameterized by (S along the ring, distance inward). The lift is
 *     modulated through the per-vertex FArrangementVertex3d::HeightScale instead, because the surface takes
 *     the MAX HeightOffset over polygons and a ring routinely shares its vertices with another sidewalk.
 */
USTRUCT(BlueprintType, Blueprintable)
struct METAROAD_API FRoadLaneAttributePolygonCustomizationValue : public FRoadLaneAttributeValue
{
	GENERATED_USTRUCT_BODY()


	virtual ~FRoadLaneAttributePolygonCustomizationValue() {}

	//~ Lane host

	/**
	 * Called once per attribute key, on a COMPLETE polygon, at the end of its construction.
	 *
	 * The polygon is const and the only way to write is Sink: the implementation used to reach
	 * Polygon.Owner.Arrangement and insert directly, which is what kept FProceduralPolygon::Owner a public
	 * non-const reference to the entire build.
	 */
	virtual void OnPolygonCreated(const MetaRoad::FProceduralPolygon_RoadLane& Polygon,
	                              MetaRoad::IRoadConstraintSink& Sink, double SKeyOffset) const {}

	virtual void GetAdditionalSplinePoints(const MetaRoad::FProceduralPolygon_RoadLane& Polygon, double SKeyOffset, double LaneAlpha, TArray<double>& OutSegments) const {}

	virtual double GetHeightOffset(const MetaRoad::FProceduralPolygon_RoadLane& Polygon, double SKeyOffset, double SOffset, double LaneAlpha, double InHeightOffset) const { return InHeightOffset; }

	//~ Ring host. Default: contributes nothing, so an attribute that only makes sense on a lane needs no opt-out.

	/** S positions the host must sample along the RING itself so the profile's breakpoints become vertices.
	 *  Appends. `RingLength > 0` => values are wrapped into [0, RingLength). */
	virtual void GetAdditionalRingOffsets(double SCenter, double RingLength, TArray<double>& OutS) const {}

	/** Inner chain + rungs to carve inside the ring (see FRoadRingCutContour). */
	virtual void BuildRingCutContour(double SCenter, double RingLength, FRoadRingCutContour& Out) const {}

	/**
	 * The cut this value represents, so a ring host can register it as a SCOPE-WIDE site
	 * (FRoadTriangulationData::CurbCutSites) instead of applying it to its own vertices only. False = this
	 * attribute is not a curb cut and contributes no site.
	 */
	virtual bool GetRingCurbCut(FRoadCurbCut& Out) const { return false; }
};
