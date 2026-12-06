/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadCurbCut.h"
#include "Algo/Sort.h"

namespace
{
	/** Border sample placed just outside the profile so the ramp starts from a vertex at full height. */
	constexpr double CurbCutBorder = 5.0;

	/** Shortest signed arc from B to A on a ring of length Period (Period <= 0 => plain difference). */
	double ShortestArcDelta(double A, double B, double Period)
	{
		double Delta = A - B;
		if (Period > UE_DOUBLE_SMALL_NUMBER)
		{
			Delta = FMath::Fmod(Delta, Period);
			if (Delta > Period * 0.5)
			{
				Delta -= Period;
			}
			else if (Delta < -Period * 0.5)
			{
				Delta += Period;
			}
		}
		return Delta;
	}

	double WrapArc(double S, double Period)
	{
		if (Period <= UE_DOUBLE_SMALL_NUMBER)
		{
			return S;
		}
		double Wrapped = FMath::Fmod(S, Period);
		if (Wrapped < 0.0)
		{
			Wrapped += Period;
		}
		return Wrapped;
	}
}

double FRoadCurbCut::GetSpan() const
{
	const double SpanA = WidthA + 2.0 * (FalloffA + CurbCutBorder);
	const double SpanB = bIsCross ? SpanA : (WidthB + 2.0 * (FalloffB + CurbCutBorder));
	return FMath::Max(SpanA, SpanB);
}

FInterpCurve<double> FRoadCurbCut::GetCurveByProgress(double SCenter, double Progress) const
{
	// Past the cut's lateral extent there is no cut at all. An EMPTY curve evaluates to the caller's default (0 =
	// untouched), which is exactly what the height and sampling paths want.
	if (!bIsCross && Progress > 1.0)
	{
		return {};
	}

	const double A = bIsCross ? 0.0 : FMath::Clamp(Progress, 0.0, 1.0);
	const double Falloff = FMath::Lerp(FalloffA, FalloffB, A);
	const double Width = FMath::Lerp(WidthA, WidthB, A);

	FInterpCurve<double> Curve;
	Curve.AddPoint(SCenter - Width * 0.5 - Falloff, 0.0);
	Curve.AddPoint(SCenter - Width * 0.5, 1.0);
	Curve.AddPoint(SCenter + Width * 0.5, 1.0);
	Curve.AddPoint(SCenter + Width * 0.5 + Falloff, 0.0);

	if (bSmooth)
	{
		for (auto& It : Curve.Points)
		{
			It.InterpMode = EInterpCurveMode::CIM_CurveAuto;
		}
	}

	return Curve;
}

void FRoadCurbCut::GetAdditionalOffsets(double SCenter, double Progress, TArray<double>& OutS, double SPeriod) const
{
	const FInterpCurve<double> Curve = GetCurveByProgress(SCenter, Progress);
	if (Curve.Points.Num() < 1)
	{
		return;
	}

	const int32 FirstAdded = OutS.Num();

	OutS.Add(Curve.Points[0].InVal - CurbCutBorder);

	for (int i = 0; i < Curve.Points.Num() - 1; ++i)
	{
		const double S0 = Curve.Points[i].InVal;
		const double S1 = Curve.Points[i + 1].InVal;
		const double Step = (S1 - S0) / MeshDensity;

		for (int j = 0; j < MeshDensity; ++j)
		{
			OutS.Add(S0 + Step * j);
		}
	}

	OutS.Add(Curve.Points.Last().InVal);
	OutS.Add(Curve.Points.Last().InVal + CurbCutBorder);

	// A closed host samples a fixed [0, Length] range, so a cut straddling the seam must hand back its far half
	// wrapped to the other end rather than as an out-of-range value the sampler would silently drop.
	if (SPeriod > UE_DOUBLE_SMALL_NUMBER)
	{
		for (int32 i = FirstAdded; i < OutS.Num(); ++i)
		{
			OutS[i] = WrapArc(OutS[i], SPeriod);
		}
	}
}

double FRoadCurbCut::ApplyHeight(double SCenter, double S, double Progress, double InHeight, double SPeriod) const
{
	// Full cut at the curb, fading to none at the extent; a cross cut keeps full strength all the way in.
	const double HeightMul = bIsCross ? 1.0 : FMath::Lerp(1.0, 0.0, FMath::Clamp(Progress, 0.0, 1.0));
	const FInterpCurve<double> Curve = GetCurveByProgress(SCenter, Progress);

	// Measure along the shortest arc so a cut centred near the seam still reaches the vertices on the far side.
	const double LocalS = SCenter + ShortestArcDelta(S, SCenter, SPeriod);

	return (1.0 - Curve.Eval(LocalS, 0.0) * HeightMul) * InHeight;
}

// ---------------------------------------------------------------------------------------------------------------

namespace MetaRoad::CurbCutRing
{

void BuildArcLengths(const TArray<FVector>& Points, TArray<double>& OutArcs)
{
	const int32 Num = Points.Num();
	OutArcs.Reset(Num + 1);
	OutArcs.Add(0.0);
	for (int32 i = 0; i < Num; ++i)
	{
		// Planar length throughout: every query into a ring comes from the 2D arrangement, so a 3D metric would
		// make the two disagree on a sloped sidewalk.
		OutArcs.Add(OutArcs.Last() + FVector2D::Distance(FVector2D(Points[i]), FVector2D(Points[(i + 1) % Num])));
	}
}

double InwardSign(const TArray<FVector>& Points)
{
	double SignedArea2 = 0.0;
	const int32 Num = Points.Num();
	for (int32 i = 0; i < Num; ++i)
	{
		const FVector& A = Points[i];
		const FVector& B = Points[(i + 1) % Num];
		SignedArea2 += (A.X * B.Y - B.X * A.Y);
	}
	// CCW (positive area) => the interior is to the LEFT of the travel direction, which is the +1 sense of the
	// left-hand normal used by SampleInward.
	return SignedArea2 >= 0.0 ? 1.0 : -1.0;
}

void ProjectOnRing(const TArray<FVector>& Points, const TArray<double>& Arcs,
	const FVector2D& Query, double& OutArc, double& OutDistance)
{
	OutArc = 0.0;
	OutDistance = 0.0;

	const int32 Num = Points.Num();
	if (Num < 2 || Arcs.Num() != Num + 1)
	{
		return;
	}

	double BestDistSq = TNumericLimits<double>::Max();
	for (int32 i = 0; i < Num; ++i)
	{
		const FVector2D A(Points[i]);
		const FVector2D B(Points[(i + 1) % Num]);
		const FVector2D AB = B - A;
		const double L2 = AB.SizeSquared();
		double T = (L2 > 1e-8) ? FVector2D::DotProduct(Query - A, AB) / L2 : 0.0;
		T = FMath::Clamp(T, 0.0, 1.0);
		const FVector2D P = A + AB * T;
		const double DistSq = FVector2D::DistSquared(Query, P);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			OutArc = FMath::Lerp(Arcs[i], Arcs[i + 1], T);
		}
	}
	OutDistance = FMath::Sqrt(BestDistSq);
}

FVector2D SampleInward(const TArray<FVector>& Points, const TArray<double>& Arcs,
	double Arc, double InwardDistance, double InInwardSign)
{
	const int32 Num = Points.Num();
	if (Num < 2 || Arcs.Num() != Num + 1)
	{
		return Num > 0 ? FVector2D(Points[0]) : FVector2D::ZeroVector;
	}

	const double Total = Arcs.Last();
	Arc = WrapArc(Arc, Total);

	int32 Seg = 0;
	while (Seg + 1 < Num && Arcs[Seg + 1] <= Arc)
	{
		++Seg;
	}

	const FVector2D A(Points[Seg]);
	const FVector2D B(Points[(Seg + 1) % Num]);
	const double SegLen = Arcs[Seg + 1] - Arcs[Seg];
	const double T = SegLen > UE_DOUBLE_SMALL_NUMBER ? FMath::Clamp((Arc - Arcs[Seg]) / SegLen, 0.0, 1.0) : 0.0;

	const FVector2D P = A + (B - A) * T;
	const FVector2D Dir = (B - A).GetSafeNormal();
	const FVector2D LeftNormal(-Dir.Y, Dir.X);

	return P + LeftNormal * (InInwardSign * InwardDistance);
}

void InsertExtraSamples(TArray<FVector>& Points, const TArray<double>& TargetArcs,
	TArray<int32>& OutOldToNew, double MinSpacing)
{
	const int32 Num = Points.Num();
	OutOldToNew.Reset(Num);
	for (int32 i = 0; i < Num; ++i)
	{
		OutOldToNew.Add(i);
	}

	if (Num < 2 || TargetArcs.Num() == 0)
	{
		return;
	}

	TArray<double> Arcs;
	BuildArcLengths(Points, Arcs);
	const double Total = Arcs.Last();
	if (Total <= UE_DOUBLE_SMALL_NUMBER)
	{
		return;
	}

	TArray<double> Targets;
	Targets.Reserve(TargetArcs.Num());
	for (double S : TargetArcs)
	{
		Targets.Add(WrapArc(S, Total));
	}
	Algo::Sort(Targets);

	TArray<FVector> Result;
	Result.Reserve(Num + Targets.Num());

	int32 Cursor = 0;
	for (int32 i = 0; i < Num; ++i)
	{
		OutOldToNew[i] = Result.Num();
		Result.Add(Points[i]);

		const double SegStart = Arcs[i];
		const double SegEnd = Arcs[i + 1];
		const double SegLen = SegEnd - SegStart;

		while (Cursor < Targets.Num() && Targets[Cursor] < SegStart + MinSpacing)
		{
			++Cursor; // already covered by an existing vertex (or by a previous segment)
		}
		while (Cursor < Targets.Num() && Targets[Cursor] <= SegEnd - MinSpacing)
		{
			// Split ON the chord: the ring's shape is untouched, it only gains vertices. Anything else would
			// move the fill boundary away from the curb line the producer emits from the same ring.
			const double T = SegLen > UE_DOUBLE_SMALL_NUMBER ? (Targets[Cursor] - SegStart) / SegLen : 0.0;
			Result.Add(FMath::Lerp(Points[i], Points[(i + 1) % Num], T));
			++Cursor;
		}
	}

	Points = MoveTemp(Result);
}

void ExtractWindow(const TArray<FVector>& Points, const TArray<double>& Arcs,
	double ArcCentre, double HalfSpan, TArray<FVector2D>& OutChain, TArray<double>& OutArcs)
{
	OutChain.Reset();
	OutArcs.Reset();

	const int32 Num = Points.Num();
	if (Num < 2 || Arcs.Num() != Num + 1)
	{
		return;
	}

	const double Total = Arcs.Last();
	if (Total <= UE_DOUBLE_SMALL_NUMBER)
	{
		return;
	}

	// A window wider than the ring degenerates to the whole ring walked once.
	const double Half = FMath::Min(HalfSpan, Total * 0.5);
	const double Start = WrapArc(ArcCentre - Half, Total);
	const double End = Start + 2.0 * Half;

	// Index of the last vertex at or before Start.
	int32 First = 0;
	while (First + 1 < Num && Arcs[First + 1] <= Start)
	{
		++First;
	}

	// Walk forward, unwrapping the arc so it stays strictly increasing across the seam.
	double Lap = 0.0;
	for (int32 Step = 0; Step <= Num; ++Step)
	{
		const int32 i = (First + Step) % Num;
		if (Step > 0 && i == 0)
		{
			Lap += Total; // wrapped past the seam
		}
		const double Arc = Arcs[i] + Lap;

		OutChain.Add(FVector2D(Points[i]));
		OutArcs.Add(Arc);

		if (Arc >= End && OutChain.Num() >= 2)
		{
			break;
		}
	}
}

void ProjectOnChain(const TArray<FVector2D>& Chain, const TArray<double>& Arcs,
	const FVector2D& Query, double& OutArc, double& OutDistance)
{
	OutArc = 0.0;
	OutDistance = TNumericLimits<double>::Max();

	const int32 Num = Chain.Num();
	if (Num < 2 || Arcs.Num() != Num)
	{
		return;
	}

	double BestDistSq = TNumericLimits<double>::Max();
	for (int32 i = 0; i + 1 < Num; ++i)
	{
		const FVector2D A = Chain[i];
		const FVector2D B = Chain[i + 1];
		const FVector2D AB = B - A;
		const double L2 = AB.SizeSquared();
		double T = (L2 > 1e-8) ? FVector2D::DotProduct(Query - A, AB) / L2 : 0.0;
		T = FMath::Clamp(T, 0.0, 1.0);
		const double DistSq = FVector2D::DistSquared(Query, A + AB * T);
		if (DistSq < BestDistSq)
		{
			BestDistSq = DistSq;
			OutArc = FMath::Lerp(Arcs[i], Arcs[i + 1], T);
		}
	}
	OutDistance = FMath::Sqrt(BestDistSq);
}

} // namespace MetaRoad::CurbCutRing
