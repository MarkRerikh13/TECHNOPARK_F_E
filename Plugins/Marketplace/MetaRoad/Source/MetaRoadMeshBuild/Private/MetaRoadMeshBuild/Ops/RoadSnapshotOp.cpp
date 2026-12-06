/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadLayerOps.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "MetaRoadMeshBuild/RoadLanePolylineArrangement.h"
#include "MetaRoadModule.h"
#include "Algo/Reverse.h"
#include "Polygon2.h"                          // FPolygon2d — used by FindContainsPoly in BOTH builds, so NOT PRO-gated
#include "MeshRegionBoundaryLoops.h"           // outer contours AND holes; OpUtils::FindBoundaries deletes nested ones
#include "RoadRegionUtils.h"                   // GetFilledIslandTriangles — the junction "eyes" are paved, not holes
#include "RoadSurfaceLift.h"                   // MetaRoad::ResolveVertexLift — one spelling, three consumers
#include "Attributes/RoadLaneAttributeZone.h"     // BuildRoadLaneZoneSpans — the one owner of the span rule
#if METAROAD_PRO
#include "RoadLandscapeCapture.h"             // MetaRoad::CaptureLandscapeMesh (file deleted in Free)
#endif

#define LOCTEXT_NAMESPACE "FRoadSnapshotOp"

using namespace MetaRoad;

static TAutoConsoleVariable<int32> CVarSnapshotModelAudit(
	TEXT("meta.road.SnapshotModelAudit"),
	0,
	TEXT("Log a validation report for the POOLED snapshot data model: emitted region size, zone-claim "
	     "conflicts, lane chain completeness, and the byte cost of the current vs pooled layout. "
	     "Off by default; it answers design questions, not build questions."),
	ECVF_Default);

/**
 * Measures the assumptions the pooled snapshot model rests on, on a real build.
 *
 * Every line here is a claim that would otherwise be taken on faith, and this pipeline punishes that: the
 * model says lane edges can be stored as VID chains into one vertex pool, that a triangle's zone is
 * single-valued, and that float positions relative to a local origin are precise enough. If any of those is
 * false the model is wrong, and finding out during the refactor costs far more than finding out now.
 */
static void AuditSnapshotModel(const FRoadTriangulationData& Data, const TArray<int32>& RegionTIDs, const FName ScopeName)
{
	if (CVarSnapshotModelAudit.GetValueOnAnyThread() == 0)
	{
		return;
	}

	// ---- Region size, and the vertices it actually references ----------------------------------------
	TSet<int32> RegionVerts;
	for (int32 TID : RegionTIDs)
	{
		const FIndex3i Tri = Data.Triangles[TID];
		RegionVerts.Add(Tri.A);
		RegionVerts.Add(Tri.B);
		RegionVerts.Add(Tri.C);
	}

	// ---- Zone conflicts ------------------------------------------------------------------------------
	//
	// The pooled model stores ONE zone per triangle. That is only legal if no triangle is emitted by two
	// polygons of different zone — and polygons genuinely overlap at junctions, so this is a real question
	// rather than a formality.
	TMap<int32, FName> TriZone;
	int32 NumZoneConflicts = 0;
	for (const auto& Poly : Data.Polygons)
	{
		if (!Poly.IsValid())
		{
			continue;
		}
		const FRoadZone* Zone = Poly->GetRoadZone().GetPtr<FRoadZone>();
		const bool bEmits = Poly->GetRoadZone().GetScriptStruct() == FRoadZoneDriving::StaticStruct()
			|| Poly->GetRoadZone().GetScriptStruct() == FRoadZoneSidewalk::StaticStruct();
		if (!Zone || !bEmits)
		{
			continue;
		}
		for (int32 TID : Poly->TrianglesIDs)
		{
			const FName ZoneName = Poly->GetRoadZoneForTri(TID).GetPtr<FRoadZone>()
				? Poly->GetRoadZoneForTri(TID).GetPtr<FRoadZone>()->ZoneType.GetName()
				: Zone->ZoneType.GetName();
			if (const FName* Existing = TriZone.Find(TID))
			{
				NumZoneConflicts += (*Existing != ZoneName) ? 1 : 0;
			}
			else
			{
				TriZone.Add(TID, ZoneName);
			}
		}
	}

	// ---- Lane chains ---------------------------------------------------------------------------------
	//
	// The model replaces the resampled borders with the lane's OWN vertex chains. Two things must hold:
	// the chains exist, and every vertex on them carries that lane's Info (which is where its kerb lift
	// comes from — a chain vertex without one would have no height to store).
	int32 NumLanes = 0;
	int32 NumLanesWithEmptyChain = 0;
	int32 NumChainVerts = 0;
	int32 NumChainVertsWithoutOwnInfo = 0;
	int32 NumRingsThatClose = 0;

	for (const auto& Poly : Data.Polygons)
	{
		if (!Poly.IsValid() || Poly->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}
		const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly.Get());
		++NumLanes;

		const TArray<int>* Chains[] = {
			&Lane->InsideLineVertices, &Lane->OutsideLineVertices,
			&Lane->BeginCapVertices,   &Lane->EndCapVertices };

		bool bAnyEmpty = false;
		for (const TArray<int>* Chain : Chains)
		{
			bAnyEmpty |= Chain->IsEmpty();
			for (int32 VID : *Chain)
			{
				++NumChainVerts;
				if (Data.Vertices3d.IsValidIndex(VID))
				{
					NumChainVertsWithoutOwnInfo += Data.Vertices3d[VID].Infos.Contains(Poly.Get()) ? 0 : 1;
				}
			}
		}
		NumLanesWithEmptyChain += bAnyEmpty ? 1 : 0;

		// A ring assembled from inside + endcap + reversed outside + begincap must close, or the Polygon
		// output cannot be built from the chains and the model loses one of its promises.
		if (!bAnyEmpty
			&& Lane->InsideLineVertices.Last() == Lane->EndCapVertices[0]
			&& Lane->OutsideLineVertices.Last() == Lane->EndCapVertices.Last())
		{
			++NumRingsThatClose;
		}
	}

	// ---- Extent, for float precision -----------------------------------------------------------------
	FBox Bounds(ForceInit);
	for (int32 VID : RegionVerts)
	{
		Bounds += Data.Vertices3d[VID].Vertex;
	}

	// ---- Bytes ---------------------------------------------------------------------------------------
	const int64 PooledBytes = int64(RegionVerts.Num()) * 12      // FVector3f, relative to a local origin
		+ int64(RegionTIDs.Num()) * 12                            // FIntVector
		+ int64(RegionTIDs.Num())                                 // zone index
		+ int64(NumChainVerts) * 4;                               // chains as indices

	UE_LOG(LogMetaRoad, Log,
		TEXT("MetaRoad snapshot model audit [%s]: region %d tris / %d verts; zone conflicts %d; "
		     "lanes %d (empty chains %d, rings closing %d); chain verts %d (without own Info %d); "
		     "extent %.0f cm; pooled %.1f KB"),
		*ScopeName.ToString(), RegionTIDs.Num(), RegionVerts.Num(), NumZoneConflicts,
		NumLanes, NumLanesWithEmptyChain, NumRingsThatClose,
		NumChainVerts, NumChainVertsWithoutOwnInfo,
		Bounds.IsValid ? Bounds.GetSize().GetMax() : 0.0,
		PooledBytes / 1024.0);
}

/**
 * How far the built surface sits above the base mesh under XY, interpolated across the triangle the ray hit.
 *
 * The base mesh is street level EVERYWHERE — FSidewalksOp displaces its own layer along the vertex normal
 * instead of raising the shared surface — so without this a snapshot of a 15 cm kerb reads as street level
 * and anything placed from it is buried.
 *
 * The rule is FSidewalksOp's, not a second copy of it: the polygon's HeightOffset at the vertex times the
 * vertex's HeightScale (a ring host bakes its curb cut into HeightScale; the lane host bakes its own straight
 * into HeightOffset, so multiplying is right for both and double-counts neither).
 *
 * WHICH polygon is the whole subtlety, and taking the max over every Info at the vertex — which this did —
 * is wrong. A kerb is a DISCONTINUITY: the vertex row shared by a driving lane and the sidewalk beside it
 * carries 0 from one side and 15 cm from the other, and both are correct. Maxing lifts that row for
 * everybody, and the driving lane's own triangles then interpolate it inward, so its centre line comes back
 * as a linear ramp — measured at exactly 7.5 cm on a 350 cm lane, constant along the road, i.e. every prop
 * placed on the carriageway floating half a kerb above it. FSidewalksOp never does this: it displaces the
 * vertices of ITS OWN layer, which is precisely the per-polygon reading.
 *
 * So the SAMPLED polygon's own Info wins. The max survives only as the fallback for a corner that polygon
 * does not own — a triangle straddling into a neighbour, or a junction overlap — where it remains the best
 * available answer and still covers a vertex shared with a sidewalk spline.
 */
//~ The lift at ONE vertex as ONE polygon sees it — the whole rule above, at a single corner — now lives in
//~ Ops/RoadSurfaceLift.h. It moved out of this file when the ERoadSurfaceMode::Overlay stamp became a third
//~ consumer; the rationale, including why the SAMPLED polygon's own Info wins over a max, is there.
using MetaRoad::ResolveVertexLift;

static double ResolveSurfaceLift(const FRoadTriangulationData& Data, const FProceduralPolygon& Poly, int32 TID, const FVector2D& XY)
{
	if (!Data.Triangles.IsValidIndex(TID))
	{
		return 0.0;
	}

	const FIndex3i Tri = Data.Triangles[TID];

	FVector2D P[3];
	double     H[3];
	for (int32 k = 0; k < 3; ++k)
	{
		P[k] = FVector2D(Data.Vertices3d[Tri[k]].Vertex);
		H[k] = ResolveVertexLift(Data, Poly, Tri[k]);
	}

	// Barycentric in XY, because the sampling ray is vertical. A degenerate triangle in projection falls back
	// to the first corner rather than dividing by ~0.
	const double Denom = (P[1].Y - P[2].Y) * (P[0].X - P[2].X) + (P[2].X - P[1].X) * (P[0].Y - P[2].Y);
	if (FMath::IsNearlyZero(Denom))
	{
		return H[0];
	}

	const double W0 = ((P[1].Y - P[2].Y) * (XY.X - P[2].X) + (P[2].X - P[1].X) * (XY.Y - P[2].Y)) / Denom;
	const double W1 = ((P[2].Y - P[0].Y) * (XY.X - P[2].X) + (P[0].X - P[2].X) * (XY.Y - P[2].Y)) / Denom;
	const double W2 = 1.0 - W0 - W1;

	return W0 * H[0] + W1 * H[1] + W2 * H[2];
}

/**
 * Samples one lateral edge of a lane off the BUILT surface.
 *
 * OutLifts, when given, receives the per-point surface lift already added into each Location — see
 * ResolveSurfaceLift and FRoadSnapshotPoint::HeightOffset.
 */
static TArray<FRoadPosition> MakeSnapshotPolyline(const FProceduralPolygon_RoadLane& Poly, double Alpha, double MaxSquareDistanceFromSpline, double MinSegmentLength,
                                                  TArray<double>* OutLifts = nullptr)
{
	auto RoadPositionFunc = [&Poly, Alpha](double SOffset, ESplineCoordinateSpace::Type CoordinateSpace)
	{
		return Poly.GetRoadSpline().GetRoadPosition(Poly.GetSectionIndex(), Poly.GetLaneIndex(), Alpha, SOffset, CoordinateSpace);
	};

	double S0 = Poly.GetStartOffset();
	double S1 = Poly.GetEndOffset();

	TArray<FRoadPosition> Points;
	if (!Poly.GetRoadSpline().ConvertSplineToPolyline(RoadPositionFunc, ESplineCoordinateSpace::World, MaxSquareDistanceFromSpline, MinSegmentLength, S0, S1, {}, true, Points))
	{
		return {};
	}

	TArray<FRoadPosition> OutPoints;
	TArray<FVector> Normals;

	OutPoints.Reserve(Points.Num());
	Normals.Reserve(Points.Num());

	for (int PointIndex = 0; PointIndex < Points.Num(); ++PointIndex)
	{
		auto& Point = Points[PointIndex];

		FHitResult Hit;
		if (!Poly.Owner.FindRayIntersection(FVector2D(Point.Location), Hit))
		{
			return {};
		}

		// Lift along the surface NORMAL, matching how FSidewalksOp displaces the layer this is recovering.
		const double Lift = ResolveSurfaceLift(Poly.Owner, Poly, Hit.FaceIndex, FVector2D(Point.Location));

		FRoadPosition Pos = Point;
		Pos.Location = Hit.ImpactPoint + Lift * Hit.Normal;
		OutPoints.Add(Pos);
		Normals.Add(Hit.Normal);

		if (OutLifts)
		{
			OutLifts->Add(Lift);
		}
	}

	for (int Index = 0; Index < OutPoints.Num(); ++Index)
	{
		FVector ForwardVector;
		if (Index == 0)
		{
			auto& PtB = OutPoints[Index].Location;
			auto& PtC = OutPoints[Index + 1].Location;
			ForwardVector = (PtC - PtB).GetSafeNormal();

		}
		else if (Index == OutPoints.Num() - 1)
		{
			auto& PtA = OutPoints[Index - 1].Location;
			auto& PtB = OutPoints[Index].Location;
			ForwardVector = (PtB - PtA).GetSafeNormal();
		}
		else
		{
			auto& PtA = OutPoints[Index - 1].Location;
			auto& PtB = OutPoints[Index].Location;
			auto& PtC = OutPoints[Index + 1].Location;
			FVector ForwardVector0 = (PtB - PtA).GetSafeNormal();
			FVector ForwardVector1 = (PtC - PtB).GetSafeNormal();
			ForwardVector = (ForwardVector0 + ForwardVector1).GetSafeNormal();
		}

		OutPoints[Index].Quat = (FRotationMatrix::MakeFromXZ(ForwardVector, Normals[Index])).ToQuat();
	}

	const bool bIsReverse = ((Poly.GetLaneIndex() != MetaRoad::ZeroLaneIndex) ? !Poly.GetLane().IsForwardLane() : false);

	if (bIsReverse)
	{
		Algo::Reverse(OutPoints);

		// BOTH HALVES OF THE SAME POINT, or neither. OutLifts is a parallel array the caller reads by the
		// SAME index it reads OutPoints by (FRoadSnapshotPoint::HeightOffset beside Position), so reversing
		// one and not the other mirrors the lift along the lane: on a curb cut the ramp end reported "flat"
		// and the flat end reported a full kerb. Invisible on a constant lift, which is every lane the
		// fixtures build — the field is only wrong where it is interesting.
		// Pinned by MetaRoad.Levels.Attributes: skipping this makes the street level under the kerb vary by
		// 30 cm on a 15 cm kerb — the mirrored lift stops cancelling against the position and starts adding.
		if (OutLifts)
		{
			Algo::Reverse(*OutLifts);
		}
	}

	return OutPoints;
}

/**
 * Which OUTER contour holds most of this lane's points, or -1 when none of them holds any.
 *
 * The polygons are WORLD XY, so the scope-local points are materialised through the scope — the one way a
 * position leaves this model.
 *
 * -1 IS REACHABLE AND MUST BE. This used to seed the winner with slot 0 and its own vote count, so a lane
 * outside every contour — no votes anywhere — came back as "inside contour 0", and ZoneGraph admitted it.
 * `BoundaryIndex == -1` was then unreachable in practice while every consumer branched on it.
 */
int FindContainsPoly(const TArray<FPolygon2d>& Polygons, const FRoadSnapshotScope& Scope, const TArray<FRoadSnapshotPoint>& Points)
{
	if (Polygons.Num() == 0)
	{
		return -1;
	}

	TArray<int> Nums;
	Nums.SetNumZeroed(Polygons.Num());

	for (int i = 0; i < Polygons.Num(); ++i)
	{
		auto& Poly = Polygons[i];
		for (auto& Pt : Points)
		{
			if (Poly.Contains(FVector2D(Scope.ToWorld(Pt))))
			{
				++Nums[i];
			}
		}
	}

	int MaxInd = -1;
	int MaxVal = 0;
	for (int i = 0; i < Nums.Num(); ++i)
	{
		if (Nums[i] > MaxVal)
		{
			MaxVal = Nums[i];
			MaxInd = i;
		}
	}

	return MaxInd;
}

/** Signed area in XY. Positive = counter-clockwise, which is the convention for an OUTER contour. */
static double SignedArea2D(const TArray<FVector>& Ring)
{
	double Twice = 0.0;
	for (int32 i = 0, N = Ring.Num(); i < N; ++i)
	{
		const FVector& A = Ring[i];
		const FVector& B = Ring[(i + 1) % N];
		Twice += A.X * B.Y - B.X * A.Y;
	}
	return Twice * 0.5;
}

/**
 * Captures the WHOLE base triangulation into Result->BaseMesh, with a zone per RENDERED triangle.
 *
 * Vertices and triangles are copied WITHOUT compaction, so a TID indexes Triangles directly and a VID indexes
 * Vertices directly — the same 1:1 contract the build itself runs on, carried into the snapshot. Compacting
 * would save the isolated vertices (few: the refiner only adds ones it uses) and cost a remap table that every
 * future consumer would have to know about.
 *
 * The zone is resolved by the OPS' OWN ORDER — GatherSurfacePolygonsSorted, Driving then Sidewalk, with
 * first-writer-wins. A triangle is NOT single-valued here (measured at 95 and 108 triangles claimed by
 * polygons of different zones), so any other tie-break paints a different picture from the mesh.
 *
 * Triangles no op emits keep NotEmitted: those are the HOLES of the road, and they stay in the array because
 * the landscape fit wants the continuous footprint while the road surface wants the emitted subset.
 */
/**
 * The VERTEX POOL, captured unconditionally — it is the scope's ONE source of vertex coordinates.
 *
 * Separate from the surface because the two are wanted separately. The contours and the lane borders are index
 * chains into these vertices, and they are not opt-in: `Get Road Boundary`, the ZoneGraph export and
 * `FRoadProjector::DistanceToEdge` all read them, and nothing lets the last of those be switched OFF (it is
 * reachable from Blueprint on any road; its one flag, SetSeamsAreNotEdges, chooses which segments count as an
 * edge, never whether it answers). Gating the pool on the surface flags would leave those three reading
 * indices into an empty array — the exact silent failure the index model exists to remove.
 *
 * The TRIANGLES are the opt-in half, and they are the expensive half: measured at 180 KB of a 315 KB channel,
 * against ~97 KB for the pool. So a road that opts out of every consumer still pays for its own contours, and
 * that is the honest price of storing them once instead of twice.
 */
static void CaptureVertexPool(const FRoadTriangulationData& Data, FRoadSnapshotScope& Result)
{
	FRoadSnapshotBaseMesh& Mesh = Result.BaseMesh;

	const int32 NumVerts = Data.Vertices3d.Num();
	if (NumVerts == 0)
	{
		return;
	}

	Mesh.Vertices.Reserve(NumVerts);
	for (int32 VID = 0; VID < NumVerts; ++VID)
	{
		Mesh.Vertices.Add(Result.ToLocal(Data.Vertices3d[VID].Vertex));
	}
}

/** IslandZoneType is a PARAMETER rather than something derived here: the interior's identity is authored on
 *  the drive surface and this capture is one of its three readers, so it must arrive from the same place the
 *  renderer got it. Deriving it locally is what produced the drift this fixed. */
static void CaptureBaseMesh(const FRoadTriangulationData& Data, FRoadSnapshotScope& Result,
                            const FRoadZoneType& IslandZoneType)
{
	FRoadSnapshotBaseMesh& Mesh = Result.BaseMesh;

	const int32 NumTri = Data.Triangles.Num();
	const int32 NumVerts = Mesh.Vertices.Num();
	if (NumTri == 0 || NumVerts == 0)
	{
		return;
	}

	// Only when the ground-snap pass actually ran; the landscape fit is defined on it and tests its own size.
	if (Data.PreSnapZ.Num() == NumVerts)
	{
		Mesh.PreSnapZ.Reserve(NumVerts);
		for (int32 VID = 0; VID < NumVerts; ++VID)
		{
			Mesh.PreSnapZ.Add(static_cast<float>(Data.PreSnapZ[VID] - Result.Origin.Z));
		}
	}

	// FIndex3i -> the snapshot's own encoding, element for element: the snapshot is a RUNTIME type and must
	// not depend on a GeometryProcessing struct. Indices are copied verbatim, so a TID still indexes these
	// arrays directly and a VID still indexes Vertices.
	//
	// 16 BITS WHERE THEY FIT, which is everywhere measured (8 100 vertices on a junction against a 65 535
	// ceiling) and halves the largest array in the snapshot. The wide fallback is a GUARD, not a courtesy:
	// truncating an index does not drop a triangle, it aims it at the wrong vertex, and the result is holes
	// and folds with nothing logged.
	if (NumVerts > TNumericLimits<uint16>::Max())
	{
		Mesh.TrianglesWide.Reserve(NumTri);
		for (const UE::Geometry::FIndex3i& Tri : Data.Triangles)
		{
			Mesh.TrianglesWide.Emplace(Tri.A, Tri.B, Tri.C);
		}
	}
	else
	{
		Mesh.Triangles.Reserve(NumTri);
		for (const UE::Geometry::FIndex3i& Tri : Data.Triangles)
		{
			FRoadSnapshotTri16& Out = Mesh.Triangles.AddDefaulted_GetRef();
			Out.A = static_cast<uint16>(Tri.A);
			Out.B = static_cast<uint16>(Tri.B);
			Out.C = static_cast<uint16>(Tri.C);
		}
	}
	Mesh.TriangleZones.Init(FRoadSnapshotBaseMesh::NotEmitted, NumTri);

	// One slot per distinct zone TYPE. The sentinel costs the 256th slot, so the cap is 255 — ENSURED here
	// rather than truncated, because a truncation would silently repaint triangles with someone else's zone.
	TMap<FName, uint8> Slots;
	auto SlotFor = [&Mesh, &Slots](const FRoadZoneType& Type) -> uint8
	{
		const FName Name = Type.GetName();
		if (const uint8* Existing = Slots.Find(Name))
		{
			return *Existing;
		}
		if (Mesh.Zones.Num() >= FRoadSnapshotBaseMesh::NotEmitted)
		{
			return FRoadSnapshotBaseMesh::NotEmitted; // 255 distinct zones in one scope: not a real road
		}
		const uint8 Slot = static_cast<uint8>(Mesh.Zones.Num());
		Mesh.Zones.Add(Type);
		Slots.Add(Name, Slot);
		return Slot;
	};

	// The KERB LIFT channel, filled by the same pass and from the same polygon that wins the triangle — see
	// FRoadSnapshotBaseMesh::VertexLift / LiftedTriangleBits. Sized here so an unlifted scope still ends up
	// with a consistent (empty-or-whole) pair.
	Mesh.VertexLift.Init(0.0f, NumVerts);
	Mesh.LiftedTriangleBits.Init(0, FMath::DivideAndRoundUp(NumTri, 8));
	bool bAnyLiftAtAll = false;

	// THE OWNER channel, filled by that SAME pass — one loop, not a second one over the same polygons. Two
	// passes would be two answers to "who won this triangle" the moment either one's ordering changed, and the
	// whole value of this channel is that it records the decision the renderer actually made.
	Mesh.TriangleOwners.Init(FRoadSnapshotBaseMesh::NoOwner, NumTri);
	TMap<FRoadSnapshotOwner, uint16> OwnerSlots;
	auto OwnerSlotFor = [&Mesh, &OwnerSlots](const FProceduralPolygon* Poly) -> uint16
	{
		FRoadSnapshotOwner Owner;
		switch (Poly->GetType())
		{
		case ERoadPolygonType::RoadLane:
		{
			const auto* Lane = static_cast<const FProceduralPolygon_RoadLane*>(Poly);
			Owner.Kind = ERoadSnapshotOwnerKind::Lane;
			Owner.SplineIndex = static_cast<int16>(Lane->GetSplineIndexOrNone());
			Owner.SectionIndex = static_cast<int16>(Lane->GetSectionIndex());
			Owner.LaneIndex = static_cast<int8>(Lane->GetLaneIndex());
			break;
		}
		case ERoadPolygonType::SplineLoop:
			Owner.Kind = ERoadSnapshotOwnerKind::LoopedZone;
			Owner.SplineIndex = static_cast<int16>(Poly->GetSplineIndexOrNone());
			break;
		default:
			// Simple and FeatureLine both come from authored FEATURES, which are editor-only and carry no
			// index the snapshot could resolve. The KIND is still worth recording: "a crosswalk owns this"
			// answers a real question even when "which crosswalk" cannot be asked.
			Owner.Kind = ERoadSnapshotOwnerKind::Feature;
			break;
		}

		if (const uint16* Existing = OwnerSlots.Find(Owner))
		{
			return *Existing;
		}
		if (Mesh.Owners.Num() >= FRoadSnapshotBaseMesh::NoOwner)
		{
			return FRoadSnapshotBaseMesh::NoOwner; // 65 535 distinct claimants in one scope: not a real road
		}
		const uint16 Slot = static_cast<uint16>(Mesh.Owners.Num());
		Mesh.Owners.Add(Owner);
		OwnerSlots.Add(Owner, Slot);
		return Slot;
	};

	// FIRST WRITER WINS, in the ops' order — the same rule InsertClaimedTriangle applies.
	auto ClaimFrom = [&Mesh, &SlotFor, &OwnerSlotFor, &Data, &bAnyLiftAtAll](const TArray<const FProceduralPolygon*>& Polys)
	{
		for (const FProceduralPolygon* Poly : Polys)
		{
			for (const int32 TID : Poly->TrianglesIDs)
			{
				if (!Mesh.TriangleZones.IsValidIndex(TID) ||
					Mesh.TriangleZones[TID] != FRoadSnapshotBaseMesh::NotEmitted)
				{
					continue;
				}
				const FRoadZone* Zone = Poly->GetRoadZoneForTri(TID).GetPtr<FRoadZone>();
				Mesh.TriangleZones[TID] = Zone ? SlotFor(Zone->ZoneType) : FRoadSnapshotBaseMesh::NotEmitted;

				// The winner of THIS triangle, recorded beside the zone it just painted — same polygon, same
				// decision, one place.
				Mesh.TriangleOwners[TID] = OwnerSlotFor(Poly);

				// THE lift, from THIS polygon — the one whose material the triangle is about to wear. Reading
				// it per triangle rather than per vertex is what keeps a lane flat along a shared kerb row.
				//
				// Not gated on the zone SUBTYPE being a sidewalk: the lift is whatever the build resolved,
				// so a future lifted zone, or a sidewalk spline's fill, is carried without a second rule.
				const FIntVector Tri = Mesh.GetTriangle(TID);
				float Corner[3] = { 0.0f, 0.0f, 0.0f };
				bool bLifted = false;
				for (int32 k = 0; k < 3; ++k)
				{
					Corner[k] = static_cast<float>(ResolveVertexLift(Data, *Poly, Tri[k]));
					bLifted |= !FMath::IsNearlyZero(Corner[k]);
				}

				if (bLifted)
				{
					Mesh.LiftedTriangleBits[TID >> 3] |= static_cast<uint8>(1u << (TID & 7));
					bAnyLiftAtAll = true;
					for (int32 k = 0; k < 3; ++k)
					{
						// LAST LIFTED WRITER WINS at a vertex two lifted polygons share. They are both raised
						// and their values agree wherever the height is continuous, which is every case but
						// two sidewalks of DIFFERENT authored height meeting on one row — genuinely ambiguous,
						// and the mask cannot arbitrate it because neither side is the flat one.
						Mesh.VertexLift[Tri[k]] = Corner[k];
					}
				}
			}
		}
	};

	const TArray<const FProceduralPolygon*> DrivingPolys =
		RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>(Data);
	ClaimFrom(DrivingPolys);
	ClaimFrom(RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneSidewalk>(Data));

	// The junction "eyes": claimed by no polygon, yet paved — FDriveSurfaceOp inserts them explicitly, so
	// they are EMITTED and must not read as holes.
	//
	// THE AUTHORED TYPE, the same one FDriveSurfaceOp paints them with (Drive Surface > Island Zone Type,
	// Undirected by default). This used to take the zone of the highest-priority DRIVING polygon instead —
	// harmless only while that default WAS Driving, and wrong from the moment the interior got a type of its
	// own: the mesh said Undirected and the snapshot said Driving, so `Get Road Surface` filtered for
	// Undirected dropped every eye and Project To Road reported carriageway in the middle of a junction.
	// A guess is the wrong shape here regardless — the interior is not owned by any polygon to be asked.
	{
		// Gated on the islands, not on the driving polygons: an eye-less scope must not gain a Zones entry it
		// never uses, which is exactly what FDriveSurfaceOp's own `if (!FilledsIslandTri.IsEmpty())` says.
		const TArray<int> IslandTriangles =
			RegionUtils::GetFilledIslandTriangles(Data, FRoadZoneDriving::StaticStruct());
		if (IslandTriangles.Num() > 0)
		{
			const uint8 IslandSlot = SlotFor(IslandZoneType);

			// The eye gets an OWNER too, and a kind of its own. "No polygon claimed it" and "it is the
			// junction's interior" are different facts, and only the second means a vehicle can drive there —
			// so a consumer asking who owns the ground gets an answer here instead of a null it would have to
			// interpret.
			FRoadSnapshotOwner IslandOwner;
			IslandOwner.Kind = ERoadSnapshotOwnerKind::Island;
			const uint16 IslandOwnerSlot = (Mesh.Owners.Num() < FRoadSnapshotBaseMesh::NoOwner)
				? static_cast<uint16>(Mesh.Owners.Add(IslandOwner))
				: FRoadSnapshotBaseMesh::NoOwner;

			for (const int32 TID : IslandTriangles)
			{
				if (Mesh.TriangleZones.IsValidIndex(TID) &&
					Mesh.TriangleZones[TID] == FRoadSnapshotBaseMesh::NotEmitted)
				{
					Mesh.TriangleZones[TID] = IslandSlot;
					Mesh.TriangleOwners[TID] = IslandOwnerSlot;
				}
			}
		}
	}

	// A scope with no kerb anywhere carries no channel at all rather than two arrays of zeros — 34 KB on a
	// junction, and it keeps "empty means no lift" true for both the pre-channel snapshots and this one.
	if (!bAnyLiftAtAll)
	{
		Mesh.VertexLift.Empty();
		Mesh.LiftedTriangleBits.Empty();
	}

	Mesh.Residency = ERoadSurfaceResidency::Present;
	checkf(Mesh.IsConsistent(), TEXT("FRoadSnapshotBaseMesh parallel arrays diverged at capture"));
}

/**
 * Captures every contour of the generated surface — outer rings AND holes — into Result->Boundaries.
 *
 * `OpUtils::FindBoundaries`, which the rest of the build uses, cannot serve here: it DELETES everything
 * nested inside each contour it finds, by construction, and other consumers rely on that. So the same
 * approach `MetaRoad::EdgeProfile::Build` already takes is reused — UE::Geometry::FMeshRegionBoundaryLoops
 * over a flattened copy of the base mesh, which returns the outer loop and the hole loops alike.
 *
 * The region is CLAIMED triangles plus the island fill, and getting this wrong is what makes the whole
 * function silently useless. Taking every triangle of Data.Triangles looks right — it is "the surface" — but
 * that set was filled FROM Data.Boundaries, and those come from OpUtils::FindBoundaries, which deleted the
 * nested contours in the first place. The region would inherit the very loss this function exists to undo,
 * and no hole could ever be found. Restricting to claimed triangles alone is wrong in the other direction: a
 * junction "eye" is claimed by no polygon yet IS paved, by the island pass in FDriveSurfaceOp — so the same
 * pass (RegionUtils::GetFilledIslandTriangles) has to be folded in, or every eye reports as a hole.
 *
 * Falls back to the old outer-only path when the loop finder fails, which it can on a non-manifold mesh
 * (overlapping splines). Losing the holes is a degraded result; losing the contours entirely would break
 * the exclusion mask outright.
 */
static void CaptureBoundaries(const FRoadTriangulationData& Data, FRoadSnapshotScope& Result, FBox& ScopeBounds)
{
	using namespace UE::Geometry;

	// The ring arrives in WORLD space (it is walked off the base mesh) and is stored SCOPE-LOCAL, so this is
	// the one conversion point for contours. Bounds stay world — they are what a consumer culls against.
	// The ring arrives as VIDs plus the positions they resolve to; only the indices are stored. The positions
	// are still needed HERE, to decide the winding and to accumulate the bounds — neither of which an index
	// can answer on its own.
	auto AppendRing = [&Data, &Result, &ScopeBounds](TArray<int32>&& RingVIDs, TArray<FVector>&& Ring,
	                                                 bool bIsHole, int32 ParentIndex)
	{
		// Outer counter-clockwise, holes clockwise — stated once here so no consumer has to re-derive it.
		// Reversing the INDEX array reverses the ring exactly as reversing the positions did.
		const double Area = SignedArea2D(Ring);
		if ((bIsHole && Area > 0.0) || (!bIsHole && Area < 0.0))
		{
			Algo::Reverse(RingVIDs);
			Algo::Reverse(Ring);
		}

		FRoadSnapshotBoundary& Dst = Result.Boundaries.Add_GetRef({});
		Dst.VertexIDs = MoveTemp(RingVIDs);
		for (const FVector& V : Ring)
		{
			ScopeBounds += V;
		}
		Dst.bIsHole = bIsHole;
		Dst.ParentIndex = ParentIndex;
	};

	const int32 NumVerts = Data.Vertices3d.Num();
	const int32 NumTri = Data.Triangles.Num();

	FDynamicMesh3 Flat(false, false, false, false);
	bool bFlatOk = NumVerts > 0 && NumTri > 0;
	for (int32 VID = 0; bFlatOk && VID < NumVerts; ++VID)
	{
		const FVector& V = Data.Vertices3d[VID].Vertex;
		bFlatOk = (Flat.AppendVertex(FVector3d(V.X, V.Y, 0.0)) == VID);
	}

	TArray<int32> RegionTIDs;
	if (bFlatOk)
	{
		// The whole mesh goes in — the loop finder needs the neighbours to know where the region ENDS.
		TBitArray<> bInserted(false, NumTri);
		for (int32 TID = 0; TID < NumTri; ++TID)
		{
			// A non-manifold insert fails; the loop finder reports the resulting gap and we fall back.
			bInserted[TID] = (Flat.InsertTriangle(TID, Data.Triangles[TID]) == EMeshResult::Ok);
		}

		// THE REGION IS WHAT THE SURFACE OPS ACTUALLY EMIT — not "claimed by any polygon".
		//
		// That distinction is the whole feature. A polygon whose zone is neither FRoadZoneDriving nor
		// FRoadZoneSidewalk claims its triangles and is rendered by nothing, so those triangles are present
		// in the base mesh and ABSENT from the output: a hole that exists only at the end of the pipeline,
		// with no contour stored anywhere. A roundabout centre is exactly this — measured at 62 triangles on
		// a 64-station ring, i.e. 64-2, the triangulation of its inner circle.
		//
		// The predicates are the ops' own (RegionUtils, templated on the zone), never a copy: the driveable
		// region rule is required to live in one place, and a second copy here would drift from the surface
		// it is supposed to describe.
		TBitArray<> bInRegion(false, NumTri);
		auto AddPolygonClaims = [&bInRegion, &bInserted](const TArray<const FProceduralPolygon*>& Polys)
		{
			for (const FProceduralPolygon* Poly : Polys)
			{
				for (int32 TID : Poly->TrianglesIDs)
				{
					if (bInserted.IsValidIndex(TID) && bInserted[TID])
					{
						bInRegion[TID] = true;
					}
				}
			}
		};

		AddPolygonClaims(RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneDriving>(Data));
		AddPolygonClaims(RegionUtils::GatherSurfacePolygonsSorted<FRoadZoneSidewalk>(Data));

		// The junction "eyes": claimed by no polygon, yet paved — FDriveSurfaceOp inserts them explicitly.
		// Driving only, matching that op: a sidewalk enclosure is paved by nothing and stays a real hole.
		for (int32 TID : RegionUtils::GetFilledIslandTriangles(Data, FRoadZoneDriving::StaticStruct()))
		{
			if (bInserted.IsValidIndex(TID) && bInserted[TID])
			{
				bInRegion[TID] = true;
			}
		}

		RegionTIDs.Reserve(NumTri);
		for (int32 TID = 0; TID < NumTri; ++TID)
		{
			if (bInRegion[TID])
			{
				RegionTIDs.Add(TID);
			}
		}
	}

	// The region is now exactly what the pooled model would store, so this is the place to measure it.
	AuditSnapshotModel(Data, RegionTIDs, Result.SubGroup);

	if (bFlatOk && !RegionTIDs.IsEmpty())
	{
		FMeshRegionBoundaryLoops Loops(&Flat, RegionTIDs, true);

		if (!Loops.bFailed && Loops.Loops.Num() > 0)
		{
			// Both forms are kept through this function: the INDICES are what gets stored, the positions are
			// what the winding and the nesting tests need. A VID that does not resolve is dropped from both,
			// so the two stay 1:1 by construction.
			TArray<TArray<int32>> RingVIDs;
			TArray<TArray<FVector>> Rings;
			Rings.Reserve(Loops.Loops.Num());
			RingVIDs.Reserve(Loops.Loops.Num());
			for (const FEdgeLoop& Loop : Loops.Loops)
			{
				TArray<int32> VIDs;
				TArray<FVector> Ring;
				Ring.Reserve(Loop.Vertices.Num());
				VIDs.Reserve(Loop.Vertices.Num());
				for (int32 VID : Loop.Vertices)
				{
					if (Data.Vertices3d.IsValidIndex(VID))
					{
						VIDs.Add(VID);
						Ring.Add(Data.Vertices3d[VID].Vertex);
					}
				}
				if (Ring.Num() >= 3)
				{
					Rings.Add(MoveTemp(Ring));
					RingVIDs.Add(MoveTemp(VIDs));
				}
			}

			// Nesting by containment rather than by winding: FMeshRegionBoundaryLoops orients loops from the
			// triangle winding, and this pipeline does not guarantee a consistent one. A loop's vertex 0 is
			// strictly inside its parent (boundary loops of a solid region do not touch, barring a pinch
			// point, which is degenerate geometry anyway).
			TArray<FPolygon2d> Poly2d;
			TArray<double> AbsArea;
			Poly2d.Reserve(Rings.Num());
			AbsArea.Reserve(Rings.Num());
			for (const TArray<FVector>& Ring : Rings)
			{
				Poly2d.Emplace(Ring);
				AbsArea.Add(FMath::Abs(SignedArea2D(Ring)));
			}

			// Parent = the SMALLEST container, so a hole inside an island inside a road attaches to the
			// island rather than to the road.
			TArray<int32> ParentOf;
			ParentOf.Init(INDEX_NONE, Rings.Num());
			for (int32 i = 0; i < Rings.Num(); ++i)
			{
				const FVector2d Probe(Rings[i][0].X, Rings[i][0].Y);
				double BestArea = TNumericLimits<double>::Max();
				for (int32 j = 0; j < Rings.Num(); ++j)
				{
					if (i != j && AbsArea[j] > AbsArea[i] && Poly2d[j].Contains(Probe) && AbsArea[j] < BestArea)
					{
						BestArea = AbsArea[j];
						ParentOf[i] = j;
					}
				}
			}

			// One line, and it earns its place: "the Holes pin is empty" otherwise has two readings that look
			// identical from a graph — the surface genuinely has no hole, or the capture lost it. The
			// rendered region against the mesh triangle count separates them, because a region SMALLER than
			// the mesh is exactly what a hole looks like here.
			int32 NumHoles = 0;
			for (int32 i = 0; i < Rings.Num(); ++i)
			{
				NumHoles += (ParentOf[i] != INDEX_NONE) ? 1 : 0;
			}

			UE_LOG(LogMetaRoad, Verbose,
				TEXT("MetaRoad snapshot: %d contour(s) -- %d outer, %d hole(s); rendered region %d tri of %d"),
				Rings.Num(), Rings.Num() - NumHoles, NumHoles, RegionTIDs.Num(), NumTri);

			// Outer rings first, so a hole's ParentIndex always refers to an entry already emitted and the
			// index is usable the moment it is read.
			TArray<int32> Remap;
			Remap.Init(INDEX_NONE, Rings.Num());
			for (int32 i = 0; i < Rings.Num(); ++i)
			{
				if (ParentOf[i] == INDEX_NONE)
				{
					Remap[i] = Result.Boundaries.Num();
					AppendRing(MoveTemp(RingVIDs[i]), MoveTemp(Rings[i]), /*bIsHole=*/false, INDEX_NONE);
				}
			}
			for (int32 i = 0; i < Rings.Num(); ++i)
			{
				if (ParentOf[i] != INDEX_NONE)
				{
					AppendRing(MoveTemp(RingVIDs[i]), MoveTemp(Rings[i]), /*bIsHole=*/true, Remap[ParentOf[i]]);
				}
			}

			return;
		}
	}

	// Fallback: outer contours only, exactly as before this function existed.
	for (const TArray<FIndex2i>& SrcBoundary : Data.Boundaries)
	{
		TArray<int32> VIDs;
		TArray<FVector> Ring;
		Ring.Reserve(SrcBoundary.Num());
		VIDs.Reserve(SrcBoundary.Num());
		for (const FIndex2i& Ind : SrcBoundary)
		{
			VIDs.Add(Ind.A);
			Ring.Add(Data.Vertices3d[Ind.A].Vertex);
		}
		if (Ring.Num() >= 3)
		{
			AppendRing(MoveTemp(VIDs), MoveTemp(Ring), /*bIsHole=*/false, INDEX_NONE);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------------------

void FRoadSnapshotOp::CalculateResult(FProgressCancel* Progress)
{
	// A NULL result means "no snapshot" — the commit skips a null scope (IRoadMeshBuildHost::
	// TryCommitRoadSnapshot), and FRoadSnapshotOperatorDummy already signals "produced nothing" the same
	// way. It is also the ONLY failure channel this op has: TGenericDataOperator carries no ResultInfo.
	// Without it, a road whose triangulation had FAILED would deliver an empty scope — downstream,
	// indistinguishable from a road with no lanes.
	auto Abandon = [this]() { SetResult(nullptr); };
	auto IsCancelled = [Progress]() { return Progress && Progress->Cancelled(); };

	if (!BaseData || BaseData->ResultInfo.HasFailed())
	{
		Abandon();
		return;
	}

	// THE SCOPE'S NUMERIC ANCHOR, and it must be set before anything writes a position.
	//
	// The actor's location, deliberately, and not the centre of the geometry's bounds: a bounds-derived
	// origin would MOVE whenever the road is edited, so every stored float would change on every rebuild —
	// churning the undo buffer and the on-disk diff for a road whose geometry did not move at all. The actor
	// location is stable across rebuilds and is by construction near its own scope (a scope is one sub-group
	// of one actor, and the splines are its components), which is all float precision needs.
	//
	// It is an anchor, NOT a pivot: the geometry does not become relative to the actor, and moving the actor
	// still invalidates the whole snapshot. See FRoadSnapshot::CheckPlacement.
	Result->Origin = BaseData->Inputs.ActorTransform.GetLocation();

	// CARRIED, not recomputed at the commit -- see FRoadBuildInputs::CrossScopeDigest. This scope's build
	// gathered its neighbours on the game thread before the async work started; the commit happens after it,
	// so re-deriving the number there would describe a world this mesh was not built from.
	Result->SeamDigest = BaseData->Inputs.CrossScopeDigest;
	Result->bSeamInputsIncomplete = BaseData->Inputs.bCrossScopeIncomplete;

	// The scope's world AABB is accumulated from the geometry actually stored (Data.Bounds is NOT the
	// road's extent — it is an origin-centred box; see its declaration).
	FBox ScopeBounds{ ForceInit };

	// The pool FIRST: the contours and the lane borders captured below are index chains into it.
	CaptureVertexPool(*BaseData, *Result);

	CaptureBoundaries(*BaseData, *Result, ScopeBounds);

	// THE DROPPED KERBS, from both hosts. Positions rather than indices, so this survives a scope whose
	// surface was never captured -- a ramp is where it is whether or not anyone asked for triangles.
	//
	// The two hosts arrive by different routes because they APPLY the cut differently: a ring registers a
	// site for BuildStages::ApplyCurbCuts to walk, while the lane host folds the ramp into its own vertex
	// heights during construction and reports what it did. Neither is converted into the other's shape.
	for (const MetaRoad::FRoadLaneCurbCutRecord& Record : BaseData->LaneCurbCuts)
	{
		FRoadSnapshotCurbCut& Out = Result->CurbCuts.AddDefaulted_GetRef();
		Out.Location = Result->ToLocal(Record.Location);
		Out.SOffset = static_cast<float>(Record.SOffset);
		Out.HalfLength = static_cast<float>(Record.HalfLength);
		Out.SplineIndex = static_cast<int16>(Record.SplineIndex);
		Out.SectionIndex = static_cast<int16>(Record.SectionIndex);
		Out.LaneIndex = static_cast<int8>(Record.LaneIndex);
	}
	for (const MetaRoad::FRoadCurbCutSite& Site : BaseData->CurbCutSites)
	{
		if (!Site.IsValid())
		{
			continue;
		}
		// A ring cut's centre is its arc offset ON the reachable stretch, found by walking the arcs the
		// site already carries -- the same numbers the ring pass measures against, so the record cannot
		// name a different place than the ramp.
		int32 Nearest = 0;
		double BestDelta = TNumericLimits<double>::Max();
		for (int32 i = 0; i < Site.Arcs.Num(); ++i)
		{
			const double Delta = FMath::Abs(Site.Arcs[i] - Site.ArcOffset);
			if (Delta < BestDelta) { BestDelta = Delta; Nearest = i; }
		}
		FRoadSnapshotCurbCut& Out = Result->CurbCuts.AddDefaulted_GetRef();
		const FVector2D& XY = Site.Chain[Nearest];
		Out.Location = Result->ToLocal(FVector(XY.X, XY.Y, 0.0));
		Out.SOffset = static_cast<float>(Site.ArcOffset);
		Out.HalfLength = static_cast<float>(0.5 * (Site.Arcs.Last() - Site.Arcs[0]));
		// A ring cut belongs to no lane; the defaults say so, and IsOnLane() is how a reader asks.
	}

	// The SURFACE is opt-in, and the cost is the reason: the triangulation grows with the SQUARE of
	// 1/TargetEdgeLength and is the largest thing here. Absent is a DECLARED state, so a consumer can tell
	// "no consumer asked for it" from "the road produced nothing".
	if (bCaptureBaseMesh)
	{
		CaptureBaseMesh(*BaseData, *Result, IslandZoneType);
	}

	TArray<FPolygon2d> Polygons;
	Polygons.Reserve(Result->Boundaries.Num());
	for (const FRoadSnapshotBoundary& Boundary : Result->Boundaries)
	{
		// Only OUTER contours take part in the lane-to-contour assignment below: a lane sits inside a
		// surface, never inside one of its holes.
		if (Boundary.bIsHole)
		{
			continue;
		}

		// Back to WORLD XY for the containment test — the polygons are compared against lane points that are
		// materialised the same way, so both sides of the test live in one space.
		FPolygon2d& Poly = Polygons.Emplace_GetRef();
		for (int32 i = 0; i < Boundary.VertexIDs.Num(); ++i)
		{
			const FVector World = Result->BoundaryPointWorld(Boundary, i);
			Poly.AppendVertex(FVector2d(World.X, World.Y));
		}
	}

	TMap<const URoadSplineEditorComponent*, FRoadSnapshotSpline> MapResult;


	for (const auto& Poly : BaseData->Polygons)
	{
		if (IsCancelled()) { Abandon(); return; }

		if (Poly->GetType() != ERoadPolygonType::RoadLane)
		{
			continue;
		}

		const auto* LanePoly = static_cast<FProceduralPolygon_RoadLane*>(Poly.Get());
		if (LanePoly->GetLaneIndex() == 0)
		{
			continue;
		}

		auto* Spline = &LanePoly->GetRoadSpline();
		if (!MapResult.Find(Spline))
		{
			auto& SplineResult = MapResult.Add(Spline);
			SplineResult.Sections.SetNum(Spline->GetRoadLayout().Sections.Num());
			for (int SectionIndex = 0; SectionIndex < SplineResult.Sections.Num(); ++SectionIndex)
			{
				SplineResult.Sections[SectionIndex].LeftLanes.SetNum(Spline->GetRoadLayout().Sections[SectionIndex].Left.Num());
				SplineResult.Sections[SectionIndex].RightLanes.SetNum(Spline->GetRoadLayout().Sections[SectionIndex].Right.Num());
			}
		}

		auto& SplineResult = MapResult[Spline];
		SplineResult.RoadSpline = LanePoly->GetRoadSpline().GetOriginSpline();
		auto& SectionResult = SplineResult.Sections[LanePoly->GetSectionIndex()];
		auto& LaneResult = LanePoly->GetLaneIndex() > 0 ? SectionResult.RightLanes[LanePoly->GetLaneIndex() - 1] : SectionResult.LeftLanes[-LanePoly->GetLaneIndex() -1];

		if (auto* RoadZone = Poly->GetRoadZone().GetPtr<FRoadZone>())
		{
			LaneResult.Type = RoadZone->ZoneType;
		}
		else
		{
			LaneResult.Type = FRoadZoneType();
		}

		// Captured separately from Type, which does not imply it: several type names share one subtype.
		// Null when the lane's zone is unset, which reads the same as "unknown" downstream.
		LaneResult.ZoneStruct = Poly->GetRoadZone().GetScriptStruct();

		// Re-derived through MetaRoad::BuildRoadLaneZoneSpans rather than read off the lane polygon, whose
		// own ZoneSpans are private with no accessor — the same choice LaneProxy.cpp makes. It is not a
		// second copy of the rule: it is a second call to the one function that owns it, so the snapshot
		// cannot disagree with the mesh about where a zone changes. Only the type name is kept; see
		// FRoadSnapshotZoneSpan for why the whole FRoadZone is not.
		TArray<MetaRoad::FRoadLaneZoneSpan> LaneZoneSpans;
		MetaRoad::BuildRoadLaneZoneSpans(LanePoly->GetLane(),
			LanePoly->GetStartOffset(), LanePoly->GetEndOffset(), LaneZoneSpans);

		LaneResult.ZoneSpans.Reset();
		for (const MetaRoad::FRoadLaneZoneSpan& Span : LaneZoneSpans)
		{
			FRoadSnapshotZoneSpan& Dst = LaneResult.ZoneSpans.Add_GetRef({});
			Dst.S0 = Span.S0;
			Dst.S1 = Span.S1;
			if (const FRoadZone* SpanZone = Span.Zone.GetPtr<FRoadZone>())
			{
				Dst.ZoneType = SpanZone->ZoneType;
			}
		}

		LaneResult.ZoneTags = LanePoly->GetLane().ZoneTags;
		LaneResult.bIsForward = LanePoly->GetLane().IsForwardLane();

		FBox LaneBounds{ ForceInit };

		// All three chains are sampled in WORLD space and stored SCOPE-LOCAL. Bounds accumulate in world:
		// they are what consumers cull against, and a local box would have to be un-anchored at every use.
		TArray<double> CenterLifts;
		TArray<FRoadPosition> CenterLine = MakeSnapshotPolyline(*LanePoly, 0.5, MaxSquareDistanceFromSpline, MinSegmentLength, &CenterLifts);
		LaneResult.Points.SetNum(CenterLine.Num());
		for (int i = 0; i < CenterLine.Num(); ++i)
		{
			const FVector World = CenterLine[i].Location;
			LaneResult.Points[i].Position = Result->ToLocal(World);
			LaneResult.Points[i].Quat = FQuat4f(CenterLine[i].Quat);
			LaneResult.Points[i].SOffset = static_cast<float>(CenterLine[i].SOffset);
			LaneResult.Points[i].Width = static_cast<float>(LanePoly->GetLane().Width.Eval(CenterLine[i].SOffset - LanePoly->GetStartOffset()));
			LaneResult.Points[i].HeightOffset = CenterLifts.IsValidIndex(i) ? static_cast<float>(CenterLifts[i]) : 0.f;
			LaneBounds += World;
		}

		// THE LANE'S OWN VERTEX ROWS, not a resampling of the same curve. These are the chains the surface is
		// built from and the ones FCurbsOp and FMarksOp sweep, so a border point IS a surface point — exactly,
		// rather than to within a chord tolerance and a vertical ray. Their density is the mesh's.
		//
		// A VID that does not resolve is dropped rather than substituted: a border is read through
		// FRoadSnapshotScope::VertexWorld, and a bad index there would resolve to the scope origin.
		//
		// The KERB LIFT rides ALONGSIDE the index, and cannot ride in the pool instead. The pool is at street
		// level everywhere by design, and the row a pavement shares with the lane beside it holds two correct
		// answers at once — the same fact that makes the base mesh resolve its lift per TRIANGLE. Here there is
		// no ambiguity to resolve: the polygon asking IS this lane, so ResolveVertexLift gives the one value
		// this chain wants, and it is recorded per entry.
		//
		// Without it a lane POLYGON (built from these two chains) came back a whole kerb below the pavement it
		// described, while the same lane's centre line was right — so changing an output type moved geometry
		// 15 cm silently.
		auto CopyChain = [this, &LaneBounds, LanePoly](const TArray<int>& Source, TArray<int32>& Dst, TArray<float>& DstLift)
		{
			Dst.Reset(Source.Num());
			DstLift.Reset(Source.Num());
			bool bAnyLift = false;
			for (int32 VID : Source)
			{
				if (BaseData->Vertices3d.IsValidIndex(VID))
				{
					Dst.Add(VID);
					const double Lift = ResolveVertexLift(*BaseData, *LanePoly, VID);
					DstLift.Add(static_cast<float>(Lift));
					bAnyLift |= !FMath::IsNearlyZero(Lift);

					LaneBounds += BaseData->Vertices3d[VID].Vertex;
				}
			}
			// A driving lane's borders are flat by construction, and that is the overwhelming majority of
			// chains. Dropping an all-zero array costs the reader nothing (an absent channel reads as "no
			// lift") and keeps the snapshot the size it was for every road with no pavement on it.
			if (!bAnyLift)
			{
				DstLift.Empty();
			}
		};
		CopyChain(LanePoly->InsideLineVertices,  LaneResult.InnerBorder, LaneResult.InnerBorderLift);
		CopyChain(LanePoly->OutsideLineVertices, LaneResult.OuterBorder, LaneResult.OuterBorderLift);

		LaneResult.Bounds = LaneBounds;
		ScopeBounds += LaneBounds;

		// Onto the LANE. The value was always computed from this lane's own points; writing it to the section
		// from inside a per-lane loop just meant the last lane overwrote every earlier one.
		LaneResult.BoundaryIndex = FindContainsPoly(Polygons, *Result, LaneResult.Points);
	}

	for (auto& [Spline, Data] : MapResult)
	{
		Result->Splines.Emplace(MoveTemp(Data));
	}

	Result->Bounds = ScopeBounds;

	// Landscape-fitting mesh (actor fit mode == GeneratedMesh): baked by MetaRoad::CaptureLandscapeMesh
	// (Ops/RoadLandscapeCapture.cpp, same module) from the finished triangulation — the layer phase sees it
	// only AFTER height resolution, so this is the final street-level surface before the layer ops'
	// displacements. PRO-gated: in Free the capture file is deleted and the factory never sets
	// bCaptureLandscapeMesh either.
#if METAROAD_PRO
	if (bCaptureLandscapeMesh)
	{
		// The fit is a MODIFIER over the base mesh, so the mesh has to be there to modify. The factory forces
		// the channel on in GeneratedMesh mode; this is the belt to that braces — capturing a mask that
		// indexes nothing would be worse than not capturing, because IsEmpty() would then say "there is a
		// fit" while every index in it dangles.
		if (!Result->BaseMesh.IsPresent())
		{
			UE_LOG(LogMetaRoad, Warning,
				TEXT("Road snapshot: landscape fitting is set to GeneratedMesh but no surface was captured, so ")
				TEXT("there is nothing for the fit to index. The fit is itself one of the three conditions that ")
				TEXT("capture it, so reaching this means the build produced no triangles at all."));
		}
		else if (!MetaRoad::CaptureLandscapeMesh(*BaseData, PerSplineLandscapeSettings, LandscapeDefaults,
			[&IsCancelled]() { return IsCancelled(); }, Result->BaseMesh.Landscape))
		{
			Abandon();
			return;
		}
	}
#endif // METAROAD_PRO
}

#undef LOCTEXT_NAMESPACE
