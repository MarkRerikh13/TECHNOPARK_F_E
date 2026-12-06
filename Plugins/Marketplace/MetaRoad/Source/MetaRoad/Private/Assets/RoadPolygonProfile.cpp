/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Assets/RoadPolygonProfile.h"

// Adaptive midpoint subdivision of an FInterpCurveVector2D boundary -> 2D polyline. Mirror of the editor
// GeomUtils::ConvertInterpCurveToPolyline (kept as a runtime copy so the runtime UMarkSplineComponent can stamp a
// polygon profile without depending on the editor module).
namespace
{
	void SubdivideSegment(const FInterpCurveVector2D& Curve, float T0, float T1, FVector2D P0, FVector2D P1,
		float MaxSqDist, TArray<FVector2D>& Out, int32 Depth)
	{
		if (Depth <= 0) { Out.Add(P1); return; }

		const float     TMid = (T0 + T1) * 0.5f;
		const FVector2D PMid(Curve.Eval(TMid, FVector2D::ZeroVector));

		const float SqDist = FMath::PointDistToSegmentSquared(
			FVector(PMid.X, PMid.Y, 0.f), FVector(P0.X, P0.Y, 0.f), FVector(P1.X, P1.Y, 0.f));

		if (SqDist <= MaxSqDist)
		{
			Out.Add(P1);
		}
		else
		{
			SubdivideSegment(Curve, T0, TMid, P0, PMid, MaxSqDist, Out, Depth - 1);
			SubdivideSegment(Curve, TMid, T1, PMid, P1, MaxSqDist, Out, Depth - 1);
		}
	}

}

/** The one sampler, parameterised on the curve so the boundary and every hole go through identical code.
 *  Exported (declared in RoadPolygonProfile.h) so the polygon lane attribute's editor draw can outline an
 *  arbitrary ring through the SAME code its stamps are built from — a second sampler would let the outline
 *  and the baked shape disagree. */
TArray<FVector2D> MetaRoad::SampleClosedCurve2D(const FInterpCurveVector2D& Curve, double ChordTolerance)
{
		TArray<FVector2D> Result;
		int32 N = Curve.Points.Num();
		if (N < 2)
		{
			return Result;
		}

		// Floor the tolerance: a near-zero value forces pathological full-depth subdivision.
		const float MaxDist   = FMath::Max((float)ChordTolerance, 0.001f);
		const float MaxSqDist = MaxDist * MaxDist;

		// A looped curve may carry a trailing control point coincident with the first (SVG paths that return to
		// start): it produces a zero-length seam segment -> degenerate slivers downstream. Drop it; the wrap below
		// closes.
		if (Curve.bIsLooped && N > 2 &&
			FVector2D::DistSquared(FVector2D(Curve.Points[N - 1].OutVal), FVector2D(Curve.Points[0].OutVal)) < 1e-6f)
		{
			--N;
		}

		const float LoopDT = Curve.LoopKeyOffset > 1e-6f ? Curve.LoopKeyOffset : 1.f;

		Result.Add(FVector2D(Curve.Points[0].OutVal));

		constexpr int32 MaxDepth = 16;
		for (int32 i = 0; i < N; ++i)
		{
			const int32     j  = (i + 1) % N;
			const float     T0 = Curve.Points[i].InVal;
			const float     T1 = (j == 0) ? T0 + LoopDT : Curve.Points[j].InVal;
			const FVector2D P0(Curve.Points[i].OutVal);
			const FVector2D P1(Curve.Points[j].OutVal);

			SubdivideSegment(Curve, T0, T1, P0, P1, MaxSqDist, Result, MaxDepth);
		}

		// Closed polygon: last point equals first -> remove the duplicate.
		if (Result.Num() > 1 && FVector2D::DistSquared(Result.Last(), Result[0]) < 1e-6f)
		{
			Result.Pop();
		}

	return Result;
}

TArray<FVector2D> FRoadCurvePolygon::SampleBoundary2D() const
{
	return MetaRoad::SampleClosedCurve2D(Curve, ChordTolerance);
}

TArray<TArray<FVector2D>> FRoadCurvePolygon::SampleHoles2D() const
{
	TArray<TArray<FVector2D>> Out;
	Out.Reserve(Holes.Num());
	for (const FInterpCurveVector2D& Hole : Holes)
	{
		// The SAME ChordTolerance as the boundary -- a hole coarser than the surface it cuts would leave the
		// annulus visibly faceted along the inner edge only.
		TArray<FVector2D> Points = MetaRoad::SampleClosedCurve2D(Hole, ChordTolerance);
		if (Points.Num() >= 3)
		{
			Out.Add(MoveTemp(Points));
		}
	}
	return Out;
}
