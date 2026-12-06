/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadEdgeProfile.generated.h"

/**
 * FRoadEdgeProfileParams
 *
 * How deep, how far and how sharply the driving surface is lowered towards its lateral edge -- a gutter
 * profile. Authored per road spline by the Cross Section lane attribute, and carried unchanged all the way
 * into the mesh build, where every SEGMENT of the driveable region's contour holds the params resolved at
 * its own S. A vertex then blends the params of every contour segment within the blend radius, so two roads
 * meeting in a junction hand over smoothly instead of stepping.
 *
 * This is a plain value type on purpose: it travels from the attribute (game thread) to the triangulation op
 * (worker) by copy, and it also crosses the actor boundary -- a spline connected to a road in ANOTHER
 * AMetaRoad publishes its params through FRoadBuildInputs so the two meshes join without a seam.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FRoadEdgeProfileParams
{
	GENERATED_BODY()

	/** How far the driving surface is lowered AT its lateral edge [cm]. 0 = no profile at all. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = CrossSection, meta = (ClampMin = 0, UIMax = 50))
	double Depth = 30.0;

	/** How far the drop reaches INWARD from the edge [cm]; beyond it the surface stays flat.
	 *  Keep it well above UTriangulateRoadToolProperties::TargetEdgeLength, or the lane has no interior
	 *  vertices to bend and the profile degenerates into one straight wedge per lane. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = CrossSection, meta = (ClampMin = 1, UIMax = 1000))
	double FalloffWidth = 150.0;

	/** Shape of the falloff: 1 = straight wedge, 2 = gentle inboard and steep at the edge, 0.5 = the reverse. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = CrossSection, meta = (ClampMin = 0.05, UIMax = 5))
	double Exponent = 2.0;

	/** The drop [cm, >= 0] at a point DistanceCm away from the edge this profile belongs to. Distances at or
	 *  below zero -- anything OUTSIDE the driving surface, i.e. a shoulder or a sidewalk -- clamp to the full
	 *  depth, so everything outboard rides down as a plateau and a curb keeps its height.
	 *
	 *  THE single implementation of the formula: the attribute, the contour builder and the docs all quote
	 *  this one, so they cannot drift apart. */
	double EvalDrop(double DistanceCm) const
	{
		if (Depth <= 0.0 || FalloffWidth <= 0.0)
		{
			return 0.0;
		}
		const double T = 1.0 - FMath::Clamp(DistanceCm / FalloffWidth, 0.0, 1.0);
		return Depth * FMath::Pow(T, FMath::Max(Exponent, 0.05));
	}

	/** True when this profile would lower anything at all. Lets every caller skip the work in one test. */
	bool IsActive() const { return Depth > 0.0 && FalloffWidth > 0.0; }

	bool operator==(const FRoadEdgeProfileParams& Other) const
	{
		return Depth == Other.Depth && FalloffWidth == Other.FalloffWidth && Exponent == Other.Exponent;
	}
	bool operator!=(const FRoadEdgeProfileParams& Other) const { return !(*this == Other); }
};

