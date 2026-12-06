/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributePolygonCustomization.h"
#include "Components/RoadSplineComponent.h"
#include "Polygon2.h" // FPolygon2d::Contains -- the inward sign is decided by probing, not by winding

bool MetaRoad::IsSidewalkLoopHost(const URoadSplineComponent* Spline)
{
	// Mirrors the gate FRoadTriangulationOp uses to create the loop polygon at all (RoadBaseOp.cpp), plus the
	// sidewalk-zone test every curb/height consumer applies: without a FRoadZoneSidewalk there is no lift to cut.
	return Spline
		&& Spline->IsClosedLoop()
		&& Spline->GetRoadLayout().LoopedRoadZone.GetPtr<FRoadZoneSidewalk>() != nullptr;
}

double MetaRoad::GetLoopInwardSignR(const URoadSplineComponent* Spline)
{
	if (!Spline)
	{
		return -1.0;
	}

	const double Length = Spline->GetSplineLength();
	if (Length <= UE_DOUBLE_SMALL_NUMBER)
	{
		return -1.0;
	}

	// DECIDED BY CONTAINMENT, NOT BY WINDING, and that is the whole point of this function.
	//
	// The shoelace sign only answers "which side" after it has been composed with UE's R convention, and that
	// second step is where this was wrong: +R follows GetRightVectorAtSplineInputKey, which for a spline heading
	// +X is +Y -- i.e. the STANDARD 2D LEFT normal, not the right one. So a positive area (interior on the
	// standard left) actually means the interior is at +R, the opposite of what "counter-clockwise => left =>
	// decreasing R" reads like. The cut pointed out of the island for every closed spline.
	//
	// Asking the polygon whether a probe at +R is inside it cannot be got backwards, and needs no convention.
	constexpr int NumSamples = 64;
	constexpr double ProbeDistance = 1.0; // cm; small enough to stay inside a narrow island

	TArray<FVector2D> Ring;
	Ring.Reserve(NumSamples);
	for (int i = 0; i < NumSamples; ++i)
	{
		const double S = Length * i / NumSamples;
		Ring.Add(FVector2D(Spline->GetRoadPosition(S, Spline->EvalROffset(S), ESplineCoordinateSpace::World).Location));
	}

	const UE::Geometry::FPolygon2d RingPoly(Ring);

	// Voted over many stations rather than decided at one: a single probe can land in a pinch of a concave
	// island, or on the boundary of a ring the sampling has made slightly self-touching.
	int32 Inside = 0;
	int32 Outside = 0;
	for (int i = 0; i < NumSamples; ++i)
	{
		const double S = Length * i / NumSamples;
		const FVector2D P(Spline->GetRoadPosition(S, Spline->EvalROffset(S) + ProbeDistance, ESplineCoordinateSpace::World).Location);
		(RingPoly.Contains(FVector2d(P.X, P.Y)) ? Inside : Outside)++;
	}

	return Inside >= Outside ? 1.0 : -1.0;
}
