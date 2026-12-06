/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Utils/SplineFitUtils.h"
#include "Algo/Reverse.h"

namespace SplineFitUtils
{

// Dichotomic subdivision helper for AdaptivePolyline. Out already holds the range-start point A; this appends
// interior points then the range-end point B, in order.
static void AdaptiveSubdivide(TFunctionRef<FVector(double)> Sample, double PA, double PB,
	const FVector& A, const FVector& B, double MaxSqDist, double MinSeg, int32 Depth, TArray<FVector>& Out)
{
	const double ChordLenSq = FVector::DistSquared(A, B);
	if (Depth <= 0 || ChordLenSq <= MinSeg * MinSeg)
	{
		Out.Add(B);
		return;
	}
	const double PM = 0.5 * (PA + PB);
	const FVector M = Sample(PM);
	const FVector ChordMid = 0.5 * (A + B);
	if (FVector::DistSquared(M, ChordMid) <= MaxSqDist)
	{
		Out.Add(B);
		return;
	}
	AdaptiveSubdivide(Sample, PA, PM, A, M, MaxSqDist, MinSeg, Depth - 1, Out);
	AdaptiveSubdivide(Sample, PM, PB, M, B, MaxSqDist, MinSeg, Depth - 1, Out);
}

void AdaptivePolyline(TFunctionRef<FVector(double)> Sample, double P0, double P1,
	double MaxSquareDistanceFromSpline, double MinSegmentLength, TArray<FVector>& OutPoints)
{
	OutPoints.Reset();
	const bool bReversed = P0 > P1;
	const double A = bReversed ? P1 : P0;
	const double B = bReversed ? P0 : P1;
	if (FMath::IsNearlyEqual(A, B))
	{
		OutPoints.Add(Sample(A));
		return;
	}
	const FVector PA = Sample(A);
	const FVector PB = Sample(B);
	OutPoints.Add(PA);
	AdaptiveSubdivide(Sample, A, B, PA, PB, MaxSquareDistanceFromSpline, MinSegmentLength, /*Depth*/ 14, OutPoints);
	if (bReversed)
	{
		Algo::Reverse(OutPoints);
	}
}

bool FitHermiteTangents(
	TFunctionRef<FVector(double)> SamplePoint,
	const FVector& P0, const FVector& P3,
	FVector& OutT0, FVector& OutT3,
	int32 NumSamples)
{
	double SumA2 = 0.0, SumAB = 0.0, SumB2 = 0.0;
	FVector SumAR = FVector::ZeroVector;
	FVector SumBR = FVector::ZeroVector;

	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const double t = (double)i / (NumSamples + 1);
		const FVector Q = SamplePoint(t);

		const double t2 = t * t, t3 = t2 * t;
		const double h00 =  2*t3 - 3*t2 + 1;
		const double h10 =    t3 - 2*t2 + t;
		const double h01 = -2*t3 + 3*t2;
		const double h11 =    t3 -   t2;

		const FVector R = Q - (P0 * h00 + P3 * h01);
		SumA2 += h10 * h10;
		SumAB += h10 * h11;
		SumB2 += h11 * h11;
		SumAR += R * h10;
		SumBR += R * h11;
	}

	const double Det = SumA2 * SumB2 - SumAB * SumAB;
	if (FMath::Abs(Det) < 1e-10)
	{
		return false;
	}

	const double Inv = 1.0 / Det;
	OutT0 = (SumAR * SumB2 - SumBR * SumAB) * Inv;
	OutT3 = (SumBR * SumA2 - SumAR * SumAB) * Inv;
	return true;
}

void FitHermiteTangents(
	const FSplineCurves& SplineCurves,
	double SStart, double SEnd,
	const FVector& P0, const FVector& P3,
	FVector& OutT0, FVector& OutT3)
{
	const bool bFitted = FitHermiteTangents(
		[&SplineCurves, SStart, SEnd](double t) -> FVector
		{
			const double S   = SStart + t * (SEnd - SStart);
			const float  Key = SplineCurves.ReparamTable.Eval((float)S, 0.0f);
			return SplineCurves.Position.Eval(Key, FVector::ZeroVector);
		},
		P0, P3, OutT0, OutT3);

	if (!bFitted)
	{
		// Degenerate system — fall back to the curve's own end derivatives.
		const float KeyStart = SplineCurves.ReparamTable.Eval((float)SStart, 0.0f);
		const float KeyEnd   = SplineCurves.ReparamTable.Eval((float)SEnd,   0.0f);
		OutT0 = SplineCurves.Position.EvalDerivative(KeyStart, FVector::ZeroVector);
		OutT3 = SplineCurves.Position.EvalDerivative(KeyEnd,   FVector::ZeroVector);
	}
}

bool FitHermiteTangentLengths(
	TFunctionRef<FVector(double)> SamplePoint,
	const FVector& P0, const FVector& P3,
	const FVector& Dir0, const FVector& Dir3,
	double& OutLen0, double& OutLen3,
	int32 NumSamples)
{
	const FVector D0 = Dir0.GetSafeNormal();
	const FVector D3 = Dir3.GetSafeNormal();
	if (D0.IsNearlyZero() || D3.IsNearlyZero())
	{
		return false;
	}

	// Same normal equations as the free fit, projected onto the two fixed directions:
	//   Residual(t) = Q(t) - (h00*P0 + h01*P3),  unknowns a, b in  a*h10*D0 + b*h11*D3.
	//   [ Sum(h10^2)              Sum(h10*h11)*(D0.D3) ] [a]   [ Sum(h10*(R.D0)) ]
	//   [ Sum(h10*h11)*(D0.D3)    Sum(h11^2)           ] [b] = [ Sum(h11*(R.D3)) ]
	const double D0D3 = D0 | D3;

	double SumA2 = 0.0, SumAB = 0.0, SumB2 = 0.0, SumAR = 0.0, SumBR = 0.0;
	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const double t = (double)i / (NumSamples + 1);
		const FVector Q = SamplePoint(t);

		const double t2 = t * t, t3 = t2 * t;
		const double h00 =  2*t3 - 3*t2 + 1;
		const double h10 =    t3 - 2*t2 + t;
		const double h01 = -2*t3 + 3*t2;
		const double h11 =    t3 -   t2;

		const FVector R = Q - (P0 * h00 + P3 * h01);
		SumA2 += h10 * h10;
		SumAB += h10 * h11;
		SumB2 += h11 * h11;
		SumAR += h10 * (R | D0);
		SumBR += h11 * (R | D3);
	}

	// Non-singular for every direction pair: |D0D3| <= 1 only SHRINKS the off-diagonal, and Cauchy-Schwarz
	// on the (non-proportional) h10/h11 samples keeps SumAB^2 strictly below SumA2*SumB2. The guard is here
	// for a caller that passes a degenerate NumSamples, not for the geometry.
	const double A12 = SumAB * D0D3;
	const double Det = SumA2 * SumB2 - A12 * A12;
	if (FMath::Abs(Det) < UE_DOUBLE_SMALL_NUMBER)
	{
		return false;
	}

	const double Inv = 1.0 / Det;
	OutLen0 = (SumAR * SumB2 - SumBR * A12) * Inv;
	OutLen3 = (SumBR * SumA2 - SumAR * A12) * Inv;
	return true;
}

void FitHermiteTangents(
	const FSplineCurves& SplineCurves,
	double SStart, double SEnd,
	const FVector& P0, const FVector& P3,
	const FVector& Dir0, const FVector& Dir3,
	FVector& OutT0, FVector& OutT3)
{
	// The chord is the natural magnitude scale of the piece: a cubic that leaves along Dir0 and arrives
	// along Dir3 with |T| == chord traces a gentle arc, which is also the right answer when the fit fails.
	const double Chord = FVector::Dist(P0, P3);
	const double Fallback = (Chord > UE_DOUBLE_KINDA_SMALL_NUMBER) ? Chord : 1.0;

	double Len0 = Fallback, Len3 = Fallback;
	const bool bFitted = FitHermiteTangentLengths(
		[&SplineCurves, SStart, SEnd](double t) -> FVector
		{
			const double S   = SStart + t * (SEnd - SStart);
			const float  Key = SplineCurves.ReparamTable.Eval((float)S, 0.0f);
			return SplineCurves.Position.Eval(Key, FVector::ZeroVector);
		},
		P0, P3, Dir0, Dir3, Len0, Len3);

	if (!bFitted)
	{
		Len0 = Len3 = Fallback;
	}

	// A fitted magnitude may come out negative (the piece would leave BACKWARDS along its own direction,
	// i.e. a cusp at the joint) or absurdly large on a noisy sub-range. Clamping is safe for the seam:
	// continuity needs the DIRECTION only, and that is pinned.
	const double MinLen = 0.1 * Fallback;
	const double MaxLen = 4.0 * Fallback;
	OutT0 = Dir0.GetSafeNormal() * FMath::Clamp(Len0, MinLen, MaxLen);
	OutT3 = Dir3.GetSafeNormal() * FMath::Clamp(Len3, MinLen, MaxLen);
}

FVector CurveDirectionAtArcLength(const FSplineCurves& SplineCurves, double S)
{
	const float Key = SplineCurves.ReparamTable.Eval((float)S, 0.0f);
	const FVector Derivative = SplineCurves.Position.EvalDerivative(Key, FVector::ZeroVector).GetSafeNormal();
	if (!Derivative.IsNearlyZero())
	{
		return Derivative;
	}

	// Duplicated control points make the analytic derivative vanish. Central difference over a fixed
	// arc-length window instead — fixed, because the window must not depend on which segment is asking.
	constexpr double Window = 1.0; // cm
	const double Length = SplineCurves.GetSplineLength();
	const double SA = FMath::Clamp(S - Window, 0.0, Length);
	const double SB = FMath::Clamp(S + Window, 0.0, Length);
	const FVector A = SplineCurves.Position.Eval(SplineCurves.ReparamTable.Eval((float)SA, 0.0f), FVector::ZeroVector);
	const FVector B = SplineCurves.Position.Eval(SplineCurves.ReparamTable.Eval((float)SB, 0.0f), FVector::ZeroVector);
	return (B - A).GetSafeNormal();
}

} // namespace SplineFitUtils
