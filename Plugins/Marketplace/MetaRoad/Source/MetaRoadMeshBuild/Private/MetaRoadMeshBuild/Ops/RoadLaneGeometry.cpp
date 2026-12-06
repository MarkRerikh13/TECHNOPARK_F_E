/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLaneGeometry.h"

#include "RoadRegionUtils.h" // MakeEdgeKey -- the one edge-key layout of the build
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "Utils/SplineFitUtils.h"

namespace MetaRoad::LaneGeom
{

const FProceduralPolygon_RoadLane* AsLane(const FProceduralPolygon* Poly)
{
	return (Poly && Poly->GetType() == ERoadPolygonType::RoadLane)
		? static_cast<const FProceduralPolygon_RoadLane*>(Poly) : nullptr;
}

FVector LaneDirectionAtS(const FProceduralPolygon_RoadLane& Lane, double WindowS)
{
	return SplineFitUtils::CurveDirectionAtArcLength(Lane.GetRoadSpline().SplineCurves, WindowS);
}

bool LaneDirectionAtVertex(const FRoadTriangulationData& Data, const FProceduralPolygon* Poly, int32 VID, FVector& OutDirection)
{
	const FProceduralPolygon_RoadLane* Lane = AsLane(Poly);
	const FRoadVertexInfo* Info = (Lane && Data.Vertices3d.IsValidIndex(VID)) ? Data.Vertices3d[VID].Infos.Find(Poly) : nullptr;
	if (!Info)
	{
		return false;
	}
	OutDirection = LaneDirectionAtS(*Lane, Lane->ResolveFrameSOffset(Info->Pos.SOffset));
	return !OutDirection.IsNearlyZero();
}

double AngleBetweenLinesDeg(const FVector& A, const FVector& B)
{
	return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FMath::Abs(FVector::DotProduct(A, B)), 0.0, 1.0)));
}

double DistanceToSegment(const FVector& P, const FVector& A, const FVector& B)
{
	const FVector AB = B - A;
	const double LenSq = AB.SquaredLength();
	if (LenSq < UE_DOUBLE_SMALL_NUMBER)
	{
		return (P - A).Length();
	}
	const double T = FMath::Clamp(((P - A) | AB) / LenSq, 0.0, 1.0);
	return (P - (A + AB * T)).Length();
}

FVector TriangleCentroid(const FRoadTriangulationData& Data, int32 TID)
{
	const FIndex3i& T = Data.Triangles[TID];
	return (Data.Vertices3d[T.A].Vertex + Data.Vertices3d[T.B].Vertex + Data.Vertices3d[T.C].Vertex) / 3.0;
}

double TriangleArea(const FRoadTriangulationData& Data, int32 TID)
{
	const FIndex3i& T = Data.Triangles[TID];
	return 0.5 * ((Data.Vertices3d[T.B].Vertex - Data.Vertices3d[T.A].Vertex)
	            ^ (Data.Vertices3d[T.C].Vertex - Data.Vertices3d[T.A].Vertex)).Length();
}

FTriAdjacency BuildTriAdjacency(const FRoadTriangulationData& Data, TConstArrayView<int32> TIDs)
{
	TMap<uint64, TArray<int32, TInlineAllocator<2>>> EdgeToTris;
	EdgeToTris.Reserve(TIDs.Num() * 2);
	for (const int32 TID : TIDs)
	{
		const FIndex3i& T = Data.Triangles[TID];
		EdgeToTris.FindOrAdd(RegionUtils::MakeEdgeKey(T.A, T.B)).Add(TID);
		EdgeToTris.FindOrAdd(RegionUtils::MakeEdgeKey(T.B, T.C)).Add(TID);
		EdgeToTris.FindOrAdd(RegionUtils::MakeEdgeKey(T.C, T.A)).Add(TID);
	}

	FTriAdjacency Adjacency;
	Adjacency.Neighbours.Reserve(TIDs.Num());
	for (const int32 TID : TIDs)
	{
		Adjacency.Neighbours.Add(TID);
	}
	for (const TPair<uint64, TArray<int32, TInlineAllocator<2>>>& It : EdgeToTris)
	{
		const TArray<int32, TInlineAllocator<2>>& Tris = It.Value;
		for (int32 I = 0; I < Tris.Num(); ++I)
		{
			for (int32 J = I + 1; J < Tris.Num(); ++J)
			{
				Adjacency.Neighbours[Tris[I]].AddUnique(Tris[J]);
				Adjacency.Neighbours[Tris[J]].AddUnique(Tris[I]);
			}
		}
	}
	return Adjacency;
}

void ConnectedRegions(
	const FTriAdjacency& Adjacency,
	TConstArrayView<int32> Seeds,
	TFunctionRef<bool(int32)> InPool,
	TArray<TArray<int32>>& OutRegions)
{
	TSet<int32> Visited;
	for (const int32 Seed : Seeds)
	{
		if (Visited.Contains(Seed) || !InPool(Seed))
		{
			continue;
		}
		TArray<int32> Region;
		TArray<int32> Stack{ Seed };
		Visited.Add(Seed);
		while (!Stack.IsEmpty())
		{
			const int32 TID = Stack.Pop();
			Region.Add(TID);
			if (const TArray<int32, TInlineAllocator<3>>* Near = Adjacency.Find(TID))
			{
				for (const int32 Next : *Near)
				{
					if (!Visited.Contains(Next) && InPool(Next))
					{
						Visited.Add(Next);
						Stack.Add(Next);
					}
				}
			}
		}
		OutRegions.Add(MoveTemp(Region));
	}
}

double BoundsDiagonalCm(const FRoadTriangulationData& Data, TConstArrayView<int32> TIDs)
{
	FBox Bounds(ForceInit);
	for (const int32 TID : TIDs)
	{
		const FIndex3i& T = Data.Triangles[TID];
		for (int32 K = 0; K < 3; ++K)
		{
			Bounds += Data.Vertices3d[T[K]].Vertex;
		}
	}
	return Bounds.IsValid ? Bounds.GetSize().Length() : 0.0;
}

const TArray<int32>& CapRing(const FProceduralPolygon_RoadLane& Lane, bool bBegin)
{
	static const TArray<int32> NoRing;
	if (RegionUtils::IsLoopSeamCap(Lane, bBegin))
	{
		return NoRing;
	}
	return bBegin ? Lane.BeginCapVertices : Lane.EndCapVertices;
}

} // namespace MetaRoad::LaneGeom
