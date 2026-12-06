/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSegmentIndex.h"
#include "SegmentTypes.h"

using namespace MetaRoad;
using namespace UE::Geometry;

void FRoadSegmentIndex::Build(int32 Count, TFunctionRef<void(int32, FVector2d&, FVector2d&)> GetEndpoints, double InCellSize)
{
	CellSize = FMath::Max(InCellSize, 1.0);
	Cells.Reset();
	Endpoints.Reset();
	Endpoints.SetNum(Count);

	for (int32 Index = 0; Index < Count; ++Index)
	{
		FVector2d A, B;
		GetEndpoints(Index, A, B);
		Endpoints[Index] = { A, B };

		const FIntPoint Min = ToCell(FVector2d(FMath::Min(A.X, B.X), FMath::Min(A.Y, B.Y)));
		const FIntPoint Max = ToCell(FVector2d(FMath::Max(A.X, B.X), FMath::Max(A.Y, B.Y)));
		for (int32 X = Min.X; X <= Max.X; ++X)
		{
			for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
			{
				Cells.FindOrAdd(FIntPoint(X, Y)).Add(Index);
			}
		}
	}
}

void FRoadSegmentIndex::Build(TArrayView<const TPair<FVector2d, FVector2d>> Segments, double InCellSize)
{
	Build(Segments.Num(), [&Segments](int32 Index, FVector2d& A, FVector2d& B)
	{
		A = Segments[Index].Key;
		B = Segments[Index].Value;
	}, InCellSize);
}

void FRoadSegmentIndex::Query(const FVector2d& P, double Radius, TArray<int32>& OutIndices) const
{
	OutIndices.Reset();
	const FIntPoint Min = ToCell(FVector2d(P.X - Radius, P.Y - Radius));
	const FIntPoint Max = ToCell(FVector2d(P.X + Radius, P.Y + Radius));
	for (int32 X = Min.X; X <= Max.X; ++X)
	{
		for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
		{
			if (const TArray<int32>* Found = Cells.Find(FIntPoint(X, Y)))
			{
				for (int32 Index : *Found)
				{
					OutIndices.AddUnique(Index); // a segment spanning several cells appears once
				}
			}
		}
	}
}

double FRoadSegmentIndex::DistanceTo(int32 Index, const FVector2d& P) const
{
	const TPair<FVector2d, FVector2d>& Seg = Endpoints[Index];
	return FMath::Sqrt(FMath::Max(TSegment2<double>::FastDistanceSquared(Seg.Key, Seg.Value, P), 0.0));
}

FVector2d FRoadSegmentIndex::ClosestPointOn(int32 Index, const FVector2d& P) const
{
	const TPair<FVector2d, FVector2d>& Seg = Endpoints[Index];
	const FVector2d AB = Seg.Value - Seg.Key;
	const double LenSq = AB.SquaredLength();
	if (LenSq <= UE_DOUBLE_SMALL_NUMBER)
	{
		return Seg.Key;
	}
	const double T = FMath::Clamp((P - Seg.Key).Dot(AB) / LenSq, 0.0, 1.0);
	return Seg.Key + AB * T;
}

int32 FRoadSegmentIndex::FindNearest(const FVector2d& P, double StartRadius, double MaxRadius,
                                     TFunctionRef<bool(int32)> Filter, double* OutDistance) const
{
	TArray<int32> Candidates;
	for (double Radius = FMath::Max(StartRadius, 1.0); ; Radius *= 2.0)
	{
		Query(P, Radius, Candidates);
		int32 Best = INDEX_NONE;
		double BestDist = TNumericLimits<double>::Max();
		for (int32 Index : Candidates)
		{
			if (!Filter(Index))
			{
				continue;
			}
			const double Dist = DistanceTo(Index, P);
			if (Dist < BestDist)
			{
				BestDist = Dist;
				Best = Index;
			}
		}
		if (Best != INDEX_NONE && OutDistance)
		{
			*OutDistance = BestDist;
		}
		// Only trust a hit once the disc is fully inside the cells we looked at, otherwise a nearer segment
		// could sit just outside the queried band.
		if (Best != INDEX_NONE && BestDist <= Radius)
		{
			return Best;
		}
		if (Radius >= MaxRadius)
		{
			return Best; // give up refining; whatever we found is the best available
		}
	}
}

bool FRoadSegmentIndex::HasSegmentWithin(const FVector2d& P, double Distance, TFunctionRef<bool(int32)> Filter) const
{
	TArray<int32> Candidates;
	Query(P, Distance, Candidates);
	for (int32 Index : Candidates)
	{
		if (Filter(Index) && DistanceTo(Index, P) < Distance)
		{
			return true;
		}
	}
	return false;
}
