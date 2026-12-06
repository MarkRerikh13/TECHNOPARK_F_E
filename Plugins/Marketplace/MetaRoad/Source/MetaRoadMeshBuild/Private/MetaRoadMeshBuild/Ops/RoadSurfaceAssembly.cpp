/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSurfaceAssembly.h"

#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"

using namespace UE::Geometry;

namespace
{

/** The one loop, with the displacement as a parameter. Both public overloads are this. */
void AppendBaseVerticesImpl(FDynamicMesh3& Mesh, const MetaRoad::FRoadTriangulationData& Data,
                            const FTransformSRT3d& ResultTransform,
                            const TFunction<double(int32)>& OffsetAlongNormal)
{
	// Graph.VertexCount(), not Vertices3d.Num(): they are equal by the hug contract, but the graph is the thing
	// whose vertices are being copied, so read the count from it and let a mismatch surface as the check below
	// rather than as a silently short loop.
	const MetaRoad::FDynamicGraph2d& Graph = Data.GetGraph();

	for (int32 VID = 0; VID < Graph.VertexCount(); ++VID)
	{
		const MetaRoad::FArrangementVertex3d& Vertex3d = Data.Vertices3d[VID];

		FVector Position = Vertex3d.Vertex;
		if (OffsetAlongNormal)
		{
			Position += Vertex3d.Normal * OffsetAlongNormal(VID);
		}

		const int32 NewVID = Mesh.AppendVertex(ResultTransform.InverseTransformPosition(Position));

		// THE hug contract, asserted in one place instead of four: a layer mesh's vertex ids must equal the
		// arrangement's, because every claimed triangle is inserted by raw FIndex3i with no remapping. It holds
		// only because Mesh starts empty and the graph is compact (MakeDelaunay2 checks that separately).
		check(NewVID == VID);
	}
}

} // namespace

void MetaRoad::SurfaceAssembly::AppendBaseVertices(FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
                                                   const FTransformSRT3d& ResultTransform)
{
	AppendBaseVerticesImpl(Mesh, Data, ResultTransform, nullptr);
}

void MetaRoad::SurfaceAssembly::AppendBaseVertices(FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
                                                   const FTransformSRT3d& ResultTransform,
                                                   FVertexOffsetFn OffsetAlongNormal)
{
	AppendBaseVerticesImpl(Mesh, Data, ResultTransform,
		[&OffsetAlongNormal](int32 VID) { return OffsetAlongNormal(VID); });
}

bool MetaRoad::SurfaceAssembly::InsertClaimedTriangle(FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
                                                      const FProceduralPolygon& Region, int32 TID,
                                                      OpUtils::FMaterialSlotMap& Slots)
{
	// FIRST WRITER WINS. The polygons arrive sorted by descending material priority and several may legitimately
	// claim one triangle (overlapping zones), so the first to reach it paints it. This is the whole overlap
	// resolution -- it is not a de-duplication guard and must not be "tidied" into one.
	if (Mesh.IsTriangle(TID) && OpUtils::IsTriangleValid(Mesh.GetTriangleRef(TID)))
	{
		return false;
	}

	const EMeshResult Res = Mesh.InsertTriangle(TID, Data.Triangles[TID]);
	check(Res == EMeshResult::Ok);

	// The zone AT THIS TRIANGLE, not the polygon's own: a lane carrying the RoadZone attribute changes zone
	// along its length, and the material has to follow.
	Mesh.Attributes()->GetMaterialID()->SetValue(TID, Slots.AddMaterial(Region.GetRoadZoneForTri(TID)));

	Region.SetUVLayers(Mesh, TID);
	return true;
}
