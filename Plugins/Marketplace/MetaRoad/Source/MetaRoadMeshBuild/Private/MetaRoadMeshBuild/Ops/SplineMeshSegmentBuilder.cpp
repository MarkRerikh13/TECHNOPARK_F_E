/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "SplineMeshSegmentBuilder.h"
#include "Attributes/RoadLaneAttributeGenerate.h"
#include "Utils/SplineFitUtils.h"

namespace MetaRoad
{

namespace
{
	/** Two knot arc-lengths closer than this are the same knot — cutting between them would emit a segment
	 *  with no length, whose tangents and slice frames are meaningless. */
	constexpr double MinSegmentArc = 0.1; // cm

	/** How close the two ends of a strip must be before it counts as a ring whose seam wants welding. */
	constexpr double RingCloseTolerance = 1.0; // cm

	/** The surface frame's roll at a point of the reference curve, in radians. */
	float SurfaceRollAtParam(const FSplineCurves& SplineCurves, float Param)
	{
		FQuat Quat = SplineCurves.Rotation.Eval(Param, FQuat::Identity);
		Quat.Normalize();
		const FVector Direction = SplineCurves.Position.EvalDerivative(Param, FVector::ZeroVector).GetSafeNormal();
		const FVector UpVector = Quat.RotateVector(FVector::UpVector);
		const FQuat Frame = FRotationMatrix::MakeFromXZ(Direction, UpVector).ToQuat();
		return FMath::DegreesToRadians(Frame.Rotator().Roll);
	}

	/**
	 * The two ends of a strip describe a closed ring: they are the same point AND already agree on which way
	 * the strip runs. Guarded twice on purpose — "the ends are in the same place" also describes a tight
	 * U-turn, where averaging two opposed directions is meaningless.
	 *
	 * ONE predicate for two consumers, and they must not drift: the seam weld in BuildSplineMeshKnots closes a
	 * ring's joint, and ResolveCaps refuses to put a cap on a ring. Two spellings of "is this a ring" would let
	 * a terminal be inserted into the very joint the weld considers closed.
	 */
	bool EndsFormClosedRing(const FVector& FirstPos, const FVector& FirstDir, const FVector& LastPos, const FVector& LastDir)
	{
		return FVector::DistSquared(FirstPos, LastPos) <= RingCloseTolerance * RingCloseTolerance
			&& (FirstDir | LastDir) > 0.5;
	}

	/** The same question asked of the curve itself, for callers that have no knots yet. Evaluates at arc 0 and
	 *  arc Length — which is exactly where the outermost knots always land, so the two answers agree. */
	bool IsClosedRing(const FSplineCurves& SplineCurves)
	{
		const double Length = SplineCurves.GetSplineLength();
		if (Length <= RingCloseTolerance)
		{
			return false;
		}

		auto EvalPos = [&SplineCurves](double Arc)
		{
			return SplineCurves.Position.Eval(SplineCurves.ReparamTable.Eval((float)Arc, 0.0f), FVector::ZeroVector);
		};
		return EndsFormClosedRing(
			EvalPos(0.0), SplineFitUtils::CurveDirectionAtArcLength(SplineCurves, 0.0),
			EvalPos(Length), SplineFitUtils::CurveDirectionAtArcLength(SplineCurves, Length));
	}

	/**
	 * The arc lengths actually reserved for the Start / End cap on this strip — the authored lengths after the
	 * two refusals: a ring has no ends, and a cap shorter than MinSegmentArc is no cap at all.
	 *
	 * Shared by MakeKnotArcs (which cuts the windows) and BuildSplineMeshSegments (which flags the segments
	 * that fill them), so a segment can never be flagged as a cap that was not cut, or vice versa.
	 */
	void ResolveCaps(const FPolylineSplineCurves& Curves, const FSplineMeshSegmentParams& Params,
		double& OutStartCap, double& OutEndCap)
	{
		const bool bRing = (Params.StartCapLength > MinSegmentArc || Params.EndCapLength > MinSegmentArc)
			&& IsClosedRing(Curves.SplineCurves);

		OutStartCap = (bRing || Params.StartCapLength <= MinSegmentArc) ? 0.0 : Params.StartCapLength;
		OutEndCap   = (bRing || Params.EndCapLength   <= MinSegmentArc) ? 0.0 : Params.EndCapLength;
	}

	/**
	 * Arc-length cut positions of the strip's INTERIOR — the stretch between the two cap windows,
	 * [StartCap, Length - EndCap]. With no caps that is the whole strip, and every value is bit-for-bit what
	 * this produced before caps existed (see FSplineMeshSegmentParams::StartCapLength).
	 */
	TArray<double> MakeInteriorArcs(const FPolylineSplineCurves& Curves, const FSplineMeshSegmentParams& Params,
		double StartCap, double EndCap, double Length)
	{
		const double WindowStart = StartCap;
		const double WindowEnd = Length - EndCap;

		TArray<double> Arcs;

		if (Params.Sampler == ERoadLaneAttributeGenerateSampler::BetweenKeys && Curves.KeyArcs.Num() >= 2)
		{
			Arcs.Reserve(Curves.KeyArcs.Num());
			for (const float KeyArc : Curves.KeyArcs)
			{
				// Clamped, not dropped: a key that falls inside a cap window folds onto that window's edge and
				// the dedup pass below removes it. Dropping would need a second rule for "every key is inside a
				// cap". With no caps the clamp range is [0, Length] and every key is already inside it, so this
				// returns the same double it was handed.
				Arcs.Add(FMath::Clamp((double)KeyArc, WindowStart, WindowEnd));
			}

			// A window edge IS a knot — the cap segment ends there — and the first/last key need not sit on it.
			// Only touched when that end actually has a cap, so the no-cap arcs stay exactly the key arcs.
			if (StartCap > 0.0)
			{
				Arcs[0] = WindowStart;
			}
			if (EndCap > 0.0)
			{
				Arcs.Last() = WindowEnd;
			}
		}
		else
		{
			const double Body = WindowEnd - WindowStart;
			// ClampMin on LengthOfSegment is an editor-side guard only; a Blueprint can still write 0.
			const double Target = FMath::Max(Params.LengthOfSegment, 1.0);
			const int32 Count = FMath::Max(1, FMath::RoundToInt(Body / Target));
			const double Step = Body / Count;
			Arcs.Reserve(Count + 1);
			for (int32 i = 0; i <= Count; ++i)
			{
				// WindowStart + i * Step, NOT a running sum: the value must depend on the index alone so the two
				// segments meeting at knot i are handed the identical double. With no start cap WindowStart is
				// 0.0 and this IS i * Step in IEEE-754 — which is what makes "no caps" bit-identical.
				Arcs.Add(WindowStart + i * Step);
			}
		}

		return Arcs;
	}

	/** Arc-length cut positions, ascending and deduplicated. */
	TArray<double> MakeKnotArcs(const FPolylineSplineCurves& Curves, const FSplineMeshSegmentParams& Params)
	{
		const double Length = Curves.SplineCurves.GetSplineLength();

		double StartCap = 0.0;
		double EndCap = 0.0;
		ResolveCaps(Curves, Params, StartCap, EndCap);
		const bool bHasCap = (StartCap > 0.0 || EndCap > 0.0);

		TArray<double> Arcs;

		if (bHasCap && StartCap + EndCap > Length - MinSegmentArc)
		{
			// The caps do not fit. Squeeze them proportionally rather than dropping one: a run shorter than its
			// own terminals is a short run OF terminals, not a run with one terminal missing. No body is emitted.
			Arcs.Add(0.0);
			if (StartCap > 0.0 && EndCap > 0.0)
			{
				Arcs.Add(Length * StartCap / (StartCap + EndCap));
			}
			Arcs.Add(Length);
		}
		else
		{
			// The guard above is on bHasCap as well, so a strip with no caps and no length falls through here and
			// degenerates exactly as it did before — one arc pair that the dedup below collapses to nothing.
			Arcs = MakeInteriorArcs(Curves, Params, StartCap, EndCap, Length);
			if (StartCap > 0.0)
			{
				Arcs.Insert(0.0, 0);
			}
			if (EndCap > 0.0)
			{
				Arcs.Add(Length);
			}
		}

		// Coincident keys (two attribute keys at one SOffset) would otherwise become a zero-length segment.
		for (int32 i = Arcs.Num() - 1; i > 0; --i)
		{
			if (Arcs[i] - Arcs[i - 1] < MinSegmentArc)
			{
				Arcs.RemoveAt(i);
			}
		}

		return Arcs;
	}
}

TArray<FSplineMeshKnot> BuildSplineMeshKnots(
	const FPolylineSplineCurves& Curves,
	const FSplineMeshSegmentParams& Params)
{
	const FSplineCurves& SplineCurves = Curves.SplineCurves;

	const TArray<double> Arcs = MakeKnotArcs(Curves, Params);
	if (Arcs.Num() < 2)
	{
		return {};
	}

	TArray<FSplineMeshKnot> Knots;
	Knots.Reserve(Arcs.Num());

	// Surface roll comes out of a rotator, so it is wrapped to (-180, 180]. Unwrapping it along the chain
	// costs nothing and stops a segment that straddles the wrap from twisting the long way round. The
	// AUTHORED roll is added afterwards, unwrapped: a key that asks for 720 degrees means it.
	float PreviousSurfaceRoll = 0.f;

	for (int32 i = 0; i < Arcs.Num(); ++i)
	{
		const double Arc = Arcs[i];
		const float Param = SplineCurves.ReparamTable.Eval((float)Arc, 0.0f);

		FSplineMeshKnot Knot;
		Knot.Arc = Arc;
		Knot.Pos = SplineCurves.Position.Eval(Param, FVector::ZeroVector);
		Knot.Dir = SplineFitUtils::CurveDirectionAtArcLength(SplineCurves, Arc);
		Knot.Scale = Curves.ScaleCurve.Eval(Param, FVector2D(1.0, 1.0));
		Knot.Offset = Curves.OffsetCurve.Eval(Param, FVector2D::ZeroVector);
		Knot.LeftWidth = Curves.LeftWidthCurve.Eval(Param, 0.f);
		Knot.RightWidth = Curves.RightWidthCurve.Eval(Param, 0.f);

		float SurfaceRoll = Params.bAlignWorldUpVector ? 0.f : SurfaceRollAtParam(SplineCurves, Param);
		if (i > 0)
		{
			SurfaceRoll = PreviousSurfaceRoll + FMath::UnwindRadians(SurfaceRoll - PreviousSurfaceRoll);
		}
		PreviousSurfaceRoll = SurfaceRoll;

		Knot.Roll = SurfaceRoll + FMath::DegreesToRadians((float)Curves.RollCurve.Eval(Param, 0.f));

		Knots.Add(Knot);
	}

	// A ring closes on itself, but the reference curve does not know that: it was fitted as an OPEN curve, so
	// its derivative at each end is one-sided and the two ends disagree at the very point where the first and
	// last segment meet. Average them into one direction, exactly as an interior knot has one.
	// The test is EndsFormClosedRing — see there for why it is guarded twice and why it is shared.
	if (Knots.Num() >= 3)
	{
		FSplineMeshKnot& First = Knots[0];
		FSplineMeshKnot& Last = Knots.Last();
		if (EndsFormClosedRing(First.Pos, First.Dir, Last.Pos, Last.Dir))
		{
			const FVector Welded = (First.Dir + Last.Dir).GetSafeNormal();
			if (!Welded.IsNearlyZero())
			{
				First.Dir = Welded;
				Last.Dir = Welded;
			}
		}
	}

	return Knots;
}

TArray<FSplineMeshSegments::FSegment> BuildSplineMeshSegments(
	const FPolylineSplineCurves& Curves,
	const FSplineMeshSegmentParams& Params)
{
	const TArray<FSplineMeshKnot> Knots = BuildSplineMeshKnots(Curves, Params);

	TArray<FSplineMeshSegments::FSegment> OutSegments;
	if (Knots.Num() < 2)
	{
		return OutSegments;
	}
	OutSegments.Reserve(Knots.Num() - 1);

	// The same resolution MakeKnotArcs used, so a segment is flagged as a cap exactly when a window was cut for
	// it. Guarding on the cap and not on the index alone is what keeps a descriptor with no cap mesh from ever
	// seeing a flagged segment.
	double StartCap = 0.0;
	double EndCap = 0.0;
	ResolveCaps(Curves, Params, StartCap, EndCap);

	for (int32 i = 0; i + 1 < Knots.Num(); ++i)
	{
		const FSplineMeshKnot& A = Knots[i];
		const FSplineMeshKnot& B = Knots[i + 1];

		FSplineMeshSegments::FSegment& Segment = OutSegments.Add_GetRef({});
		Segment.bAlignWorldUpVector = Params.bAlignWorldUpVector;
		Segment.Profile = nullptr; // stamped by the caller
		Segment.bIsRunStart = (i == 0) && StartCap > 0.0;
		Segment.bIsRunEnd = (i + 2 == Knots.Num()) && EndCap > 0.0;

		// Every field below is COPIED from the knot, never re-evaluated. See FSplineMeshKnot.
		Segment.SplineMeshParams.StartPos = A.Pos;
		Segment.SplineMeshParams.EndPos = B.Pos;
		Segment.SplineMeshParams.StartScale = A.Scale;
		Segment.SplineMeshParams.EndScale = B.Scale;
		Segment.SplineMeshParams.StartOffset = A.Offset;
		Segment.SplineMeshParams.EndOffset = B.Offset;
		Segment.SplineMeshParams.StartRoll = A.Roll;
		Segment.SplineMeshParams.EndRoll = B.Roll;
		Segment.StartLeftWidth = A.LeftWidth;
		Segment.StartRightWidth = A.RightWidth;
		Segment.EndLeftWidth = B.LeftWidth;
		Segment.EndRightWidth = B.RightWidth;

		// The one genuinely per-segment quantity: the magnitudes. Directions come from the knots, so the
		// Hermite derivative at t=1 here and at t=0 of the next segment are parallel by construction.
		SplineFitUtils::FitHermiteTangents(Curves.SplineCurves, A.Arc, B.Arc,
			A.Pos, B.Pos, A.Dir, B.Dir,
			Segment.SplineMeshParams.StartTangent,
			Segment.SplineMeshParams.EndTangent);
	}

	return OutSegments;
}

} // namespace MetaRoad
