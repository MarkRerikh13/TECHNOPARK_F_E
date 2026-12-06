/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadRegionUtils.h"
#include "Algo/Find.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h" // GeomUtils::DefSnapDistance
#include "MetaRoadMeshBuild/Utils/MeshUtils.h" // FindMeshSections
#include "MetaRoadMeshBuild/Polygon/RoadPolygonCommon.h" // FDensityUVFrame, ResolveUVDensity, WritePlanarDensityUVLayers
#include "MetaRoadMeshBuild/RoadJointWalk.h" // SeamStationTolerance -- ONE constant for gather, apply and this
#include "DynamicMesh/DynamicMesh3.h"

namespace
{
	using namespace MetaRoad;

	/** Every triangle no polygon claimed at all -- the gaps left inside a junction. */
	TArray<int> FindAllIslandTri(const FRoadTriangulationData& Data)
	{
		TArray<int> Ret;
		for (int TID = 0; TID < Data.Triangles.Num(); ++TID)
		{
			if (!Data.IsTriangleClaimed(TID))
			{
				Ret.Add(TID);
			}
		}
		return Ret;
	}

	/** Does any polygon covering this vertex carry (a subclass of) the given zone struct? */
	bool IsContain(const TMap<const FProceduralPolygon*, FRoadVertexInfo>& Infos, const UScriptStruct* RoadZone)
	{
		auto* Found = Algo::FindByPredicate(Infos, [RoadZone](const auto& It)
		{
			auto* ScriptStruct = It.Value.Poly->GetRoadZone().GetScriptStruct();
			return ScriptStruct && ScriptStruct->IsChildOf(RoadZone);
		});

		return Found != nullptr;
	}

	/** Undirected VID pair as one key. Two triangles are neighbours exactly when they share such a pair. */
	uint64 EdgeKey(int32 A, int32 B)
	{
		const uint32 Lo = (uint32)FMath::Min(A, B);
		const uint32 Hi = (uint32)FMath::Max(A, B);
		return ((uint64)Lo << 32) | (uint64)Hi;
	}

	/**
	 * Every hole of every SIMPLE fill, as 2D polygons.
	 *
	 * A triangle inside one of these is not an island: the author cut it out deliberately, and every one of its
	 * corners sits on that fill's hole ring and therefore carries that fill's zone -- so the seed rule below
	 * (">= 2 corners carry the target zone") matches on all three and paints the hole back in.
	 *
	 * SIMPLE fills only, deliberately. A closed-loop RoadLane also carries a Holes[0] -- its inner lane edge --
	 * whose interior IS the junction "eye" this whole pass exists to fill. Widening this is a different decision.
	 */
	TArray<UE::Geometry::FPolygon2d> GatherSimpleFillHoles(const FRoadTriangulationData& Data)
	{
		TArray<UE::Geometry::FPolygon2d> Out;
		TArray<UE::Geometry::FPolygon2d> Scratch;
		for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
		{
			if (!Poly || Poly->GetType() != ERoadPolygonType::Simple || Poly->Holes.IsEmpty())
			{
				continue;
			}
			Poly->BuildHolePolygons(Scratch);
			Out.Append(Scratch);
		}
		return Out;
	}
}

TArray<int> MetaRoad::RegionUtils::GetFilledIslandTriangles(const FRoadTriangulationData& Data, const UScriptStruct* RoadZone)
{
	const TArray<FIndex3i>& Triangles = Data.Triangles;

	TArray<int> IslandTriangles = FindAllIslandTri(Data);
	TArray<int> FilledTriangles;

	// Empty on every road without a holed fill, so IsCutOut() below costs one IsEmpty() there.
	const TArray<UE::Geometry::FPolygon2d> CutOut = GatherSimpleFillHoles(Data);
	auto IsCutOut = [&CutOut, &Triangles, &Data](int32 TID)
	{
		if (CutOut.IsEmpty())
		{
			return false;
		}
		// From the GRAPH, not Vertices3d: the hole polygons live in the arrangement's 2D domain, and the graph is
		// where that domain is authoritative regardless of what the height pass has done to Z.
		const FIndex3i& T = Triangles[TID];
		const FVector2d Centroid =
			(Data.GetGraph().GetVertex(T.A) + Data.GetGraph().GetVertex(T.B) + Data.GetGraph().GetVertex(T.C)) / 3.0;
		for (const UE::Geometry::FPolygon2d& Hole : CutOut)
		{
			if (Hole.Contains(Centroid))
			{
				return true;
			}
		}
		return false;
	};

	for (int& TID : IslandTriangles)
	{
		if (IsCutOut(TID))
		{
			// Not a candidate at all: drop it from the working set so the flood below cannot reach it either.
			TID = INDEX_NONE;
			continue;
		}

		const FIndex3i& T = Triangles[TID];
		int NumTargetEdge =
			(IsContain(Data.Vertices3d[T.A].Infos, RoadZone) ? 1 : 0) +
			(IsContain(Data.Vertices3d[T.B].Infos, RoadZone) ? 1 : 0) +
			(IsContain(Data.Vertices3d[T.C].Infos, RoadZone) ? 1 : 0);

		if (NumTargetEdge > 1)
		{
			FilledTriangles.Add(TID);
			TID = INDEX_NONE;
		}
	}

	// Grow the seeds across shared EDGES (two vertices, not just a corner). Every candidate and every seed is
	// an island triangle, so the adjacency only ever has to cover that set.
	//
	// The sweep-until-nothing-was-added shape is kept deliberately: a triangle joins on the same pass and in
	// the same order as it did when this scanned the whole FilledTriangles array, so the OUTPUT ORDER is
	// unchanged -- and FDriveSurfaceOp numbers its island mesh sections from that order. Only the "does it
	// touch anything filled?" question got cheaper: an edge lookup against a bitset instead of a linear scan
	// of every triangle accepted so far.
	TMap<uint64, TArray<int32>> EdgeToIsland;
	EdgeToIsland.Reserve(IslandTriangles.Num() * 3);
	TBitArray<> bFilled(false, Triangles.Num());

	auto AddIslandEdges = [&EdgeToIsland, &Triangles](int32 TID)
	{
		const FIndex3i& T = Triangles[TID];
		EdgeToIsland.FindOrAdd(EdgeKey(T.A, T.B)).Add(TID);
		EdgeToIsland.FindOrAdd(EdgeKey(T.B, T.C)).Add(TID);
		EdgeToIsland.FindOrAdd(EdgeKey(T.C, T.A)).Add(TID);
	};

	for (int TID : IslandTriangles)
	{
		if (TID != INDEX_NONE)
		{
			AddIslandEdges(TID);
		}
	}
	for (int TID : FilledTriangles)
	{
		AddIslandEdges(TID);
		bFilled[TID] = true;
	}

	auto TouchesFilled = [&EdgeToIsland, &bFilled, &Triangles](int32 TID)
	{
		const FIndex3i& T = Triangles[TID];
		const uint64 Keys[3] = { EdgeKey(T.A, T.B), EdgeKey(T.B, T.C), EdgeKey(T.C, T.A) };
		for (uint64 Key : Keys)
		{
			if (const TArray<int32>* Sharing = EdgeToIsland.Find(Key))
			{
				for (int32 Other : *Sharing)
				{
					if (Other != TID && bFilled[Other])
					{
						return true;
					}
				}
			}
		}
		return false;
	};

	bool bWasAdded;
	do
	{
		bWasAdded = false;
		for (int& TID : IslandTriangles)
		{
			if (TID != INDEX_NONE && TouchesFilled(TID))
			{
				bWasAdded = true;
				FilledTriangles.Add(TID);
				bFilled[TID] = true;
				TID = INDEX_NONE;
			}
		}
	} while (bWasAdded);

	return FilledTriangles;
}

TArray<int32> MetaRoad::RegionUtils::WriteIslandUVs(UE::Geometry::FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
                                                    const TArray<int>& IslandTIDs, const FRoadZoneType& ZoneType)
{
	TArray<int32> SectionOf;
	const int32 NumSections = MeshUtils::FindMeshSections(Mesh, IslandTIDs, SectionOf);
	if (NumSections <= 0)
	{
		return SectionOf;
	}

	TArray<UE::Geometry::FAxisAlignedBox2d> SectionBounds;
	SectionBounds.Init(UE::Geometry::FAxisAlignedBox2d::Empty(), NumSections);
	for (int32 i = 0; i < IslandTIDs.Num(); ++i)
	{
		const FIndex3i& T = Data.Triangles[IslandTIDs[i]];
		UE::Geometry::FAxisAlignedBox2d& Box = SectionBounds[SectionOf[i]];
		Box.Contain(FVector2d(Data.Vertices3d[T.A].Vertex));
		Box.Contain(FVector2d(Data.Vertices3d[T.B].Vertex));
		Box.Contain(FVector2d(Data.Vertices3d[T.C].Vertex));
	}

	const FRoadTextureTransform IslandTex{};
	const double Density = ResolveUVDensity(ZoneType, Data.Params.DefaultUVDensity);

	TArray<FDensityUVFrame> SectionFrames;
	SectionFrames.Reserve(NumSections);
	for (const UE::Geometry::FAxisAlignedBox2d& Box : SectionBounds)
	{
		SectionFrames.Emplace(IslandTex, Density, Box.Center());
	}

	for (int32 i = 0; i < IslandTIDs.Num(); ++i)
	{
		const int32 TID = IslandTIDs[i];
		const FIndex3i& T = Data.Triangles[TID];
		WritePlanarDensityUVLayers(Mesh, TID, SectionFrames[SectionOf[i]],
			Data.Vertices3d[T.A].Vertex,
			Data.Vertices3d[T.B].Vertex,
			Data.Vertices3d[T.C].Vertex);
	}

	return SectionOf;
}

bool MetaRoad::RegionUtils::IsLoopSeamCap(const FProceduralPolygon_RoadLane& Lane, bool bAtStart)
{
	// THE SPLINE'S OWN FLAG, not Lane.IsLoop(): give a closed road a second FRoadLaneSection and every lane in it
	// answers IsLoop() false, while the road is still a ring whose two ends are the same place. Read as a genuine
	// spline end that seam grew a band of patch vertex colour straight across the carriageway, and read as a
	// decal end it split a rut that does not end there. [D24]
	if (!Lane.GetRoadSpline().IsClosedLoop())
	{
		return false;
	}
	if (bAtStart)
	{
		return Lane.GetStartOffset() <= GeomUtils::DefSnapDistance;
	}
	const double SplineLength = Lane.GetRoadSpline().SplineCurves.GetSplineLength();
	return Lane.GetEndOffset() >= SplineLength - GeomUtils::DefSnapDistance;
}

TMap<uint64, MetaRoad::RegionUtils::FCapRef> MetaRoad::RegionUtils::GatherCapEdges(const FRoadTriangulationData& Data)
{
	TMap<uint64, FCapRef> CapEdges;

	for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
	{
		if (Poly->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const FProceduralPolygon_RoadLane& Lane = static_cast<const FProceduralPolygon_RoadLane&>(*Poly);
		const double SplineLength = Lane.GetRoadSpline().SplineCurves.GetSplineLength();

		auto AddCapChain = [&](const TArray<int>& Chain, bool bAtStart, bool bIsSplineEnd, bool bIsLoopSeam)
		{
			for (int32 i = 0; i + 1 < Chain.Num(); ++i)
			{
				FCapRef& Ref = CapEdges.FindOrAdd(MakeEdgeKey(Chain[i], Chain[i + 1]));
				Ref.SplineIndex = Lane.GetSplineIndex();
				Ref.bAtStart = bAtStart;
				Ref.bIsSplineEnd = Ref.bIsSplineEnd || bIsSplineEnd;
				// OR-combined like bIsSplineEnd: an edge shared by a loop seam and anything else is a seam.
				Ref.bIsLoopSeam = Ref.bIsLoopSeam || bIsLoopSeam;
			}
		};
		// Both chains: on a multi-section ring the last section's END cap sits at the same seam. Whether a chain is
		// the seam is IsLoopSeamCap's to say, and only its.
		const bool bAtSplineStart = Lane.GetStartOffset() <= GeomUtils::DefSnapDistance;
		const bool bAtSplineEnd = Lane.GetEndOffset() >= SplineLength - GeomUtils::DefSnapDistance;
		AddCapChain(Lane.BeginCapVertices, true, bAtSplineStart, IsLoopSeamCap(Lane, true));
		AddCapChain(Lane.EndCapVertices, false, bAtSplineEnd, IsLoopSeamCap(Lane, false));
	}

	return CapEdges;
}

bool MetaRoad::RegionUtils::IsLateralContourEdge(const TMap<uint64, FCapRef>& CapEdges, int32 A, int32 B,
                                                 bool bLaneCutsAreEdges)
{
	const FCapRef* Cap = CapEdges.Find(MakeEdgeKey(A, B));
	return (Cap == nullptr) || (!Cap->bIsSplineEnd && bLaneCutsAreEdges);
}

TSet<int32> MetaRoad::RegionUtils::GatherExemptCapPIDs(const FRoadTriangulationData& Data,
                                                        bool bLaneCutsAreEdges)
{
	TSet<int32> Exempt;

	for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
	{
		if (Poly->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const FProceduralPolygon_RoadLane& Lane = static_cast<const FProceduralPolygon_RoadLane&>(*Poly);
		const double SplineLength = Lane.GetRoadSpline().SplineCurves.GetSplineLength();

		// Mirrors IsLateralContourEdge exactly: NOT lateral == cap && (spline end || lane cuts are not edges).
		auto Consider = [&](int PID, bool bIsSplineEnd)
		{
			if (PID >= 0 && (bIsSplineEnd || !bLaneCutsAreEdges))
			{
				Exempt.Add(PID);
			}
		};
		Consider(Lane.GetBeginCapPID(), Lane.GetStartOffset() <= GeomUtils::DefSnapDistance);
		Consider(Lane.GetEndCapPID(), Lane.GetEndOffset() >= SplineLength - GeomUtils::DefSnapDistance);
	}

	return Exempt;
}

TMap<int32, double> MetaRoad::RegionUtils::GatherSeamCapPIDs(const FRoadTriangulationData& Data,
                                                             int32& OutMissedAtSplineEnd)
{
	OutMissedAtSplineEnd = 0;

	TMap<int32, double> ByPID;
	if (Data.Inputs.ExternalSeamDensities.IsEmpty())
	{
		return ByPID;
	}

	for (const FRoadExternalSeamDensity& Record : Data.Inputs.ExternalSeamDensities)
	{
		bool bFound = false;

		for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
		{
			if (Poly->GetType() != ERoadPolygonType::RoadLane)
			{
				continue;
			}
			const FProceduralPolygon_RoadLane& Lane = static_cast<const FProceduralPolygon_RoadLane&>(*Poly);
			if (Lane.GetSplineIndexOrNone() != Record.SplineIndex)
			{
				continue;
			}

			// EVERY lane of that spline whose cap sits at this station, not just the first: a joint is a row
			// across the whole road, and each lane contributes its own cap edge to it.
			auto Take = [&](int32 PID, double CapStation)
			{
				if (PID < 0 || FMath::Abs(CapStation - Record.SOffset) > SeamStationTolerance)
				{
					return;
				}
				// MIN on collision, for the same reason the agreement itself is a Min: two records reaching one
				// cap can only happen where two stations merged, and the finer of them is the safe answer.
				double& Existing = ByPID.FindOrAdd(PID, Record.SharedH);
				Existing = FMath::Min(Existing, Record.SharedH);
				bFound = true;
			};
			Take(Lane.GetBeginCapPID(), Lane.GetStartOffset());
			Take(Lane.GetEndCapPID(), Lane.GetEndOffset());
		}

		// Only a record that claims a spline END is anomalous when it finds nothing. A mid-spline joint gives
		// the receiving road no cap by construction, and warning about it would fire on every exit ramp.
		if (!bFound && Record.bAtSplineEnd)
		{
			++OutMissedAtSplineEnd;
		}
	}

	return ByPID;
}

bool MetaRoad::RegionUtils::IsExemptCapEdge(const FRoadTriangulationData& Data, const TSet<int32>& ExemptPIDs,
                                            int32 A, int32 B)
{
	if (ExemptPIDs.IsEmpty())
	{
		return false;
	}
	const int32 EID = Data.GetGraph().FindEdge(A, B);
	if (EID < 0)
	{
		return false; // a contour edge that is not a graph edge cannot be a cap we inserted
	}
	for (int32 PID : ExemptPIDs)
	{
		if (Data.GetGraph().HasPolylineID(EID, PID))
		{
			return true;
		}
	}
	return false;
}

// -----------------------------------------------------------------------------------------------------
// FSurfaceIdentity
// -----------------------------------------------------------------------------------------------------

namespace MetaRoad::RegionUtils
{

FSurfaceIdentity::FSurfaceIdentity(const FRoadTriangulationData& InData)
	: Data(InData)
{
	const int32 NumVerts = Data.Vertices3d.Num();
	VertexSplines.SetNum(NumVerts);
	bSeam.Init(false, NumVerts);

	for (int32 VID = 0; VID < NumVerts; ++VID)
	{
		auto& Splines = VertexSplines[VID];
		for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& Info : Data.Vertices3d[VID].Infos)
		{
			const int32 SplineIndex = Info.Key ? Info.Key->GetSplineIndexOrNone() : INDEX_NONE;
			if (SplineIndex != INDEX_NONE)
			{
				Splines.AddUnique(SplineIndex);
			}
		}
		if (Splines.Num() > 1)
		{
			bSeam[VID] = true;
			SeamVIDs.Add(VID);
		}
	}
}

bool FSurfaceIdentity::AreSameSurface(int32 VID_A, int32 VID_B) const
{
	if (!VertexSplines.IsValidIndex(VID_A) || !VertexSplines.IsValidIndex(VID_B))
	{
		return false;
	}

	for (int32 SplineIndex : VertexSplines[VID_A])
	{
		if (VertexSplines[VID_B].Contains(SplineIndex))
		{
			return true;
		}
	}

	// The polygon fallback carries the cases a spline index cannot: two vertices inside one feature fill name
	// no spline at all, and would otherwise read as two different surfaces and be ramped against each other.
	for (const TPair<const FProceduralPolygon*, FRoadVertexInfo>& Info : Data.Vertices3d[VID_A].Infos)
	{
		if (Data.Vertices3d[VID_B].Infos.Contains(Info.Key))
		{
			return true;
		}
	}

	return false;
}

}
