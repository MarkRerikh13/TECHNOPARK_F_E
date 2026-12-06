/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/RoadSplineComponent.h"
#include "MetaRoadMeshBuild/Geometry/DynamicGraph2.h"
#include "DynamicMesh/DynamicMesh3.h"


namespace OpUtils 
{
	using namespace UE::Geometry;

	using TGIDFilter = TFunction<bool(int)>;
	METAROADMESHBUILD_API bool FindBoundary(const MetaRoad::FDynamicGraph2d& Graph, const TArray<FIndex2i> & SkipEdges, TArray<FIndex2i>& Boundary, const TGIDFilter& GIDFilter);
	METAROADMESHBUILD_API int FindBoundaries(const MetaRoad::FDynamicGraph2d& Graph, const TArray<FIndex2i>& SkipEdges, TArray<TArray<FIndex2i>>& Boundaries, TGIDFilter GIDFilter);
	inline int FindBoundaries(const MetaRoad::FDynamicGraph2d& Graph, const TArray<FIndex2i>& SkipEdges, TArray<TArray<FIndex2i>>& Boundaries, int GID)
	{ 
		return FindBoundaries(Graph, SkipEdges, Boundaries, [AllowedGID = GID](int GID) { return AllowedGID == -1 || AllowedGID == GID; });
	}
	METAROADMESHBUILD_API TArray<FIndex2i> MergeBoundaries(const TArray<TArray<FIndex2i>>& Boundary);
	METAROADMESHBUILD_API TArray<FIndex2i> MergeBoundaries(const TArray<TArray<FIndex2i>>& Boundary, const TArray<TArray<FIndex2i>>& Holes);
	METAROADMESHBUILD_API bool IsSameBoundary(const TArray<FIndex2i>& BoundaryA, const TArray<FIndex2i>& BoundaryB);
	// Remove the probe boundaries from the target boundaries
	METAROADMESHBUILD_API void RemoveBoundaries(const TArray<TArray<FIndex2i>>& ProbeBoundaries, TArray<TArray<FIndex2i>>& TargetBoundaries);
	METAROADMESHBUILD_API TArray<FIndex2i> ReverseBoundary(const TArray<FIndex2i>& Boundary);

	METAROADMESHBUILD_API void RemoveTriangles(const TArray<FIndex3i>& Probes, TArray<FIndex3i>& Targets);

	inline bool IsTriangleValid(const FIndex3i& T)
	{
		return T.A != IndexConstants::InvalidID && T.B != IndexConstants::InvalidID && T.C != IndexConstants::InvalidID;
	}

	inline double AngleBetweenNormals(const FVector& V1, const FVector& V2)
	{
		double s = FVector::CrossProduct(V1, V2).Size();
		double c = FVector::DotProduct(V1, V2);
		return FMath::Atan2(s, c);
	}


	struct METAROADMESHBUILD_API FMaterialSlotMap
	{
		int MaterialIndex = 0;
		int CustomMaterialIndex = 0;

		struct FItem
		{
			int Index;
			TWeakObjectPtr<UMaterialInterface> Material;
		};

		TMap<FName, FItem> MaterialMap;

		// Return Material ID
		int AddMaterial(FName SlotName);

		int AddMaterial(UMaterialInterface* CustomMaterial);

		// Return Material ID
		int AddMaterial(FRoadZoneType ZoneType);

		// Return Material ID. An UNSET RoadZone is tolerated -- see the note on the definition -- and reported
		// once per map rather than per triangle, which is how often this is called.
		int AddMaterial(const TInstancedStruct<FRoadZone>& RoadZone);

		TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>> GetSlots();

	private:
		/** Whether an unset RoadZone has already been reported by this map. AddMaterial runs per TRIANGLE. */
		bool bReportedUnsetZone = false;
	};

} // OpUtils

