/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadEmittedSurface.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "RoadRegionUtils.h"

namespace MetaRoad
{

FEmittedSurface ResolveEmittedSurface(const FRoadTriangulationData& Data)
{
	FEmittedSurface Out;

	const int32 NumTri = Data.Triangles.Num();
	Out.Owner.Init(nullptr, NumTri);
	Out.Emitted.Init(false, NumTri);

	// FIRST WRITER WINS, in the ops' order -- the same rule SurfaceAssembly::InsertClaimedTriangle applies when
	// it actually builds the mesh, and the same order: driving surface, then sidewalks.
	auto ClaimFrom = [&Out](const TArray<const FProceduralPolygon*>& Polys)
	{
		for (const FProceduralPolygon* Poly : Polys)
		{
			for (const int32 TID : Poly->TrianglesIDs)
			{
				if (!Out.Owner.IsValidIndex(TID) || Out.Owner[TID] != nullptr || Out.Emitted[TID])
				{
					continue;
				}
				Out.Owner[TID] = Poly;
				Out.Emitted[TID] = true;
			}
		}
	};

	ClaimFrom(RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>(Data));
	ClaimFrom(RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneSidewalk>(Data));

	// The junction "eyes": claimed by no polygon and paved anyway, because FDriveSurfaceOp inserts them
	// explicitly. Emitted with NO owner -- "nobody claimed it" and "it is the interior" are different facts,
	// and a caller resolving a zone has to take the authored island type rather than guess a neighbour's.
	for (const int32 TID : RegionUtils::GetFilledIslandTriangles(Data, FRoadZoneDriving::StaticStruct()))
	{
		if (Out.Emitted.IsValidIndex(TID) && !Out.Emitted[TID])
		{
			Out.Emitted[TID] = true;
		}
	}

	return Out;
}

} // namespace MetaRoad
