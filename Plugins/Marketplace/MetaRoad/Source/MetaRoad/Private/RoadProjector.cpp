/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadProjector.h"

#include "MetaRoadActor.h"
#include "Components/RoadSplineComponent.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RoadProjector)

namespace MetaRoad
{
namespace ProjectorLocal
{
	/** Signed lateral offset of V from a 2D direction D — the standard LEFT normal, matching ROffset.
	 *
	 *  Worth stating because the naming misleads: GetRoadPosition offsets along GetRightVectorAtSplineInputKey,
	 *  which for a spline heading +X is +Y, i.e. geometrically the LEFT side. This cross product agrees with
	 *  it by construction (D = +X, V = +Y gives +1), so R here means the same thing as R everywhere else.
	 */
	FORCEINLINE double SignedLateral(const FVector2D& Direction, const FVector2D& V)
	{
		return Direction.X * V.Y - Direction.Y * V.X;
	}

	/** Closest point on segment [A,B] to P, in XY. Returns the parameter along it, clamped to [0,1]. */
	double ClosestParam2D(const FVector2D& A, const FVector2D& B, const FVector2D& P)
	{
		const FVector2D AB = B - A;
		const double LengthSq = AB.SizeSquared();
		if (LengthSq <= UE_KINDA_SMALL_NUMBER)
		{
			return 0.0;
		}
		return FMath::Clamp(FVector2D::DotProduct(P - A, AB) / LengthSq, 0.0, 1.0);
	}

	/** Height of a world-space polyline directly above/below Query, by 2D projection. */
	bool SampleChainZ(const TArray<FVector>& Chain, const FVector2D& Query, double& OutZ)
	{
		if (Chain.Num() < 2)
		{
			return false;
		}

		double BestDistSq = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index + 1 < Chain.Num(); ++Index)
		{
			const FVector2D A(Chain[Index]);
			const FVector2D B(Chain[Index + 1]);
			const double T = ClosestParam2D(A, B, Query);
			const FVector2D C = FMath::Lerp(A, B, T);
			const double DistSq = FVector2D::DistSquared(C, Query);
			if (DistSq < BestDistSq)
			{
				BestDistSq = DistSq;
				OutZ = FMath::Lerp(Chain[Index].Z, Chain[Index + 1].Z, T);
			}
		}
		return true;
	}

	bool PointInRing(const TArray<FVector2D>& Ring, const FVector2D& P)
	{
		// Parity ray cast — winding-blind, which is what we want: the snapshot normalises contour winding,
		// but nothing downstream should depend on that having happened.
		bool bInside = false;
		const int32 Num = Ring.Num();
		for (int32 i = 0, j = Num - 1; i < Num; j = i++)
		{
			const FVector2D& A = Ring[i];
			const FVector2D& B = Ring[j];
			if (((A.Y > P.Y) != (B.Y > P.Y)) &&
				(P.X < (B.X - A.X) * (P.Y - A.Y) / (B.Y - A.Y) + A.X))
			{
				bInside = !bInside;
			}
		}
		return bInside;
	}
}

// ─── Build ───────────────────────────────────────────────────────────────────

void FRoadProjector::AddRoad(const AMetaRoad& Road)
{
	const FRoadSnapshot& Snapshot = Road.RoadSnapshot;
	if (!Snapshot.HasData())
	{
		++NumRoadsWithoutData;
		return;
	}

	const FSoftObjectPath ActorReference(&Road);

	// Counted per ROAD, not per scope: the answer a caller reports is "N of the roads you gave me cannot
	// give an exact height", and a road with three sub-groups is still one road to the user.
	{
		bool bAnySurface = false;
		for (const FRoadSnapshotScope& Scope : Snapshot.Scopes)
		{
			bAnySurface |= Scope.BaseMesh.IsPresent();
		}
		NumRoadsWithoutSurface += bAnySurface ? 0 : 1;
	}

	for (const FRoadSnapshotScope& Scope : Snapshot.Scopes)
	{
		// Contours first, so a lane's ring indices below can point into a stable, already-populated array.
		const int32 RingOffset = Rings.Num();
		for (const FRoadSnapshotBoundary& Boundary : Scope.Boundaries)
		{
			FRing& Ring = Rings.AddDefaulted_GetRef();
			Ring.bIsHole = Boundary.bIsHole;
			Ring.ParentIndex = (Boundary.ParentIndex >= 0) ? (RingOffset + Boundary.ParentIndex) : INDEX_NONE;
			Ring.ScopeIndex = NumScopesIngested;
			Ring.Points.Reserve(Boundary.VertexIDs.Num());
			Ring.PointZ.Reserve(Boundary.VertexIDs.Num());
			for (int32 i = 0; i < Boundary.VertexIDs.Num(); ++i)
			{
				// The index is a WORLD-space copy by design — built once, queried many times — so the
				// scope-local storage is materialised here, at ingest, and nowhere else in this class. The
				// contour is an index chain into the mesh, so this is also where a scope whose mesh was not
				// loaded resolves to nothing (VertexWorld is range-checked).
				const FVector World = Scope.BoundaryPointWorld(Boundary, i);
				Ring.Points.Emplace(World.X, World.Y);
				Ring.PointZ.Add(World.Z);
			}
		}
		++NumScopesIngested;

		// The EMITTED surface, if this build stored one. Emitted only: a hole in the road is part of the
		// continuous footprint the landscape fit wants, and is exactly NOT somewhere a prop may stand.
		//
		// Owners are resolved AFTER the lanes below are added: that is the first moment both namings of
		// a lane exist at once -- the snapshot's (spline, section, lane) indices and this index's own.
		const int32 ScopeTriBegin = SurfaceTris.Num();
		TArray<const FRoadSnapshotOwner*> ScopeTriOwners;
		{
			// Through the one door, so this cannot drift from what the other consumers consider usable.
			if (const FRoadSnapshotBaseMesh* Usable = Scope.GetUsableMesh())
			{
				const FRoadSnapshotBaseMesh& Mesh = *Usable;
				SurfaceTris.Reserve(SurfaceTris.Num() + Mesh.NumTriangles());
				for (int32 TID = 0; TID < Mesh.NumTriangles(); ++TID)
				{
					if (!Mesh.IsEmitted(TID))
					{
						continue;
					}
					const FIntVector Tri = Mesh.GetTriangle(TID);
					if (!Mesh.Vertices.IsValidIndex(Tri.X) ||
						!Mesh.Vertices.IsValidIndex(Tri.Y) ||
						!Mesh.Vertices.IsValidIndex(Tri.Z))
					{
						continue;
					}
					FSurfaceTri& Out = SurfaceTris.AddDefaulted_GetRef();
					// The build's own answer to "whose ground is this", kept raw for now: it names a lane in
					// the SNAPSHOT's terms, and the lanes it names are added further below.
					ScopeTriOwners.Add(Mesh.OwnerOf(TID));
					Out.A = Scope.ToWorld(Mesh.Vertices[Tri.X]);
					Out.B = Scope.ToWorld(Mesh.Vertices[Tri.Y]);
					Out.C = Scope.ToWorld(Mesh.Vertices[Tri.Z]);

					// THE KERB LIFT, applied here at INGEST rather than at query time, and that placement is
					// the point: the stored pool is at street level (the landscape fit is defined on it), so
					// every consumer downstream of this copy — the height, the FACE NORMAL, the slope derived
					// from it — would otherwise describe the street under a pavement instead of the pavement.
					// Adding it once here puts them all on the surface a prop actually stands on, including
					// the ramp of a curb cut, which is a real slope and reads as one.
					if (Mesh.IsLifted(TID))
					{
						Out.A.Z += Mesh.VertexLift[Tri.X];
						Out.B.Z += Mesh.VertexLift[Tri.Y];
						Out.C.Z += Mesh.VertexLift[Tri.Z];
					}

					// IsEmitted already established the slot is not the NotEmitted sentinel, so this indexes
					// the zone table rather than guarding again.
					const uint8 ZoneSlot = Mesh.TriangleZones[TID];
					if (Mesh.Zones.IsValidIndex(ZoneSlot))
					{
						Out.Zone = Mesh.Zones[ZoneSlot];
					}
				}
			}
		}

		// Keyed by the SNAPSHOT's naming of a lane (spline, section, signed lane), valued by this index's
		// own -- the translation the owner channel needs and the only place both are in scope.
		TMap<FIntVector, int32> LaneBySnapshotIndex;
		
		for (int32 SplineIndex = 0; SplineIndex < Scope.Splines.Num(); ++SplineIndex)
		{
			const FRoadSnapshotSpline& Spline = Scope.Splines[SplineIndex];
			const FSoftObjectPath SplineRef = Spline.RoadSpline.ToSoftObjectPath();

			for (int32 SectionIndex = 0; SectionIndex < Spline.Sections.Num(); ++SectionIndex)
			{
				const FRoadSnapshotSection& Section = Spline.Sections[SectionIndex];

				auto AddSide = [&](const TArray<FRoadSnapshotLane>& SideLanes, bool bRight)
				{
					for (int32 SeqIndex = 0; SeqIndex < SideLanes.Num(); ++SeqIndex)
					{
						const FRoadSnapshotLane& Source = SideLanes[SeqIndex];
						// Lane arrays are pre-sized for the layout and filled only where a polygon was
						// produced; a lane with fewer than two points has no centre line to project onto.
						if (!Source.IsBuilt())
						{
							continue;
						}

						FLane& Lane = Lanes.AddDefaulted_GetRef();
						Lane.ActorReference = ActorReference;
						Lane.SplineRef = SplineRef;
						Lane.SubGroup = Scope.SubGroup;
						Lane.SectionIndex = SectionIndex;
						Lane.LaneIndex = bRight ? (SeqIndex + 1) : -(SeqIndex + 1);
						LaneBySnapshotIndex.Add(FIntVector(SplineIndex, SectionIndex, Lane.LaneIndex), Lanes.Num() - 1);
						Lane.Type = Source.Type;
						Lane.ZoneStruct = Source.ZoneStruct;
						Lane.bIsForward = Source.bIsForward;
						Lane.ZoneSpans = Source.ZoneSpans;

						// The borders are INDEX CHAINS into the base mesh now, so this materialises them once, at
						// ingest, and the index stays entirely in world space. A scope whose mesh was not loaded
						// resolves to nothing usable here — VertexWorld is range-checked, and HasMeshVertices is
						// the question to ask before trusting the result.
						//
						// BorderPointWorld, NOT VertexWorld: the vertex pool is at street level EVERYWHERE (the
						// sidewalk op displaces its own layer rather than raising the shared surface), and the
						// kerb lift is stored per CHAIN ENTRY beside it — a row along a kerb belongs to the lane
						// and to the pavement with two different, both correct, values, which is why it cannot
						// live on the vertex. Reading the pool directly dropped the lift on the floor: the
						// chain-blend fallback below then mixed a centre line that DOES carry it (through
						// FRoadSnapshotPoint::HeightOffset) with edges that did not, so a pavement's height came
						// out a kerb too low at its edges and ramped across its width.
						auto CopyBorder = [&Scope, &Source](bool bOuter, TArray<FVector>& Dst)
						{
							const TArray<int32>& Src = bOuter ? Source.OuterBorder : Source.InnerBorder;
							Dst.Reset(Src.Num());
							for (int32 Index = 0; Index < Src.Num(); ++Index)
							{
								Dst.Add(Scope.BorderPointWorld(Source, bOuter, Index));
							}
						};
						CopyBorder(/*bOuter=*/false, Lane.InnerBorder);
						CopyBorder(/*bOuter=*/true,  Lane.OuterBorder);

						Lane.Positions.Reserve(Source.Points.Num());
						Lane.SOffsets.Reserve(Source.Points.Num());
						Lane.Widths.Reserve(Source.Points.Num());
						Lane.Quats.Reserve(Source.Points.Num());
						for (const FRoadSnapshotPoint& Point : Source.Points)
						{
							Lane.Positions.Add(Scope.ToWorld(Point));
							Lane.SOffsets.Add(Point.SOffset);
							Lane.Widths.Add(Point.Width);
							Lane.Quats.Add(FQuat(Point.Quat));
						}

						// WHICH SIDE IS "OUTER" IS PROBED, NOT DERIVED.
						//
						// Three independent conventions multiply into this one sign: +R is the standard LEFT
						// normal; a lane's points run ALONG TRAFFIC, so an opposing lane is reversed; and
						// "inner" means towards the reference line, which flips with the lane index sign.
						// Getting it wrong inverts Alpha on half the lanes of a symmetric road and says
						// nothing about it — the exact failure MetaRoad::GetLoopInwardSignR exists to avoid,
						// and it settles the question the same way: by testing, not by reasoning.
						//
						// The probe is cheap because the lane already stores its inner border: take a point
						// from it and see which side of the centre line it lands on. Once per lane.
						// Probe against the ALREADY MATERIALISED border, not the scope-local source: the
						// centre line it is compared with is world space, and mixing the two spaces here
						// would put the probe kilometres off and silently invert the sign it decides.
						if (Lane.InnerBorder.Num() > 0)
						{
							const FVector2D Probe(Lane.InnerBorder[Lane.InnerBorder.Num() / 2]);
							double BestDistSq = TNumericLimits<double>::Max();
							double InnerSign = 0.0;

							for (int32 i = 0; i + 1 < Lane.Positions.Num(); ++i)
							{
								const FVector2D A(Lane.Positions[i]);
								const FVector2D B(Lane.Positions[i + 1]);
								const double T = ProjectorLocal::ClosestParam2D(A, B, Probe);
								const FVector2D C = FMath::Lerp(A, B, T);
								const double DistSq = FVector2D::DistSquared(C, Probe);
								if (DistSq < BestDistSq)
								{
									BestDistSq = DistSq;
									const FVector2D Direction = (B - A).GetSafeNormal();
									InnerSign = ProjectorLocal::SignedLateral(Direction, Probe - C);
								}
							}

							// A degenerate probe (border coincident with the centre line) leaves the default,
							// which is no worse than a coin flip and cannot be improved from this data.
							if (!FMath::IsNearlyZero(InnerSign))
							{
								Lane.OuterSign = (InnerSign > 0.0) ? -1.0 : 1.0;
							}
						}
					}
				};

				AddSide(Section.LeftLanes, /*bRight=*/false);
				AddSide(Section.RightLanes, /*bRight=*/true);
			}
		}

		// THE OWNER CHANNEL, TRANSLATED: the build recorded which polygon actually painted each
		// triangle, and this turns that into an index a query can use directly. Everything the channel
		// does not answer -- a snapshot from before it, a junction eye, a crosswalk fill, a lane that
		// produced no centre line and so was skipped above -- stays INDEX_NONE and falls back to the
		// geometric search, which is what every query did before this existed.
		// The curb cuts, with their lane resolved through the same table the owners use. A ring cut names no
		// lane and keeps INDEX_NONE, which is what makes it answer the distance question but not bOnRamp.
		for (const FRoadSnapshotCurbCut& Cut : Scope.CurbCuts)
		{
			FCurbCut& Out = CurbCuts.AddDefaulted_GetRef();
			Out.Location = Scope.ToWorld(Cut.Location);
			Out.SOffset = Cut.SOffset;
			Out.HalfLength = Cut.HalfLength;
			if (Cut.IsOnLane())
			{
				if (const int32* LaneIdx = LaneBySnapshotIndex.Find(
					FIntVector(Cut.SplineIndex, Cut.SectionIndex, Cut.LaneIndex)))
				{
					Out.LaneIndex = *LaneIdx;
				}
			}
		}

		for (int32 i = 0; i < ScopeTriOwners.Num(); ++i)
		{
			const FRoadSnapshotOwner* Owner = ScopeTriOwners[i];
			if (!Owner || Owner->Kind != ERoadSnapshotOwnerKind::Lane)
			{
				continue;
			}
			if (const int32* LaneIdx = LaneBySnapshotIndex.Find(
				FIntVector(Owner->SplineIndex, Owner->SectionIndex, Owner->LaneIndex)))
			{
				SurfaceTris[ScopeTriBegin + i].OwnerLane = *LaneIdx;
			}
		}
	}
}

FIntPoint FRoadProjector::ToCell(const FVector2D& Point) const
{
	return FIntPoint(FMath::FloorToInt32(Point.X / CellSize), FMath::FloorToInt32(Point.Y / CellSize));
}

int32 FRoadProjector::FindSurfaceTriangle(const FVector2D& Point,
                                          double& OutU, double& OutV, double& OutW,
                                          const double* QueryZ) const
{
	const TArray<int32>* Cell = SurfaceGrid.Find(ToCell(Point));
	if (!Cell)
	{
		return INDEX_NONE;
	}

	// Barycentric in the containing triangle — the exact height of the built surface, not an interpolation
	// between lane centre lines. Where the two disagree is precisely where the chain blend was lying: the
	// middle of a junction, a wide fill, anything no lane covers.
	//
	// "THE containing triangle" IS NOT ALWAYS ONE, and that is the whole reason this is a selection rather
	// than the first hit it used to be. Two ways the query is genuinely ambiguous, and both are normal:
	//   - VERTICALLY STACKED ROADS. Every road's emitted triangles land in ONE flat index keyed on XY alone
	//     (see AddRoad), so an overpass and the road beneath it occupy the same cells. First-hit resolved
	//     them by INSERTION ORDER, i.e. by the actor iterator: the whole upper deck collapsed onto the lower
	//     road, silently and deterministically, with bFound / bInsideLane / bOnEmittedSurface all reporting
	//     an exact answer.
	//   - THE KERB SEAM. The lift is a DISCONTINUITY baked into the triangle copies at ingest, so a driving
	//     triangle and the pavement triangle beside it share an XY edge and differ in Z by the full kerb.
	//     A query landing on that edge passes the containment test for both.
	//
	// Two tie-breaks, in this order:
	//   1. QueryZ, when the caller knows the height it is asking about. Used ONLY to choose among triangles
	//      that already contain the XY — a single-candidate query is unaffected, so this cannot change any
	//      answer that was previously unambiguous.
	//   2. INTERIORNESS (the smallest barycentric weight). A strictly interior hit beats one sitting on an
	//      edge, which is what a query slightly off a seam should pick. It also degrades gracefully: exactly
	//      on the seam both weights are ~0 and the order is arbitrary again — that case is only decidable
	//      with a Z, which is why callers that have one should pass it.
	constexpr double Edge = -1e-8;

	int32 BestIndex = INDEX_NONE;
	double BestU = 0.0, BestV = 0.0, BestW = 0.0;
	double BestInterior = -TNumericLimits<double>::Max();
	double BestZDelta = TNumericLimits<double>::Max();

	for (const int32 Index : *Cell)
	{
		const FSurfaceTri& Tri = SurfaceTris[Index];
		const FVector2D A(Tri.A), B(Tri.B), C(Tri.C);

		const double Denom = (B.Y - C.Y) * (A.X - C.X) + (C.X - B.X) * (A.Y - C.Y);
		if (FMath::IsNearlyZero(Denom, UE_DOUBLE_SMALL_NUMBER))
		{
			continue; // degenerate in XY — a vertical sliver contributes no height anywhere
		}

		const double U = ((B.Y - C.Y) * (Point.X - C.X) + (C.X - B.X) * (Point.Y - C.Y)) / Denom;
		const double V = ((C.Y - A.Y) * (Point.X - C.X) + (A.X - C.X) * (Point.Y - C.Y)) / Denom;
		const double W = 1.0 - U - V;

		// A small negative tolerance keeps a point exactly on a shared edge from falling between two
		// triangles and reporting no surface at all.
		if (!(U >= Edge && V >= Edge && W >= Edge))
		{
			continue;
		}

		const double Interior = FMath::Min3(U, V, W);

		bool bBetter = (BestIndex == INDEX_NONE);
		if (!bBetter)
		{
			if (QueryZ)
			{
				const double ZDelta = FMath::Abs((U * Tri.A.Z + V * Tri.B.Z + W * Tri.C.Z) - *QueryZ);
				bBetter = (ZDelta < BestZDelta - UE_DOUBLE_SMALL_NUMBER)
					|| (ZDelta < BestZDelta + UE_DOUBLE_SMALL_NUMBER && Interior > BestInterior);
			}
			else
			{
				bBetter = (Interior > BestInterior);
			}
		}

		if (bBetter)
		{
			BestIndex = Index;
			BestU = U;
			BestV = V;
			BestW = W;
			BestInterior = Interior;
			if (QueryZ)
			{
				BestZDelta = FMath::Abs((U * Tri.A.Z + V * Tri.B.Z + W * Tri.C.Z) - *QueryZ);
			}
		}

		// The emitted triangles of ONE scope are a planar mesh, so a STRICTLY interior hit has no rival
		// within that scope, and without a Z there is nothing better to say about a rival from another one.
		// Keeps the common query at its old cost — one containment test — and only pays the full cell walk
		// where the answer is actually contested: on a seam, or when the caller brought a height.
		if (!QueryZ && BestInterior > UE_DOUBLE_SMALL_NUMBER)
		{
			break;
		}
	}

	if (BestIndex != INDEX_NONE)
	{
		OutU = BestU;
		OutV = BestV;
		OutW = BestW;
	}
	return BestIndex;
}

bool FRoadProjector::SampleSurfaceZ(const FVector2D& Point, double& OutZ, const double* QueryZ) const
{
	double U = 0.0, V = 0.0, W = 0.0;
	const int32 Index = FindSurfaceTriangle(Point, U, V, W, QueryZ);
	if (Index == INDEX_NONE)
	{
		return false;
	}

	const FSurfaceTri& Tri = SurfaceTris[Index];
	OutZ = U * Tri.A.Z + V * Tri.B.Z + W * Tri.C.Z;
	return true;
}

bool FRoadProjector::SampleSurface(const FVector2D& Point, FSurfaceSample& Out, const double* QueryZ) const
{
	double U = 0.0, V = 0.0, W = 0.0;
	const int32 Index = FindSurfaceTriangle(Point, U, V, W, QueryZ);
	if (Index == INDEX_NONE)
	{
		return false;
	}

	const FSurfaceTri& Tri = SurfaceTris[Index];
	Out.Z = U * Tri.A.Z + V * Tri.B.Z + W * Tri.C.Z;
	Out.Zone = Tri.Zone;
	Out.OwnerLane = Tri.OwnerLane;

	// FACE normal, not an interpolation of vertex normals — the snapshot stores none, and inventing smooth
	// ones here would answer a different question than the one this field is for (which facet am I on).
	// Forced to point up: triangle winding is not guaranteed in this pipeline, and a downward normal would
	// report a level road as a 180-degree slope.
	FVector Normal = FVector::CrossProduct(Tri.B - Tri.A, Tri.C - Tri.A);
	if (!Normal.Normalize())
	{
		Normal = FVector::UpVector; // degenerate in 3D as well; level is the honest answer
	}
	Out.Normal = (Normal.Z < 0.0) ? -Normal : Normal;
	return true;
}

void FRoadProjector::QuerySurfaceTriangles(const FBox2D& Region, TArray<int32>& OutIndices) const
{
	OutIndices.Reset();
	if (SurfaceGrid.IsEmpty() || !Region.bIsValid)
	{
		return;
	}

	const FIntPoint MinCell = ToCell(Region.Min);
	const FIntPoint MaxCell = ToCell(Region.Max);

	// Seen rather than a sort-and-unique at the end: the duplicate rate is one entry per extra cell a
	// triangle spans, so the set stays the size of the answer while a sort would touch every visit.
	TSet<int32> Seen;
	for (int32 X = MinCell.X; X <= MaxCell.X; ++X)
	{
		for (int32 Y = MinCell.Y; Y <= MaxCell.Y; ++Y)
		{
			const TArray<int32>* Cell = SurfaceGrid.Find(FIntPoint(X, Y));
			if (!Cell)
			{
				continue;
			}
			for (const int32 Index : *Cell)
			{
				bool bAlreadySeen = false;
				Seen.Add(Index, &bAlreadySeen);
				if (!bAlreadySeen)
				{
					OutIndices.Add(Index);
				}
			}
		}
	}
}

void FRoadProjector::GetSurfaceTriangle(int32 Index, FVector& OutA, FVector& OutB, FVector& OutC) const
{
	const FSurfaceTri& Tri = SurfaceTris[Index];
	OutA = Tri.A;
	OutB = Tri.B;
	OutC = Tri.C;
}

const FRoadZoneType& FRoadProjector::GetSurfaceTriangleZone(int32 Index) const
{
	return SurfaceTris[Index].Zone;
}

bool FRoadProjector::DistanceToEdge(const FVector2D& Point, double& OutDistance, double MaxDistance) const
{
	if (EdgeGrid.IsEmpty())
	{
		return false;
	}

	const FIntPoint Centre = ToCell(Point);
	const int32 MaxRing = FMath::Max(1, FMath::CeilToInt32(MaxDistance / CellSize));

	double BestSq = TNumericLimits<double>::Max();

	// Expanding rings of cells, and the stop rule is what makes this a search rather than a scan: once a
	// candidate is closer than the distance to the edge of the rings ALREADY visited, nothing further out can
	// beat it. Without that the query walks every cell up to MaxDistance on every point.
	for (int32 Ring = 0; Ring <= MaxRing; ++Ring)
	{
		if (Ring > 0)
		{
			const double GuaranteedRadius = (Ring - 1) * CellSize;
			if (BestSq <= GuaranteedRadius * GuaranteedRadius)
			{
				break;
			}
		}

		for (int32 X = Centre.X - Ring; X <= Centre.X + Ring; ++X)
		{
			for (int32 Y = Centre.Y - Ring; Y <= Centre.Y + Ring; ++Y)
			{
				// Only the SHELL of the ring: the interior was visited on a previous pass.
				if (Ring > 0 &&
					FMath::Abs(X - Centre.X) != Ring &&
					FMath::Abs(Y - Centre.Y) != Ring)
				{
					continue;
				}

				const TArray<FEdgeRef>* Cell = EdgeGrid.Find(FIntPoint(X, Y));
				if (!Cell)
				{
					continue;
				}

				for (const FEdgeRef& Edge : *Cell)
				{
					const TArray<FVector2D>& Points = Rings[Edge.RingIndex].Points;
					const FVector2D& A = Points[Edge.PointIndex];
					const FVector2D& B = Points[(Edge.PointIndex + 1) % Points.Num()];

					const FVector2D Segment = B - A;
					const double LengthSq = Segment.SizeSquared();
					const double T = (LengthSq > UE_DOUBLE_SMALL_NUMBER)
						? FMath::Clamp(FVector2D::DotProduct(Point - A, Segment) / LengthSq, 0.0, 1.0)
						: 0.0;

					BestSq = FMath::Min(BestSq, FVector2D::DistSquared(Point, A + Segment * T));
				}
			}
		}
	}

	if (BestSq == TNumericLimits<double>::Max())
	{
		// Nothing within the search radius. Clamped rather than reported as "no answer": a point far from any
		// road is legitimately far from any kerb, and a consumer filtering on "> 50 cm" wants that to pass.
		OutDistance = MaxDistance;
		return true;
	}

	OutDistance = FMath::Sqrt(BestSq);
	return true;
}

void FRoadProjector::Build()
{
	Grid.Reset();
	SurfaceGrid.Reset();
	EdgeGrid.Reset();
	NumSeamSegmentsDropped = 0;

	// The surface index FIRST: the seam test below is a query against it, and the edge index after that
	// depends on the seam test. One cell size, one ToCell, and a query that already knows which cell it is in.
	for (int32 Index = 0; Index < SurfaceTris.Num(); ++Index)
	{
		const FSurfaceTri& Tri = SurfaceTris[Index];
		const FVector2D A(Tri.A), B(Tri.B), C(Tri.C);

		const FIntPoint MinCell = ToCell(FVector2D::Min(FVector2D::Min(A, B), C));
		const FIntPoint MaxCell = ToCell(FVector2D::Max(FVector2D::Max(A, B), C));
		for (int32 X = MinCell.X; X <= MaxCell.X; ++X)
		{
			for (int32 Y = MinCell.Y; Y <= MaxCell.Y; ++Y)
			{
				SurfaceGrid.FindOrAdd(FIntPoint(X, Y)).Add(Index);
			}
		}
	}

	// A SCOPE SEAM IS NOT AN EDGE, and this is the rule that says so — see SetSeamsAreNotEdges.
	//
	// THE RULE IS THE DEFINITION ITSELF: a contour segment with pavement on BOTH sides is not an edge of the
	// paved area. Nothing else is consulted — not the number of vertices either side put on the joint, not
	// whether the two roads are connected, not which actor they belong to. That is deliberate, and it is the
	// SECOND rule here: the first asked whether one segment appeared in two scopes' contours, and it worked
	// on the author's fixture while dropping ZERO segments in the field. Two scopes' caps lie on the same
	// line but are sampled with DIFFERENT vertex chains, so no pair is ever equal, and a rule keyed on
	// vertices cannot see a joint it is looking straight at.
	//
	// The probe: step off the segment's midpoint perpendicularly by ProbeOffsetCm each way and ask the
	// surface index what is there. A kerb answers on one side only. A joint answers on both, because the
	// neighbouring scope paves it. The contour's own height picks the deck, so an overpass's kerb survives
	// the road passing underneath it — a flat XY test would find pavement on both sides there and be wrong
	// by the whole clearance.
	TArray<FBox2D> ScopeBoundsXY;
	if (bSeamsAreNotEdges && NumScopesIngested > 1 && !SurfaceTris.IsEmpty())
	{
		ScopeBoundsXY.Init(FBox2D(ForceInit), NumScopesIngested);
		for (const FRing& Ring : Rings)
		{
			if (ScopeBoundsXY.IsValidIndex(Ring.ScopeIndex))
			{
				for (const FVector2D& Point : Ring.Points)
				{
					ScopeBoundsXY[Ring.ScopeIndex] += Point;
				}
			}
		}
	}

	// How far off the contour a probe stands [cm]. It only has to clear the numerical width of the boundary
	// itself — the two sides of a joint are structurally coincident, measured 0.000 cm apart on the user's
	// map — so there is no gap to bridge. Small enough that an unpaved strip would have to be under 4 cm
	// wide for both probes to land on pavement.
	constexpr double ProbeOffsetCm = 2.0;

	// How far apart two heights may be and still count as ONE deck [cm]. An order of magnitude above any
	// kerb, more than one below any clearance a road can pass under — which is the only distinction it is
	// asked to make.
	constexpr double DeckBandCm = 200.0;

	auto SurfaceZAt = [this](const FVector2D& Point, double DeckZ, double& OutZ) -> bool
	{
		double U = 0.0, V = 0.0, W = 0.0;
		const int32 TriIndex = FindSurfaceTriangle(Point, U, V, W, &DeckZ);
		if (TriIndex == INDEX_NONE)
		{
			return false;
		}
		const FSurfaceTri& Tri = SurfaceTris[TriIndex];
		OutZ = U * Tri.A.Z + V * Tri.B.Z + W * Tri.C.Z;
		return true;
	};

	auto IsSeamSegment = [&](const FRing& Ring, int32 PointIndex) -> bool
	{
		if (ScopeBoundsXY.IsEmpty() || !Ring.PointZ.IsValidIndex(PointIndex))
		{
			return false;
		}

		const int32 NextIndex = (PointIndex + 1) % Ring.Points.Num();
		const FVector2D& A = Ring.Points[PointIndex];
		const FVector2D& B = Ring.Points[NextIndex];
		const FVector2D Mid = 0.5 * (A + B);

		// THE PREFILTER, and it is what keeps this free. A segment can only be a joint where another scope
		// reaches it, so anything outside every other scope's footprint is dismissed by a box test. On the
		// ordinary road — one scope, or scopes that do not meet — not a single triangle is examined.
		bool bNearAnotherScope = false;
		for (int32 ScopeIndex = 0; ScopeIndex < ScopeBoundsXY.Num() && !bNearAnotherScope; ++ScopeIndex)
		{
			bNearAnotherScope = (ScopeIndex != Ring.ScopeIndex) && ScopeBoundsXY[ScopeIndex].bIsValid &&
				ScopeBoundsXY[ScopeIndex].ExpandBy(10.0).IsInside(Mid);
		}
		if (!bNearAnotherScope)
		{
			return false;
		}

		const FVector2D Along = B - A;
		const double Length = Along.Size();
		if (Length < UE_DOUBLE_SMALL_NUMBER)
		{
			return false; // a degenerate segment has no sides to have pavement on
		}
		const FVector2D Normal = FVector2D(-Along.Y, Along.X) / Length;

		const double DeckZ = 0.5 * (Ring.PointZ[PointIndex] + Ring.PointZ[NextIndex]);
		double LeftZ = 0.0, RightZ = 0.0;
		if (!SurfaceZAt(Mid + Normal * ProbeOffsetCm, DeckZ, LeftZ) ||
			!SurfaceZAt(Mid - Normal * ProbeOffsetCm, DeckZ, RightZ))
		{
			return false; // one side is open ground: a real edge, and this is the common answer
		}

		// Both sides are paved — but by the SAME deck? An overpass's kerb has its own surface inside it and
		// the road below outside, and those two answers are hundreds of cm apart.
		return FMath::Abs(LeftZ - RightZ) <= DeckBandCm;
	};

	// Contour segments, into the same cell scheme. A ring is CLOSED, so the wrap segment (last -> first) is
	// indexed too: leaving it out puts a blind spot at exactly one point of every contour, and the gap moves
	// with the sampling — which reads as noise rather than as a missing segment.
	for (int32 RingIndex = 0; RingIndex < Rings.Num(); ++RingIndex)
	{
		const TArray<FVector2D>& Points = Rings[RingIndex].Points;
		if (Points.Num() < 2)
		{
			continue;
		}

		for (int32 PointIndex = 0; PointIndex < Points.Num(); ++PointIndex)
		{
			const FVector2D& A = Points[PointIndex];
			const FVector2D& B = Points[(PointIndex + 1) % Points.Num()];

			if (IsSeamSegment(Rings[RingIndex], PointIndex))
			{
				// Dropped from the EDGE INDEX only. Rings keep it, so IsInsideSurface and the hole parentage
				// it walks are untouched — the paved region is unchanged, only its idea of where its own
				// edge is.
				++NumSeamSegmentsDropped;
				continue;
			}

			const FIntPoint MinCell = ToCell(FVector2D::Min(A, B));
			const FIntPoint MaxCell = ToCell(FVector2D::Max(A, B));
			for (int32 X = MinCell.X; X <= MaxCell.X; ++X)
			{
				for (int32 Y = MinCell.Y; Y <= MaxCell.Y; ++Y)
				{
					EdgeGrid.FindOrAdd(FIntPoint(X, Y)).Add(FEdgeRef{ RingIndex, PointIndex });
				}
			}
		}
	}

	// Segments, not lane bounding boxes. A lane is long, thin and usually diagonal, so its AABB is mostly
	// empty: a grid keyed on it returns so many false candidates that it stops being an index.
	for (int32 LaneIndex = 0; LaneIndex < Lanes.Num(); ++LaneIndex)
	{
		const FLane& Lane = Lanes[LaneIndex];
		for (int32 PointIndex = 0; PointIndex + 1 < Lane.Positions.Num(); ++PointIndex)
		{
			const FVector2D A(Lane.Positions[PointIndex]);
			const FVector2D B(Lane.Positions[PointIndex + 1]);

			const FIntPoint MinCell = ToCell(FVector2D::Min(A, B));
			const FIntPoint MaxCell = ToCell(FVector2D::Max(A, B));

			for (int32 X = MinCell.X; X <= MaxCell.X; ++X)
			{
				for (int32 Y = MinCell.Y; Y <= MaxCell.Y; ++Y)
				{
					Grid.FindOrAdd(FIntPoint(X, Y)).Add(FSegmentRef{ LaneIndex, PointIndex });
				}
			}
		}
	}
}

// ─── Query ───────────────────────────────────────────────────────────────────

bool FRoadProjector::IsInsideSurface(const FVector2D& Point) const
{
	for (int32 Index = 0; Index < Rings.Num(); ++Index)
	{
		const FRing& Ring = Rings[Index];
		if (Ring.bIsHole || !ProjectorLocal::PointInRing(Ring.Points, Point))
		{
			continue;
		}

		// Inside an outer contour — unless one of ITS holes claims the point. A hole belonging to a different
		// contour is irrelevant, which is why the parent index is kept rather than treating holes globally.
		for (const FRing& Hole : Rings)
		{
			if (Hole.bIsHole && Hole.ParentIndex == Index && ProjectorLocal::PointInRing(Hole.Points, Point))
			{
				return false;
			}
		}
		return true;
	}
	return false;
}

FMetaRoadPointInfo FRoadProjector::Project(const FVector& Location, double MaxDistance) const
{
	FMetaRoadPointInfo Info;
	if (Lanes.IsEmpty())
	{
		return Info;
	}

	const FVector2D Query(Location);
	Info.bInsideSurface = IsInsideSurface(Query);

	// The surface triangle, resolved BEFORE any lane is chosen and independently of whether one is found at
	// all: its answers are properties of the ground, not of a lane. That is what makes them the only ones
	// available in the paved middle of a junction, where no lane contains the point.
	double SurfaceZFromSample = 0.0;
	// The lane the BUILD says owns the ground under this point, when the surface was stored and knows.
	int32 OwnerLaneIndex = INDEX_NONE;
	{
		FSurfaceSample Sample;
		// The query's OWN height disambiguates stacked roads: a point sampled on an overpass deck belongs to
		// the deck, not to the road under it. Only ever a tie-break among triangles that already contain the
		// XY, so a point over a single road is resolved exactly as before.
		// Pinned by MetaRoad.Projector.StackedRoadsPickTheirOwnDeck: dropping the argument here makes a query
		// on an 800 cm deck read 0.0 — the whole upper road collapses onto the one beneath it.
		const double QueryZ = Location.Z;
		if (SampleSurface(Query, Sample, &QueryZ))
		{
			OwnerLaneIndex = Sample.OwnerLane;
			Info.bOnEmittedSurface = true;
			Info.SurfaceZoneType   = Sample.Zone;
			Info.SurfaceNormal     = Sample.Normal;
			Info.Slope = FMath::RadiansToDegrees(
				FMath::Acos(FMath::Clamp(Sample.Normal.Z, -1.0, 1.0)));
			SurfaceZFromSample = Sample.Z;
		}
	}

	// From the CONTOURS, so unlike the block above it needs no base-mesh channel — and like it, it is
	// answered before any lane is chosen, because the kerb is a property of the paved area rather than of a
	// lane. MaxDistance is shared with the lane search on purpose: two radii would let a point report "no
	// lane within range" and a distance measured beyond that same range.
	DistanceToEdge(Query, Info.DistanceToEdge, MaxDistance);

	// THE NEAREST DROPPED KERB, answered before any lane is chosen for the same reason DistanceToEdge is:
	// a ramp is a property of the road, and a point beside the pavement wants to know how far the nearest
	// one is whether or not a lane covers it. Clamped to the same radius, so "no cut in range" and "no cut
	// recorded" read alike rather than as a false zero.
	Info.DistanceToCurbCut = MaxDistance;
	for (const FCurbCut& Cut : CurbCuts)
	{
		Info.DistanceToCurbCut = FMath::Min(Info.DistanceToCurbCut,
			FVector2D::Distance(Query, FVector2D(Cut.Location)));
	}

	// One candidate evaluated: everything the query needs from one (lane, segment) pair.
	struct FCandidate
	{
		int32 LaneIndex = INDEX_NONE;
		double S = 0.0;
		double R = 0.0;
		double Width = 0.0;
		double Z = 0.0;
		FQuat Rotation = FQuat::Identity;
		double Distance = 0.0;   // to the closest point ON the segment; equals |R| only where T is interior
		double Outside = 0.0;    // Distance - Width/2; <= 0 means the point is inside the lane
	};

	FCandidate BestInside;
	double BestInsideRatio = TNumericLimits<double>::Max();
	FCandidate BestNearest;
	double BestOutside = TNumericLimits<double>::Max();

	TSet<int32> Visited;
	const FIntPoint Centre = ToCell(Query);
	const int32 MaxRing = FMath::Max(1, FMath::CeilToInt32(MaxDistance / CellSize));

	for (int32 Ring = 0; Ring <= MaxRing; ++Ring)
	{
		// Expanding rings, and the search STOPS as soon as a ring produced a containing lane: cells further
		// out cannot contain the point, only be nearer to it, and containment is the answer being sought.
		bool bFoundInsideThisRing = false;

		for (int32 X = Centre.X - Ring; X <= Centre.X + Ring; ++X)
		{
			for (int32 Y = Centre.Y - Ring; Y <= Centre.Y + Ring; ++Y)
			{
				// Only the ring's border — the interior was covered by a previous iteration.
				if (Ring > 0 && FMath::Abs(X - Centre.X) != Ring && FMath::Abs(Y - Centre.Y) != Ring)
				{
					continue;
				}

				const TArray<FSegmentRef>* Cell = Grid.Find(FIntPoint(X, Y));
				if (!Cell)
				{
					continue;
				}

				for (const FSegmentRef& Ref : *Cell)
				{
					// A segment spans several cells, so the same one arrives repeatedly.
					bool bAlreadyVisited = false;
					Visited.Add(Ref.LaneIndex * 1000003 + Ref.PointIndex, &bAlreadyVisited);
					if (bAlreadyVisited)
					{
						continue;
					}

					const FLane& Lane = Lanes[Ref.LaneIndex];
					const FVector& P0 = Lane.Positions[Ref.PointIndex];
					const FVector& P1 = Lane.Positions[Ref.PointIndex + 1];

					const FVector2D A(P0);
					const FVector2D B(P1);
					const double T = ProjectorLocal::ClosestParam2D(A, B, Query);
					const FVector2D C = FMath::Lerp(A, B, T);

					FCandidate Candidate;
					Candidate.LaneIndex = Ref.LaneIndex;
					// Lerping the STORED offsets works in either direction, and it has to: a lane's points
					// run along traffic, so SOffset DESCENDS on a lane opposing the spline.
					Candidate.S     = FMath::Lerp(Lane.SOffsets[Ref.PointIndex], Lane.SOffsets[Ref.PointIndex + 1], T);
					Candidate.Width = FMath::Lerp(Lane.Widths[Ref.PointIndex],   Lane.Widths[Ref.PointIndex + 1],   T);
					Candidate.Z     = FMath::Lerp(P0.Z, P1.Z, T);
					Candidate.Rotation = FQuat::Slerp(Lane.Quats[Ref.PointIndex], Lane.Quats[Ref.PointIndex + 1], T);

					const FVector2D Direction = (B - A).GetSafeNormal();
					Candidate.R = ProjectorLocal::SignedLateral(Direction, Query - C);

					// THE DISTANCE TO THE SEGMENT, NOT |R| -- and the difference only shows up where the
					// projection CLAMPS. Past a segment's end, C is its endpoint and Query - C points along the
					// segment, so its lateral component is zero: the segment then reported distance 0 and
					// claimed to contain a point hundreds of centimetres beyond itself. Since a segment is
					// registered in every grid cell it spans, the previous segment sits in the query's own cell
					// and, being visited first, won the tie -- so a point BETWEEN two stations came back with the
					// S of the station behind it.
					//
					// MetaRoad.Projector.RoundTrip could not see this: it probes lane points, and AT a station
					// both adjacent segments clamp to that same station and agree on S. The error exists only
					// between them, which is exactly where a curb cut lives (~150 cm against 500 cm stations) --
					// found by MetaRoad.Snapshot.CurbCutSurvivesTheBuild, which asked about a ramp at S 1330 and
					// was answered S 1000.
					Candidate.Distance = FVector2D::Distance(Query, C);
					Candidate.Outside = Candidate.Distance - Candidate.Width * 0.5;

					if (Candidate.Outside <= 0.0 && Candidate.Width > UE_KINDA_SMALL_NUMBER)
					{
						// Containment, not proximity. The nearest CENTRE line is the wrong rule: a point at
						// the outer edge of a 375 cm driving lane is ~187 cm from its centre and can easily
						// be nearer the centre of a 200 cm sidewalk beside it, which would resolve the prop
						// onto the pavement. Among lanes that genuinely contain the point — junction polygons
						// do overlap — the most CENTRAL one wins.
						// THE BUILD'S ANSWER BEATS THE TIE-BREAK. Among lanes that contain the point, "most
						// central" is a reasonable GUESS at which one painted the ground; the surface channel
						// is not a guess -- it records the polygon that actually won this triangle, priority
						// sort and first-writer-wins included. A negative ratio sits below every real one, so
						// the owner wins without a second comparison path to keep in step.
						//
						// Only ever among CONTAINING lanes: an owner that does not contain the point never
						// reaches here, so this can sharpen the answer and cannot invent one.
						//
						// OPT-IN (SetLaneFromSurface). Not because the owner is doubtful, but because it is a
						// DIFFERENT answer to a question that already had a defensible one, on about a tenth
						// of a junction's surface — and content keys off the lane index. See the setter.
						const bool bIsOwner = bLaneFromSurface &&
							(OwnerLaneIndex != INDEX_NONE && Ref.LaneIndex == OwnerLaneIndex);
						const double Ratio = bIsOwner ? -1.0 : Candidate.Distance / (Candidate.Width * 0.5);
						if (Ratio < BestInsideRatio)
						{
							BestInsideRatio = Ratio;
							BestInside = Candidate;
							bFoundInsideThisRing = true;
						}
					}

					if (Candidate.Outside < BestOutside)
					{
						BestOutside = Candidate.Outside;
						BestNearest = Candidate;
					}
				}
			}
		}

		if (bFoundInsideThisRing)
		{
			break;
		}
	}

	const bool bInside = (BestInside.LaneIndex != INDEX_NONE);
	const FCandidate& Winner = bInside ? BestInside : BestNearest;

	if (Winner.LaneIndex == INDEX_NONE || (!bInside && BestOutside > MaxDistance))
	{
		return Info;
	}

	const FLane& Lane = Lanes[Winner.LaneIndex];

	Info.bFound = true;
	Info.bInsideLane = bInside;
	Info.ActorReference = Lane.ActorReference;
	Info.SplineRef = Lane.SplineRef;
	Info.SubGroup = Lane.SubGroup;
	Info.SectionIndex = Lane.SectionIndex;
	Info.LaneIndex = Lane.LaneIndex;
	Info.S = Winner.S;
	Info.R = Winner.R;
	Info.Width = Winner.Width;
	Info.ZoneType = Lane.Type;
	Info.ZoneStruct = Lane.ZoneStruct;
	Info.bForward = Lane.bIsForward;
	// ON THE RAMP: this lane, and within the cut's own extent along it. Both halves are needed — a cut
	// belongs to ONE lane, and a pavement on the far side of the road is not ramped because this one is.
	for (const FCurbCut& Cut : CurbCuts)
	{
		if (Cut.LaneIndex == Winner.LaneIndex && FMath::Abs(Winner.S - Cut.SOffset) <= Cut.HalfLength)
		{
			Info.bOnRamp = true;
			break;
		}
	}
	Info.Normal = Winner.Rotation.GetUpVector();

	// ALONG TRAFFIC, matching how Get Road Lane Data spells the same thing for its Fwd column — the two
	// describe one road and must not disagree about which way it runs.
	Info.Forward = Lane.bIsForward
		? Winner.Rotation.GetForwardVector()
		: -Winner.Rotation.GetForwardVector();
	Info.Distance2D = Winner.Distance;

	// 0 at the inner edge, 1 at the outer — the same Alpha the authoring model uses, so a value from here
	// means what it means everywhere else. OuterSign is what the per-lane probe resolved.
	Info.Alpha = (Winner.Width > UE_KINDA_SMALL_NUMBER)
		? 0.5 + (Winner.R * Lane.OuterSign) / Winner.Width
		: 0.5;

	// Height BLENDED ACROSS THE LANE from its three chains, not read off the centre line.
	//
	// The surface tilts laterally — the cross-section gutter drops the driving edge by tens of centimetres,
	// superelevation banks the whole lane — and the centre line knows none of it. A point at the kerb would
	// otherwise be handed the height of the middle of the road: wrong by exactly the amount the gutter is
	// deep, and wrong in the direction that buries a prop.
	//
	// Piecewise through the three samples rather than a straight inner-to-outer lerp, because the profile is
	// curved (Exponent on the cross section) and the centre is a real sample, not a midpoint. Alpha is
	// CLAMPED: outside the lane the extrapolation would run away, and the nearest edge is the honest answer.
	//
	// ALL OF THAT IS THE FALLBACK. When the road was built with the base-mesh channel on, the height comes
	// from the surface itself, barycentric in the triangle under the point — exact, and defined everywhere
	// the road is paved rather than only where a lane covers. The chain blend below is what answers when the
	// channel is off, which is the default; it is right on a lane and approximate anywhere else.
	// Already sampled above, before any lane was chosen — bOnEmittedSurface IS "the exact height is known",
	// and re-walking the grid here would be both a second cost and a second source of truth for it.
	if (Info.bOnEmittedSurface)
	{
		Info.SurfaceZ = SurfaceZFromSample;
	}
	else
	{
		Info.SurfaceZ = Winner.Z;

		double InnerZ = 0.0;
		double OuterZ = 0.0;
		if (ProjectorLocal::SampleChainZ(Lane.InnerBorder, Query, InnerZ) &&
			ProjectorLocal::SampleChainZ(Lane.OuterBorder, Query, OuterZ))
		{
			const double A = FMath::Clamp(Info.Alpha, 0.0, 1.0);
			Info.SurfaceZ = (A <= 0.5)
				? FMath::Lerp(InnerZ, Winner.Z, A * 2.0)
				: FMath::Lerp(Winner.Z, OuterZ, (A - 0.5) * 2.0);
		}
	}

	// The zone can change ALONG the lane (the RoadZone attribute), and that override is the answer to "what
	// kind of surface is here" — the lane's own type is only the fallback before the first span.
	for (const FRoadSnapshotZoneSpan& Span : Lanes[Winner.LaneIndex].ZoneSpans)
	{
		if (Winner.S >= Span.S0 && Winner.S < Span.S1)
		{
			Info.ZoneType = Span.ZoneType;
			break;
		}
	}

	return Info;
}

} // namespace MetaRoad
