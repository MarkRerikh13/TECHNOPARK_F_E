/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/Utils/OpUtils.h"
#include "Curve/CurveUtil.h"
#include "MetaRoadModule.h"
#include "Materials/MaterialInterface.h"

using namespace MetaRoad;
using namespace UE::Geometry;

TArray<FIndex2i> OpUtils::MergeBoundaries(const TArray<TArray<FIndex2i>>& Boundary)
{
	TArray<FIndex2i> Ret;
	for (auto& It : Boundary) Ret.Append(It);
	return Ret;
}

TArray<FIndex2i> OpUtils::MergeBoundaries(const TArray<TArray<FIndex2i>>& Boundary, const TArray<TArray<FIndex2i>>& Holes)
{
	TArray<FIndex2i> Edges = MergeBoundaries(Boundary);
	Edges.Append(ReverseBoundary(MergeBoundaries(Holes)));
	return Edges;
}

bool OpUtils::IsSameBoundary(const TArray<FIndex2i>& BoundaryA, const TArray<FIndex2i>& BoundaryB)
{
	if (BoundaryA.Num() == 0 && BoundaryB.Num() == 0)
	{
		return true;
	}

	if (BoundaryA.Num() != BoundaryB.Num())
	{
		return false;
	}

	const int Num = BoundaryA.Num();

	int FirstIndB = INDEX_NONE;
	for (int i = 0; i < Num; ++i)
	{
		if (BoundaryB[i] == BoundaryA[0])
		{
			FirstIndB = i;
			break;
		}
	}

	if (FirstIndB == INDEX_NONE)
	{
		return false;
	}

	for (int i = 0; i < Num; ++i)
	{
		if (BoundaryA[i] != BoundaryB[(i + FirstIndB) % Num])
		{
			return false;
		}
	}

	return true;
}

void OpUtils::RemoveBoundaries(const TArray<TArray<FIndex2i>>& Probes, TArray<TArray<FIndex2i>>& Targets)
{
	for (auto& Probe : Probes)
	{
		for (auto It = Targets.CreateIterator(); It; ++It)
		{
			if (IsSameBoundary(Probe, *It))
			{
				It.RemoveCurrent();
			}
		}
	}
}

TArray<FIndex2i> OpUtils::ReverseBoundary(const TArray<FIndex2i>& Boundary)
{
	TArray<FIndex2i> Edges;
	for (int i = Boundary.Num() - 1; i >= 0; --i)
	{
		Edges.Add({ Boundary[i].B, Boundary[i].A });
	}
	return Edges;
}

void OpUtils::RemoveTriangles(const TArray<FIndex3i>& Probes, TArray<FIndex3i>& Targets)
{
	for (auto& Probe : Probes)
	{
		for (auto It = Targets.CreateIterator(); It; ++It)
		{
			if (It->Contains(Probe.A) && It->Contains(Probe.B) && It->Contains(Probe.C))
			{
				It.RemoveCurrent();
			}
		}
	}
}

static bool IsExist(const TArray<FIndex2i>& Edges, FIndex2i Edge)
{
	for (auto& It : Edges)
	{
		if ((It.A == Edge.A && It.B == Edge.B) || (It.A == Edge.B && It.B == Edge.A))
		{
			return true;
		}
	}
	return false;
}

static bool VertexHasGID(const MetaRoad::FDynamicGraph2d& Graph, int VID, const TArray<FIndex2i>& SkipEdges, const OpUtils::TGIDFilter& GIDFilter)
{
	if (!Graph.IsVertex(VID))
	{
		return false;
	}

	for (int EID : Graph.VtxEdgesItr(VID))
	{
		auto Edge = Graph.GetEdgeCopy(EID);

		if (GIDFilter(Edge.Group) && !IsExist(SkipEdges, { Edge.A, Edge.B }))
		{
			return true;
		}
	}

	return false;
}

static void RemoveVertex(MetaRoad::FDynamicGraph2d& Graph, int VID)
{
	if (Graph.IsVertex(VID))
	{
		for (int EID : Graph.VtxEdgesItr(VID))
		{
			if (Graph.IsEdge(EID))
			{
				Graph.RemoveEdge(EID, true);
			}
		}
	}
}

template <typename T>
double AngleBetweenTwoNormals2D(const T& BaseVectorNormal, const T& RelativeVectorNorma)
{
	return FMath::UnwindRadians(std::atan2(RelativeVectorNorma.Y, RelativeVectorNorma.X) - std::atan2(BaseVectorNormal.Y, BaseVectorNormal.X));
}

bool OpUtils::FindBoundary(const MetaRoad::FDynamicGraph2d& Graph, const TArray<FIndex2i>& SkipEdges, TArray<FIndex2i>& Boundary, const TGIDFilter& GIDFilter)
{
	Boundary.Empty();

	if (Graph.VertexCount() == 0)
	{
		return false;
	}

	FVector2d V = {}; // V will be always init in the first loop step 
	int VID = INDEX_NONE;
	FVector2d VDir = FVector2d(1, 0);

	// Find first vertex
	for (int CheckVID : Graph.VertexIndices())
	{
		if (VertexHasGID(Graph, CheckVID, SkipEdges, GIDFilter))
		{
			FVector2d CheckV = Graph.GetVertex(CheckVID);
			if (VID == INDEX_NONE || CheckV.Y < V.Y || (CheckV.Y == V.Y && CheckV.X < V.X))
			{
				V = CheckV;
				VID = CheckVID;
			}
		}
	}

	if (VID == INDEX_NONE)
	{
		return false;
	}

	bool bContoureFound = false;

	while (true)
	{
		struct FCandidat
		{
			FVector2d V{};
			int VID = -1;
			double Angle = 0;
			FVector2d Dir{};
		};

		FCandidat Candidate{};

		for (int NbrVID : Graph.VtxVerticesItr(VID))
		{
			if (VertexHasGID(Graph, NbrVID, SkipEdges, GIDFilter) && (Boundary.Num() == 0 || Boundary.Last().A != NbrVID))
			{
				FVector2d NbrV = Graph.GetVertex(NbrVID);
				FVector2d Dir = (NbrV - V).GetSafeNormal();
				double Ang = AngleBetweenTwoNormals2D(VDir, Dir);
				if (Ang < 0) Ang += PI * 2.0;
				if (Ang < Candidate.Angle || Candidate.VID < 0)
				{
					Candidate.V = NbrV;
					Candidate.Angle = Ang;
					Candidate.Dir = -Dir;
					Candidate.VID = NbrVID;
				}
			}
		}

		if (Candidate.VID >= 0)
		{
			Boundary.Add({ VID, Candidate.VID });

			V = Candidate.V;
			VID = Candidate.VID;
			VDir = Candidate.Dir;


			bool bLoopDetected = false;
			for (int i = 0; i < Boundary.Num() - 1; ++i)
			{
				auto& It = Boundary[i];
				if (It.Contains(VID))
				{
					bLoopDetected = true;
				}
			}

			if (bLoopDetected)
			{
				if (Boundary[0].A == VID)
				{
					bContoureFound = true;
					break;
				}
				else
				{
					bContoureFound = false;
					break;
				}
			}
		}
		else
		{
			bContoureFound = false;
			break;
		}
	}

	return bContoureFound;
}

int OpUtils::FindBoundaries(const MetaRoad::FDynamicGraph2d& Graph, const TArray<FIndex2i>& SkipEdges, TArray<TArray<FIndex2i>>& Boundaries, TGIDFilter GIDFilter)
{
	Boundaries.Empty();

	auto GrapCopy = Graph;

	int FoundBoundariesNum = 0;
	TArray<FIndex2i> Contour;
	while (true)
	{
		const bool BoundaryFound = FindBoundary(GrapCopy, SkipEdges, Contour, GIDFilter);

		if (BoundaryFound)
		{
			check(Contour.Num() > 2);
		}


		// No contour left: every boundary has been peeled off, so the count is final. BREAK rather than
		// return -- returning from here made the trailing `return FoundBoundariesNum` unreachable (this
		// `while (true)` has no other exit), which clang errors on under -Wunreachable-code-return while
		// MSVC says nothing: green on Windows, red on Linux/UE 5.8 only.
		if (Contour.Num() == 0)
		{
			break;
		}


		// Remove all vertex inside boundary
		if (BoundaryFound)
		{
			TArray<FVector2d> Poly;
			Poly.Add(GrapCopy.GetVertex(Contour[0].A));
			for (auto& Ind : Contour)
			{
				Poly.Add(GrapCopy.GetVertex(Ind.B));
			}
			Poly.RemoveAt(Poly.Num() - 1);

			// Bounds of the contour, so a vertex nowhere near it costs four comparisons instead of a crossing
			// test against every one of its edges.
			FVector2d PolyMin(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
			FVector2d PolyMax(-TNumericLimits<double>::Max(), -TNumericLimits<double>::Max());
			for (const FVector2d& P : Poly)
			{
				PolyMin = FVector2d(FMath::Min(PolyMin.X, P.X), FMath::Min(PolyMin.Y, P.Y));
				PolyMax = FVector2d(FMath::Max(PolyMax.X, P.X), FMath::Max(PolyMax.Y, P.Y));
			}

			for (int VID = 0; VID < GrapCopy.MaxVertexID(); ++VID)
			{
				if (!GrapCopy.IsVertex(VID))
				{
					continue;
				}

				// An ISOLATED vertex is skipped outright, and that is exact rather than an approximation:
				// RemoveVertex only ever deletes a vertex's incident EDGES, so on a vertex with none it is
				// already a no-op -- the containment test below would decide nothing. It matters because
				// surface refinement fills the interior with isolated vertices, so after densification they
				// are the overwhelming majority of the graph, and each one used to pay a crossing test
				// against every edge of the contour.
				if (GrapCopy.GetVtxEdgeCount(VID) == 0)
				{
					continue;
				}

				const FVector2d V = GrapCopy.GetVertex(VID);
				if (V.X < PolyMin.X || V.X > PolyMax.X || V.Y < PolyMin.Y || V.Y > PolyMax.Y)
				{
					continue; // outside the contour's bounds, so certainly outside the contour
				}

				if (CurveUtil::Contains2<double, FVector2d>(Poly, V))
				{
					RemoveVertex(GrapCopy, VID);
				}
			}

			Boundaries.Add(Contour);
			++FoundBoundariesNum;
		}


		// Remove boundary 
		for (auto& Ind : Contour)
		{
			RemoveVertex(GrapCopy, Ind.A);
			RemoveVertex(GrapCopy, Ind.B);
		}



		Contour.Empty();
	}

	return FoundBoundariesNum;
}


namespace OpUtils
{
	int FMaterialSlotMap::AddMaterial(FName SlotName)
	{
		if (auto* FoundSlot = MaterialMap.Find(SlotName))
		{
			return FoundSlot->Index;
		}
		else
		{
			MaterialMap.Add(SlotName, { MaterialIndex, nullptr });
			return MaterialIndex++;
		}
	}

	int FMaterialSlotMap::AddMaterial(UMaterialInterface* CustomMaterial)
	{
		for (auto& [SlotName, Item] : MaterialMap)
		{
			if (Item.Material == CustomMaterial)
			{
				return Item.Index;
			}
		}
		MaterialMap.Add(FName(FString::Printf(TEXT("CustomSlot_%i"), CustomMaterialIndex++)), { MaterialIndex, CustomMaterial });
		return MaterialIndex++;
	}

	int FMaterialSlotMap::AddMaterial(FRoadZoneType ZoneType)
	{
		return AddMaterial(ZoneType.GetName());
	}

	/**
	 * Return Material ID.
	 *
	 * AN UNSET RoadZone IS A WRONG MATERIAL, NOT A CRASH. This used to be Get<FRoadZone>(), which asserts on an
	 * unset TInstancedStruct and took the whole editor down -- from a build, with an engine-level message that
	 * names StructUtils.h and nothing about roads. It is reachable without touching a single line of C++: the
	 * canvas initialises a new polygon's zone (SPolygonCanvas::AddPolygon), but a URoadPolygonProfile built
	 * from Python, or an IRoadFeatureInterface Blueprint returning FRoadPolygonData it filled in itself, has
	 * nothing to do that for it.
	 *
	 * The fallback is not invented: a default-constructed FRoadZoneType is exactly what the two GetPtr casts
	 * below already produce for a zone that is neither Driving nor Sidewalk, so an unset zone lands in the same
	 * slot as an unrecognised one. Both GetPtr calls are null-safe on an unset struct (GetStructPtr tests the
	 * memory AND the type), so the rest of this function needed no change at all.
	 */
	int FMaterialSlotMap::AddMaterial(const TInstancedStruct<FRoadZone>& RoadZone)
	{
		const FRoadZone* Lane = RoadZone.GetPtr<FRoadZone>();

		if (Lane == nullptr && !bReportedUnsetZone)
		{
			// ONCE. This runs per triangle, and a road is tens of thousands of them.
			bReportedUnsetZone = true;
			UE_LOG(LogMetaRoad, Warning,
				TEXT("MetaRoad build: a surface has no Road Zone set, so it is painted with the default material "
				     "slot. Set a Road Zone on it -- a polygon profile or a Blueprint fill built in code must "
				     "initialise one, which the editor's canvas does for you."));
		}

		if (Lane && Lane->bOverrideMaterial && Lane->OverrideMaterial)
		{
			return AddMaterial(Lane->OverrideMaterial);
		}

		FRoadZoneType ZoneType{};
		if (auto* AsLaneDriving = RoadZone.GetPtr<FRoadZoneDriving>())
		{
			ZoneType = AsLaneDriving->ZoneType;
		}
		else if (auto* AsLaneSidewalk = RoadZone.GetPtr<FRoadZoneSidewalk>())
		{
			ZoneType = AsLaneSidewalk->ZoneType;
		}

		return AddMaterial(ZoneType);
	}

	TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>> FMaterialSlotMap::GetSlots()
	{
		TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>> Ret;
		for (auto& [SlotName, Item] : MaterialMap)
		{
			Ret.Add({ SlotName, Item.Material });
		}
		return Ret;
	}
};