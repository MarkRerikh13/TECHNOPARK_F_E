/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/ProceduralPolygon.h"
#include "MetaRoadMeshBuild/ArrangementMatch.h"
#include "MetaRoadModule.h"
#include "MetaRoadSettings.h"
#include "Attributes/RoadLaneAttributePolygonCustomization.h"
#include "Attributes/RoadLaneAttributeSidewalkHeight.h"
#if METAROAD_PRO
#include "Attributes/RoadLaneAttributePolygon.h"
#endif
#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "MetaRoadMeshBuild/Utils/CurveUtils.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Algo/MaxElement.h"
#include "Algo/MinElement.h"
#include "Misc/Optional.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h"
#include "MetaRoadMeshBuild/PolylineRecovery.h" // FindPolyline (the phase-1 PID-chain recovery)

#define LOCTEXT_NAMESPACE "FProceduralPolygon"

using namespace MetaRoad;
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h"

void FProceduralPolygon::GetDistinctRoadZones(TArray<const TInstancedStruct<FRoadZone>*>& Out) const
{
	Out.Reset();
	Out.Add(&GetRoadZone());
}

FTriInfo FProceduralPolygon::FindTri(int TID) const
{
	auto& T = Owner.Triangles[TID];
	auto* InfoA = Owner.Vertices3d[T.A].Infos.Find(this);
	auto* InfoB = Owner.Vertices3d[T.B].Infos.Find(this);
	auto* InfoC = Owner.Vertices3d[T.C].Infos.Find(this);
	return { InfoA , InfoB, InfoC };
}

bool FProceduralPolygon::SetPlanarDensityUVLayers(FDynamicMesh3& Mesh, int TID, const FRoadTextureTransform& Tex) const
{
	// >= 2, while layer 2 is written below: GetUVLayer(2) returns null on a 2-layer mesh and the write is
	// guarded, so this is a live off-by-one that has never fired. Kept as-is rather than tightened to >= 3,
	// which would start rejecting meshes the ops legitimately build with two layers (decals).
	check(Mesh.Attributes()->NumUVLayers() >= 2);

	// Centred on the SHAPE, via Poly2d rather than any cached component bounds. It used to be
	// GetRoadSpline().Bounds -- the cloned component's cached RENDER bounds, copied in CloneFrom without
	// UpdateBounds() and including Z, so a stale or 3D-inflated box could shift the mapping.
	const FDensityUVFrame UV(Tex,
	                         ResolveUVDensity(GetRoadZone(), Owner.Params.DefaultUVDensity),
	                         FAxisAlignedBox2d(Poly2d.GetVertices()).Center());

	const FTriInfo TriInfo = FindTri(TID);
	if (!ensure(TriInfo.IsValid()))
	{
		return false;
	}

	WritePlanarDensityUVLayers(Mesh, TID, UV, TriInfo.A->Pos.Location, TriInfo.B->Pos.Location, TriInfo.C->Pos.Location);

	return true;
}

void FProceduralPolygon::BuildClosedRingBoundary(FRoadVertexTable& Vertices)
{
	for (int i = 0; i < LineVertices.Num(); ++i)
	{
		AddVertexInfo(Vertices, LineVertices[i], /*bLoopSeam*/ false);
	}

	for (int i = 0; i < LineVertices.Num() - 1; ++i)
	{
		Boundary.Add({ LineVertices[i], LineVertices[i + 1] });
	}

	TArray<FVector2d> Vertex2d;
	{
		const auto& FirstInfo = Vertices[Boundary[0].A].Infos[this];
		Vertex2d.Add(FVector2D{ FirstInfo.Pos.Location });
	}
	for (const auto& It : Boundary)
	{
		const auto& Info = Vertices[It.B].Infos[this];
		Vertex2d.Add(FVector2D{ Info.Pos.Location });
	}
	Poly2d = UE::Geometry::FPolygon2d(Vertex2d);

	if (!Poly2d.IsClockwise())
	{
		Algo::Reverse(LineVertices);
		Algo::Reverse(Vertex2d);
		Poly2d = UE::Geometry::FPolygon2d(Vertex2d);
		Algo::Reverse(Boundary);
		for (auto& It : Boundary)
		{
			It = FIndex2i{ It.B, It.A };
		}
	}
}

bool FProceduralPolygon::BuildClosedRingHole(FRoadVertexTable& Vertices, const FLineInfo& HoleLineInfo)
{
	TArray<int> HoleVertices;
	if (!FindPolyline(Owner.GetGraph(), HoleLineInfo, HoleVertices) || HoleVertices.Num() < 4)
	{
		// < 4 == fewer than 3 distinct vertices once the loop's repeated end is counted.
		return false;
	}

	for (int VID : HoleVertices)
	{
		AddVertexInfo(Vertices, VID, /*bLoopSeam*/ false);
	}

	TArray<FIndex2i> Chain;
	Chain.Reserve(HoleVertices.Num() - 1);
	for (int i = 0; i + 1 < HoleVertices.Num(); ++i)
	{
		Chain.Add({ HoleVertices[i], HoleVertices[i + 1] });
	}

	// Force CW, exactly as BuildClosedRingBoundary does for the outer ring and as the closed-loop lane's MakePoly
	// does for its own Holes[0]. MergeBoundaries reverses hole chains, so a CW hole becomes CCW there and its
	// winding cancels the CW outer inside it.
	TArray<FVector2d> Vertex2d;
	Vertex2d.Reserve(Chain.Num() + 1);
	Vertex2d.Add(FVector2D{ Vertices[Chain[0].A].Infos[this].Pos.Location });
	for (const FIndex2i& Edge : Chain)
	{
		Vertex2d.Add(FVector2D{ Vertices[Edge.B].Infos[this].Pos.Location });
	}
	if (!UE::Geometry::FPolygon2d(Vertex2d).IsClockwise())
	{
		Algo::Reverse(Chain);
		for (FIndex2i& Edge : Chain)
		{
			Edge = FIndex2i{ Edge.B, Edge.A };
		}
	}

	Holes.Add(MoveTemp(Chain));
	return true;
}

void FProceduralPolygon::BuildHolePolygons(TArray<UE::Geometry::FPolygon2d>& Out) const
{
	Out.Reset();
	for (const TArray<FIndex2i>& Hole : Holes)
	{
		if (Hole.Num() < 3)
		{
			continue;
		}
		TArray<FVector2d> Vertex2d;
		Vertex2d.Reserve(Hole.Num() + 1);
		Vertex2d.Add(Owner.GetGraph().GetVertex(Hole[0].A));
		for (const FIndex2i& Edge : Hole)
		{
			Vertex2d.Add(Owner.GetGraph().GetVertex(Edge.B));
		}
		Out.Add(UE::Geometry::FPolygon2d(Vertex2d));
	}
}

void FProceduralPolygon::AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam) const
{
	check(Owner.GetGraph().IsVertex(VID));

	if (auto* FoundVertex = Vertices[VID].Infos.Find(this))
	{
		FoundVertex->bLoopSeam = FoundVertex->bLoopSeam || bLoopSeam;
		return;
	}

	const FVector2d V2d = Owner.GetGraph().GetVertex(VID);

	auto& VertexInfo = Vertices[VID].Infos.Add(this);
	VertexInfo.Poly = this;
	VertexInfo.VID = VID;
	VertexInfo.bLoopSeam = bLoopSeam;
	VertexInfo.Alpha0 = 0.0;
	VertexInfo.Alpha1 = 0.0;
	VertexInfo.HeightOffset = 0;

	FillVertexInfo(VertexInfo, VID, V2d); // subtype lift: Pos Z/Quat/ROffset/SOffset (+ optional HeightOffset override)

	// XY is always the exact graph vertex (the hug contract) -- set last so FillVertexInfo can't perturb it.
	VertexInfo.Pos.Location.X = V2d.X;
	VertexInfo.Pos.Location.Y = V2d.Y;
}
// ---------------------------------------------------------------------------------------------------------------------------------

const URoadSplineEditorComponent& FProceduralPolygon_RoadBase::GetRoadSpline() const
{
	return *Owner.Inputs.Splines[SplineIndex];
}

URoadSplineEditorComponent& FProceduralPolygon_RoadBase::GetRoadSpline()
{
	return *Owner.Inputs.Splines[SplineIndex];
}

const UE::Geometry::FAxisAlignedBox2d& FProceduralPolygon_RoadBase::GetSplineBounds() const
{
	return Owner.Inputs.Splines[SplineIndex]->GetSplineBounds();
}

UE::Geometry::FAxisAlignedBox2d& FProceduralPolygon_RoadBase::GetSplineBounds()
{
	return Owner.Inputs.Splines[SplineIndex]->GetSplineBounds();
}

double FProceduralPolygon_RoadBase::GetMaterialPriority() const
{
	return ComputeZoneProfilePriority(GetRoadZone()) + double(GetRoadSpline().MaterialPriority) / 1000.0 + double(Owner.Inputs.Splines.Num() - GetObjectIndex() - 1) / 1000000.0;
}




#undef LOCTEXT_NAMESPACE
