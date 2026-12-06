/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/SplineComponent.h"

namespace SplineFitUtils
{
	/**
	 * Least-squares fit of cubic Hermite endpoint tangents T0/T3 to samples of an arbitrary curve.
	 * SamplePoint(t) returns the curve point at t in (0,1), in the same space as P0/P3 (the fixed
	 * Hermite endpoints). Solves the 2x2 normal-equation system over the Hermite basis.
	 *
	 * @return false when the system is singular (degenerate sampling) — caller picks a fallback.
	 */
	METAROAD_API bool FitHermiteTangents(
		TFunctionRef<FVector(double)> SamplePoint,
		const FVector& P0, const FVector& P3,
		FVector& OutT0, FVector& OutT3,
		int32 NumSamples = 10);

	/**
	 * Overload over an FSplineCurves arc-length sub-range [SStart, SEnd] (moved from SplineMeshOp.cpp).
	 * Falls back to the curve's own end derivatives when the system is singular.
	 *
	 * FREE-DIRECTION fit: the tangent it returns at SStart is whatever best fits THIS sub-range, and the
	 * neighbouring sub-range ending at the same SStart gets its own answer. The two disagree, which is a
	 * visible crack when the sub-ranges are consecutive spline-mesh segments -- use the pinned-direction
	 * overload below for that, and this one only for a curve fitted as a whole.
	 */
	METAROAD_API void FitHermiteTangents(
		const FSplineCurves& SplineCurves,
		double SStart, double SEnd,
		const FVector& P0, const FVector& P3,
		FVector& OutT0, FVector& OutT3);

	/**
	 * Least-squares fit of the two Hermite tangent MAGNITUDES with the endpoint DIRECTIONS pinned to
	 * Dir0/Dir3 (both must be unit-length). Same normal-equation shape as the free fit above, but the
	 * unknowns are two scalars instead of two vectors, so the result is
	 *
	 *     T0 = OutLen0 * Dir0        T3 = OutLen3 * Dir3
	 *
	 * i.e. the best cubic among those that LEAVE and ARRIVE along the given directions.
	 *
	 * That is what makes a chain of Hermite pieces seamless: the direction at a shared endpoint is decided
	 * once, by the knot, so both pieces meeting there produce the same slice frame; the magnitudes stay
	 * free and per-piece, which is where the approximation quality lives (they scale with each piece's own
	 * span, so pieces of different length still join cleanly).
	 *
	 * The 2x2 system is non-singular for any pair of directions -- the Hermite basis functions h10/h11 are
	 * not proportional -- so `false` means only that a direction was degenerate.
	 *
	 * @return false when Dir0 or Dir3 is zero-length -- caller picks a fallback.
	 */
	METAROAD_API bool FitHermiteTangentLengths(
		TFunctionRef<FVector(double)> SamplePoint,
		const FVector& P0, const FVector& P3,
		const FVector& Dir0, const FVector& Dir3,
		double& OutLen0, double& OutLen3,
		int32 NumSamples = 10);

	/**
	 * Overload over an FSplineCurves arc-length sub-range [SStart, SEnd] with the endpoint directions
	 * PINNED to Dir0/Dir3 (see FitHermiteTangentLengths). Falls back to the chord length for a magnitude
	 * the fit cannot supply, and clamps the fitted magnitudes to a sane multiple of the chord so a noisy
	 * sub-range cannot fold the piece back on itself.
	 */
	METAROAD_API void FitHermiteTangents(
		const FSplineCurves& SplineCurves,
		double SStart, double SEnd,
		const FVector& P0, const FVector& P3,
		const FVector& Dir0, const FVector& Dir3,
		FVector& OutT0, FVector& OutT3);

	/**
	 * Unit direction of the curve at arc-length S.
	 *
	 * Deliberately a PURE function of (SplineCurves, S), fallbacks included: two consecutive segments
	 * meeting at S must get the bit-identical vector, or the joint cracks. Never derive the direction from
	 * anything a single segment owns (its chord, its own sample set) for that reason.
	 *
	 * Returns a zero vector only when the curve is degenerate over the whole neighbourhood of S.
	 */
	METAROAD_API FVector CurveDirectionAtArcLength(const FSplineCurves& SplineCurves, double S);

	/**
	 * Adaptive world polyline of a curve over the parameter range [P0, P1]: dichotomically subdivides until the
	 * chord's sagitta (midpoint deviation) is <= MaxSquareDistanceFromSpline. Sample(p) returns the world curve point
	 * at param p. Handles P0==P1 (single point) and P0>P1 (samples [min,max] then reverses); both endpoints are always
	 * included. Output is as SPARSE as the tolerance allows — a straight run is two points, however long.
	 *
	 * MinSegmentLength is a FLOOR that stops subdivision, i.e. a safety valve against exploding on a cusp — NOT the
	 * "max segment length that forces subdivision" that URoadSplineComponent::ConvertSplineToPolyline gives the same
	 * parameter name. Opposite meanings; keep it well below the sagitta scale or it silently caps accuracy (at 50 cm a
	 * R=100 cm curve still deviates ~3 cm however tight MaxSquareDistanceFromSpline is).
	 */
	METAROAD_API void AdaptivePolyline(
		TFunctionRef<FVector(double)> Sample,
		double P0, double P1,
		double MaxSquareDistanceFromSpline, double MinSegmentLength,
		TArray<FVector>& OutPoints);
}
