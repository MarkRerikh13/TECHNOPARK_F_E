/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/Utils/OpUtils.h" // OpUtils::FMaterialSlotMap

namespace UE::Geometry { class FDynamicMesh3; }

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FProceduralPolygon;

/**
 * The two steps every surface layer performs identically, and nothing else.
 *
 * FDriveSurfaceOp, FSidewalksOp and FDecalsOp were three copies of the same preamble: copy the graph's vertices
 * into the mesh at their own VIDs, then insert each claimed triangle at its own TID under first-writer-wins,
 * with the material taken from the polygon's PER-TRIANGLE zone and the UVs written by the polygon itself.
 *
 * DELIBERATELY NOT A BASE CLASS WITH HOOKS. The layers differ on seven axes -- one mesh or one per polygon,
 * vertex displacement, UV layer count, vertex-colour rule, selection predicate, group-ID rule, and post-passes
 * -- so a template method would be all hooks and no body: every op would then have to be read together with a
 * base class and six overrides. Two free functions take the part that is genuinely identical and leave the
 * differences where they can be seen. (FDynamicMeshWithMaterialsOperator is the base-class experiment already
 * run here: after years it holds one array and no behaviour.)
 *
 * FDecalsOp uses only InsertClaimedTriangle and keeps its own vertex handling ON PURPOSE: it builds one submesh
 * per polygon, and copying the whole graph into each was a Theta(P*V) blow-up that has already been fixed once.
 */
namespace SurfaceAssembly
{
	/** Per-vertex displacement along the base mesh's normal -- the only axis on which these ops move a vertex. */
	using FVertexOffsetFn = TFunctionRef<double(int32 VID)>;

	/**
	 * Copy every graph vertex into Mesh AT ITS OWN VID, so mesh vertex ids and arrangement vertex ids stay the
	 * same number. That identity is what lets a claimed triangle be inserted by its FIndex3i without remapping,
	 * and it is asserted here -- once, instead of in each op.
	 */
	void AppendBaseVertices(UE::Geometry::FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
	                        const UE::Geometry::FTransformSRT3d& ResultTransform);

	/** As above, displacing each vertex along its normal by OffsetAlongNormal(VID) (the sidewalk lift). */
	void AppendBaseVertices(UE::Geometry::FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
	                        const UE::Geometry::FTransformSRT3d& ResultTransform,
	                        FVertexOffsetFn OffsetAlongNormal);

	/**
	 * Insert one claimed triangle at its own TID: skip if some earlier (higher-priority) polygon already took
	 * it, else insert, set the material slot from the region's zone AT THAT TRIANGLE, and let the region write
	 * its UV layers.
	 *
	 * @return true if THIS call inserted the triangle -- so the caller can do its own per-triangle work
	 *         (vertex colour, group id) only for triangles it actually owns.
	 */
	bool InsertClaimedTriangle(UE::Geometry::FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
	                           const FProceduralPolygon& Region, int32 TID,
	                           OpUtils::FMaterialSlotMap& Slots);
}

} // namespace MetaRoad
