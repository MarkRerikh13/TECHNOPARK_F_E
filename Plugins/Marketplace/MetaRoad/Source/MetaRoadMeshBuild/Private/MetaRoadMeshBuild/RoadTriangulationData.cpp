/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

/**
 * The bodies of FRoadTriangulationData and FSpatialQuery — the module's central data type, implemented next to
 * the header that declares it rather than inside the base OPERATOR's .cpp.
 *
 * Ten methods and the destructor — seven on FRoadTriangulationData, three on FSpatialQuery. All of them spent
 * their life in Ops/RoadBaseOp.cpp, which is named for FRoadTriangulationOp and whose recorded job is the build
 * ORDER. A reader opening that file to find the order met a public data type's spatial index first. Nothing
 * here runs as a build stage: it is the indexing and querying every stage and every layer op then uses.
 *
 * WHAT IS NOT HERE, deliberately: FinalizeVertexGeometry. It is declared on the same struct but it IS a stage
 * (heights, cotan smoothing, normals, the seam frame), so it lives with the stages in
 * Ops/Base/RoadBuildStages.cpp. The split is by what the function DOES, not by which struct owns it.
 *
 * The two indices are one-shot caches built from Boundaries and Polygons after those are final; both accessors
 * degrade to a scan while the cache is empty, so a caller running mid-build gets the right answer rather than a
 * silent "false".
 */

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h" // FRoadSplineEditorComponentPool -- the destructor returns the clones

// Definitions are written unqualified, as they were in RoadBaseOp.cpp. This also carries UE::Geometry in
// transitively: ProceduralPolygon.h opens it INSIDE namespace MetaRoad, so FIndex2i and friends arrive with it.
using namespace MetaRoad;

void FRoadTriangulationData::AddDebugLines(const TArray<FIndex2i>& InBoundaries, const FColor& Color, float Thickness)
{
	FDebugLineBuffer::FBatch Batch;
	Batch.Color = Color;
	Batch.Thickness = Thickness;

	for (auto& Ind : InBoundaries)
	{
		Batch.Lines.Add({ Vertices3d[Ind.A].Vertex, Vertices3d[Ind.B].Vertex });
	}

	DebugDraw.Add(MoveTemp(Batch));
}

void FRoadTriangulationData::BuildBoundaryVertexIndex()
{
	bBoundaryVertex.Init(false, Vertices3d.Num());
	for (const TArray<FIndex2i>& Boundary : Boundaries)
	{
		for (const FIndex2i& Edge : Boundary)
		{
			if (bBoundaryVertex.IsValidIndex(Edge.A)) { bBoundaryVertex[Edge.A] = true; }
			if (bBoundaryVertex.IsValidIndex(Edge.B)) { bBoundaryVertex[Edge.B] = true; }
		}
	}
}

void FRoadTriangulationData::BuildClaimedTriangleIndex()
{
	bClaimedTriangle.Init(false, Triangles.Num());
	for (const TUniquePtr<FProceduralPolygon>& Poly : Polygons)
	{
		for (int32 TID : Poly->TrianglesIDs)
		{
			if (bClaimedTriangle.IsValidIndex(TID))
			{
				bClaimedTriangle[TID] = true;
			}
		}
	}
}

bool FRoadTriangulationData::IsTriangleClaimed(int TID) const
{
	return bClaimedTriangle.IsValidIndex(TID) && bClaimedTriangle[TID];
}

bool FRoadTriangulationData::IsBoundaryVertex(int VID) const
{
	// The index is built once, right after Boundaries is final. Before that -- and only then -- fall back to
	// the scan, so a caller that runs mid-build still gets the right answer instead of a silent "false".
	if (bBoundaryVertex.Num() > 0)
	{
		return bBoundaryVertex.IsValidIndex(VID) && bBoundaryVertex[VID];
	}

	for (auto& Boundary : Boundaries)
	{
		if (Boundary.FindByPredicate([VID](const FIndex2i& Index) { return Index.A == VID || Index.B == VID; }))
		{
			return true;
		}
	}
	return false;
}

void FSpatialQuery::Build(TConstArrayView<FArrangementVertex3d> Vertices3d, const TArray<FIndex3i>& Triangles)
{
	// Idempotent: clear any previous geometry so Build() can be called more than once on the same query
	// (the Snap to Ground pass re-finalizes the geometry on the game thread after overriding Z).
	Mesh3d.Clear();
	Mesh2d.Clear();
	for (const auto& Vertex3d : Vertices3d)
	{
		const FVector& Vertex = Vertex3d.Vertex;
		Mesh3d.AppendVertex(Vertex);
		Mesh2d.AppendVertex({ Vertex.X, Vertex.Y, 0.0 });
	}
	for (const FIndex3i& Triangle : Triangles)
	{
		Mesh3d.AppendTriangle(Triangle);
		Mesh2d.AppendTriangle(Triangle);
	}
	Tree3d.SetMesh(&Mesh3d, true);
	Tree2d.SetMesh(&Mesh2d, true);
}

bool FSpatialQuery::FindRayIntersection(const FVector2D& Point, double TopZ, FHitResult& HitOut) const
{
	const FVector Point3d{ Point.X, Point.Y, 0.0 };
	double NearestDistSqr;
	int32 NearTriID = Tree2d.FindNearestTriangle(Point3d, NearestDistSqr);
	if (NearTriID >= 0)
	{
		FTriangle3d Triangle;
		Mesh3d.GetTriVertices(NearTriID, Triangle.V[0], Triangle.V[1], Triangle.V[2]);

		HitOut.FaceIndex = NearTriID;
		HitOut.Normal = Triangle.Normal();
		HitOut.ImpactPoint = FMath::RayPlaneIntersection(FVector{ Point.X, Point.Y, TopZ }, FVector{ 0.0, 0.0, -1.0 }, FPlane{ Triangle.V[0], Triangle.V[1], Triangle.V[2] });
		return true;
	}

	return false;
}

bool FRoadTriangulationData::FindRayIntersection(const FVector2D& Point, FHitResult& HitOut) const
{
	return Spatial.FindRayIntersection(Point, Bounds.Max.Z, HitOut);
}

bool FSpatialQuery::IsInside(const FVector2D& Point, double TolSqCm) const
{
	const FVector Point3d{ Point.X, Point.Y, 0.0 };
	double NearestDistSqr = TNumericLimits<double>::Max();
	const int32 NearTriID = Tree2d.FindNearestTriangle(Point3d, NearestDistSqr);
	return NearTriID >= 0 && NearestDistSqr <= TolSqCm;
}

bool FRoadTriangulationData::IsInsideMesh(const FVector2D& Point, double TolCm) const
{
	return Spatial.IsInside(Point, TolCm * TolCm);
}

FRoadTriangulationData::~FRoadTriangulationData()
{
	FRoadSplineEditorComponentPool::Get().Release(MoveTemp(Inputs.Splines));
}
