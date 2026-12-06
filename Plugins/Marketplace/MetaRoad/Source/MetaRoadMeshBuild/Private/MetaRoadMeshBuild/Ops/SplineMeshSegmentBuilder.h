/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/SplineComponent.h"
#include "MetaRoadMeshBuild/SplineMeshSegments.h"

enum class ERoadLaneAttributeGenerateSampler : uint8;

namespace MetaRoad
{
	/**
	 * The reference curve of ONE continuous attribute strip, plus the per-field curves that ride on it.
	 * Produced by FSplineMeshOp (BuildPolylineSplineCurves) and consumed by BuildSplineMeshSegments().
	 *
	 * SplineCurves carries the geometry and, through its ReparamTable, the arc-length parametrization every
	 * other curve here is sampled with: they are all keyed on the same vertex index, so one
	 * `ReparamTable.Eval(ArcLength)` serves the whole struct.
	 */
	struct FPolylineSplineCurves
	{
		FSplineCurves SplineCurves;
		FInterpCurveVector2D ScaleCurve;
		FInterpCurveVector2D OffsetCurve;
		FInterpCurveFloat RollCurve;
		FInterpCurveFloat LeftWidthCurve;
		FInterpCurveFloat RightWidthCurve;

		/** Arc-length positions of bIsKey vertices, ascending. Used by the BetweenKeys sampler. */
		TArray<float> KeyArcs;
	};

	/**
	 * What the descriptor contributes to segmentation. A plain struct rather than the descriptor pointer:
	 * the builder is pure geometry and must stay callable (and testable) without a UObject.
	 */
	struct FSplineMeshSegmentParams
	{
		ERoadLaneAttributeGenerateSampler Sampler{};
		double LengthOfSegment = 1500.0;
		bool bAlignWorldUpVector = false;

		/** Arc length [cm] reserved at the start / end of the run so a cap mesh sweeps UNDISTORTED — the
		 *  descriptor's Start/End mesh keeps its own length instead of being stretched to LengthOfSegment.
		 *  Lengths rather than the meshes themselves, so the builder stays pure geometry (see above).
		 *
		 *  0 = no cap, and then the arcs are bit-for-bit what they were before caps existed: the body is the
		 *  whole length, Count and Step come out of the same two numbers, and `0.0 + i*Step` IS `i*Step` in
		 *  IEEE-754. That exactness is asserted by MetaRoad.SplineMesh.NoCapsMeansIdenticalArcs. */
		double StartCapLength = 0.0;
		double EndCapLength = 0.0;
	};

	/**
	 * One boundary between two consecutive segments — everything the joint is made of, in one place.
	 *
	 * THE INVARIANT THIS TYPE EXISTS FOR: a knot is sampled ONCE and both segments meeting there read the
	 * same struct, so every Start/End field pair across a joint is bit-identical by construction. That is what
	 * closes the gaps: USplineMeshComponent's slice frame at t=1 of one segment and t=0 of the next is built
	 * from (position, tangent DIRECTION, roll, offset, scale) — let any of them differ and the two meshes
	 * meet at different frames, which reads as a crack.
	 *
	 * Sampling per segment instead (the previous shape of MakeSegments) makes that agreement accidental:
	 * positions and the interpolated fields happened to match because both sides evaluated the same
	 * parameter, but the least-squares tangent fit was per-segment and genuinely disagreed at every joint.
	 */
	struct FSplineMeshKnot
	{
		/** Arc length along the reference curve. */
		double Arc = 0.0;
		FVector Pos = FVector::ZeroVector;
		/** UNIT direction of the reference curve here. The tangent magnitudes stay per-segment. */
		FVector Dir = FVector::ForwardVector;
		FVector2D Scale = FVector2D(1.0, 1.0);
		FVector2D Offset = FVector2D::ZeroVector;
		/** Radians, surface roll (already unwrapped along the knot chain) plus the authored Roll curve. */
		float Roll = 0.f;
		float LeftWidth = 0.f;
		float RightWidth = 0.f;
	};

	/** The knot chain a strip is cut at: arc-lengths from the sampler, sampled into full knots. Exposed
	 *  (rather than kept inside BuildSplineMeshSegments) so the seam invariant can be asserted directly. */
	METAROADMESHBUILD_API TArray<FSplineMeshKnot> BuildSplineMeshKnots(
		const FPolylineSplineCurves& Curves,
		const FSplineMeshSegmentParams& Params);

	/** Cuts the strip into segments, one per adjacent knot pair. `Profile` is not touched — the caller
	 *  stamps it. Returns empty when the curve cannot yield at least one segment. */
	METAROADMESHBUILD_API TArray<FSplineMeshSegments::FSegment> BuildSplineMeshSegments(
		const FPolylineSplineCurves& Curves,
		const FSplineMeshSegmentParams& Params);
}
