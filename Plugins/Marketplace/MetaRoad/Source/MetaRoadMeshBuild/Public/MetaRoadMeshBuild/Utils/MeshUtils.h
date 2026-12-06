/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "DynamicMesh/DynamicMesh3.h"

namespace MeshUtils
{
	// SCOPED, not global. A public header that opens UE::Geometry at global scope pushes ~900 names into every
	// consuming TU in every module that links this one, including a customer's — the defect class that already
	// cost a Fab Linux/clang validation round (MSVC is permissive about the collisions it causes). The four
	// engine forks under Public/Geometry keep their directives inside namespace MetaRoad for the same reason,
	// and say so at Arrangement2d.h. Everything below is inside this namespace, so nothing here needs it global.
	using namespace UE::Geometry;

	METAROADMESHBUILD_API void AppendMesh(FDynamicMesh3& Dst, FDynamicMesh3& Src);
	METAROADMESHBUILD_API void EnableDefaultAttributes(FDynamicMesh3& DynamicMesh, bool bNormals, bool bColors, bool bMaterialIDs, bool TriangleGroups, int NumUVs);
	METAROADMESHBUILD_API TArray<int32> GetGroupTries(const FDynamicMesh3& Mesh, int GroupID);
	METAROADMESHBUILD_API int FindMeshSections(const FDynamicMesh3& Mesh, const TArray<int32>& TargetTIDs, TArray<int32>& OutSections);
	METAROADMESHBUILD_API TSet<int> GetAllGroups(const FDynamicMesh3& Mesh);
	METAROADMESHBUILD_API double GetGroupArea(const FDynamicMesh3& Mesh, int GroupID);
	METAROADMESHBUILD_API TSet<int> GetGroupNeighbours(const FDynamicMesh3& Mesh, int GroupID, const TArray<int32>& TIDs);
	METAROADMESHBUILD_API int FindMinAreaGroupNeighbour(const FDynamicMesh3& Mesh, int GroupID, const TArray<int32>& TIDs);
	METAROADMESHBUILD_API void ChangeGroup(FDynamicMesh3& Mesh, int OldGroupId, int NewGroupID);
	METAROADMESHBUILD_API void MergeGroupByArea(FDynamicMesh3& Mesh, double MergeSectionsAreaThreshold);
	METAROADMESHBUILD_API int SplitMeshGroupsBySections(UE::Geometry::FDynamicMesh3& Mesh);

	/**
	 * The standard per-vertex normals recompute the layer ops end with: quick vertex normals -> init the normal
	 * overlay from them -> recompute the overlay. Shared verbatim by DriveSurface/Sidewalks/Decals/Curbs/Lofting.
	 *
	 * SeamNormals (FRoadTriangulationData::SeamNormals, keyed by VID) is re-applied AFTER all three steps, to
	 * both the per-vertex normal and every overlay element parented to that vertex. It has to be after: each
	 * step above derives normals from this mesh's own triangles, which is precisely what a scope seam must not
	 * do -- the neighbour's half of the surface is not in this mesh.
	 *
	 * ONLY pass it from an op whose mesh vertex ids ARE arrangement VIDs (the Pattern-A ops: drive surface,
	 * sidewalks). FDecalsOp appends its own vertices per submesh and is the one documented exception to that
	 * identity, so handing it this map would recolour arbitrary vertices.
	 */
	METAROADMESHBUILD_API void RecomputeNormals(FDynamicMesh3& Mesh, const TMap<int32, FVector3f>* SeamNormals = nullptr);



} // MeshUtils
