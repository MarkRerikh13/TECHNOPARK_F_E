/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadPolygonIndex.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

using namespace MetaRoad;
using namespace UE::Geometry;

void FRoadPolygonIndex::Build(const FRoadTriangulationData& Data, double CellSize)
{
	Cell = FMath::Max(CellSize, 1.0);
	Entries.Reset();
	Cells.Reset();
	PolyToEntry.Reset();

	for (int32 PolyIndex = 0; PolyIndex < Data.Polygons.Num(); ++PolyIndex)
	{
		const FProceduralPolygon& Poly = *Data.Polygons[PolyIndex];
		// An open feature line never fills and claims no triangles, so a point attributed to it would be a
		// vertex no polygon owns -> "Mesh is broken" at the height pass.
		if (Poly.IsPolyline() || Poly.Poly2d.VertexCount() < 3)
		{
			continue;
		}

		FEntry Entry;
		Entry.PolyIndex = PolyIndex;
		Entry.Poly = &Poly;
		Entry.bSimpleFill = (Poly.GetType() == ERoadPolygonType::Simple);
		Poly.BuildHolePolygons(Entry.Holes);
		const int32 Slot = Entries.Add(MoveTemp(Entry));
		PolyToEntry.Add(&Poly, PolyIndex);

		const FAxisAlignedBox2d Box = Poly.Poly2d.Bounds();
		const FIntPoint Min = ToCell(Box.Min);
		const FIntPoint Max = ToCell(Box.Max);
		for (int32 X = Min.X; X <= Max.X; ++X)
		{
			for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
			{
				Cells.FindOrAdd(FIntPoint(X, Y)).Add(Slot);
			}
		}
	}
}

int32 FRoadPolygonIndex::FindOwner(const FVector2d& P) const
{
	const TArray<int32>* Found = Cells.Find(ToCell(P));
	if (!Found)
	{
		return INDEX_NONE;
	}
	for (int32 Slot : *Found)
	{
		const FEntry& Entry = Entries[Slot];
		if (!Entry.Poly->Poly2d.Contains(P))
		{
			continue;
		}
		bool bInHole = false;
		for (const FPolygon2d& Hole : Entry.Holes)
		{
			if (Hole.Contains(P))
			{
				bInHole = true;
				break;
			}
		}
		if (!bInHole)
		{
			return Entry.PolyIndex;
		}
	}
	return INDEX_NONE;
}

bool FRoadPolygonIndex::IsInSimpleFillHole(const FVector2d& P) const
{
	const TArray<int32>* Found = Cells.Find(ToCell(P));
	if (!Found)
	{
		return false;
	}
	for (int32 Slot : *Found)
	{
		const FEntry& Entry = Entries[Slot];
		if (!Entry.bSimpleFill || Entry.Holes.IsEmpty())
		{
			continue;
		}
		for (const FPolygon2d& Hole : Entry.Holes)
		{
			if (Hole.Contains(P))
			{
				return true;
			}
		}
	}
	return false;
}

int32 FRoadPolygonIndex::IndexOf(const FProceduralPolygon* Poly) const
{
	const int32* Found = PolyToEntry.Find(Poly);
	return Found ? *Found : INDEX_NONE;
}
