/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadTriangulationSurfaceSource.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "RoadSurfaceLift.h"

namespace MetaRoad
{

FRoadTriangulationSurfaceSource::FRoadTriangulationSurfaceSource(
	const FRoadTriangulationData& InData, const FRoadZoneType& InIslandZoneType)
{
	const FEmittedSurface Emitted = ResolveEmittedSurface(InData);

	Triangles.Reserve(InData.Triangles.Num());

	for (int32 TID = 0; TID < InData.Triangles.Num(); ++TID)
	{
		if (!Emitted.IsEmitted(TID))
		{
			continue;
		}

		const UE::Geometry::FIndex3i& Tri = InData.Triangles[TID];
		if (!InData.Vertices3d.IsValidIndex(Tri.A) ||
			!InData.Vertices3d.IsValidIndex(Tri.B) ||
			!InData.Vertices3d.IsValidIndex(Tri.C))
		{
			continue;
		}

		const FProceduralPolygon* Owner = Emitted.OwnerOf(TID);

		FEntry Entry;

		// THE LIFT, from the polygon that won this triangle. A junction eye has no owner and takes none: it is
		// carriageway, which is never raised. Reading it per TRIANGLE rather than per vertex is what keeps a
		// kerb a vertical step -- the row a lane shares with the pavement beside it carries 0 from one side and
		// the full lift from the other, and both are correct.
		auto Corner = [&InData, Owner](int32 VID) -> FVector
		{
			FVector P = InData.Vertices3d[VID].Vertex;
			if (Owner)
			{
				P.Z += ResolveVertexLift(InData, *Owner, VID);
			}
			return P;
		};

		Entry.A = Corner(Tri.A);
		Entry.B = Corner(Tri.B);
		Entry.C = Corner(Tri.C);

		// The zone the BUILD claimed here, resolved through the RoadZone attribute's spans exactly as the
		// surface op paints it. An eye belongs to no polygon, so it takes the authored island type -- NOT the
		// zone of some neighbouring driving polygon, which is the guess that once made the mesh say Undirected
		// while the snapshot said Driving.
		if (Owner)
		{
			const FRoadZone* Zone = Owner->GetRoadZoneForTri(TID).GetPtr<FRoadZone>();
			Entry.Zone = Zone ? Zone->ZoneType : FRoadZoneType{};
		}
		else
		{
			Entry.Zone = InIslandZoneType;
		}

		const int32 Index = Triangles.Add(MoveTemp(Entry));

		const FEntry& Added = Triangles[Index];
		const FVector2D P0(Added.A), P1(Added.B), P2(Added.C);
		const FVector2D BoundsMin(FMath::Min3(P0.X, P1.X, P2.X), FMath::Min3(P0.Y, P1.Y, P2.Y));
		const FVector2D BoundsMax(FMath::Max3(P0.X, P1.X, P2.X), FMath::Max3(P0.Y, P1.Y, P2.Y));

		const FIntPoint Min = CellOf(BoundsMin);
		const FIntPoint Max = CellOf(BoundsMax);
		for (int32 X = Min.X; X <= Max.X; ++X)
		{
			for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
			{
				Grid.FindOrAdd(FIntPoint(X, Y)).Add(Index);
			}
		}
	}
}

void FRoadTriangulationSurfaceSource::QueryTriangles(const FBox2D& Bounds, TArray<int32>& OutIndices) const
{
	OutIndices.Reset();
	if (Triangles.IsEmpty())
	{
		return;
	}

	// Deduplicated: a triangle spanning several cells is registered in each of them, and returning it twice
	// would stamp it twice -- two coincident copies of the same fragment, which is a z-fighting artefact no
	// automation test would ever see.
	TSet<int32> Seen;

	const FIntPoint Min = CellOf(Bounds.Min);
	const FIntPoint Max = CellOf(Bounds.Max);
	for (int32 X = Min.X; X <= Max.X; ++X)
	{
		for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
		{
			if (const TArray<int32>* Bucket = Grid.Find(FIntPoint(X, Y)))
			{
				for (const int32 Index : *Bucket)
				{
					bool bAlready = false;
					Seen.Add(Index, &bAlready);
					if (!bAlready)
					{
						OutIndices.Add(Index);
					}
				}
			}
		}
	}
}

void FRoadTriangulationSurfaceSource::GetTriangle(int32 Index, FVector& A, FVector& B, FVector& C) const
{
	if (!Triangles.IsValidIndex(Index))
	{
		A = B = C = FVector::ZeroVector;
		return;
	}
	const FEntry& Entry = Triangles[Index];
	A = Entry.A;
	B = Entry.B;
	C = Entry.C;
}

const FRoadZoneType& FRoadTriangulationSurfaceSource::GetZone(int32 Index) const
{
	static const FRoadZoneType None;
	return Triangles.IsValidIndex(Index) ? Triangles[Index].Zone : None;
}

} // namespace MetaRoad
