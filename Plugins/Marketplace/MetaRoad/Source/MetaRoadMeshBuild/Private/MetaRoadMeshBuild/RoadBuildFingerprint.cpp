/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadBuildFingerprint.h"

#include "MetaRoadModule.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "RoadSnapshot.h"

#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAttributeSet.h"
#include "Materials/MaterialInterface.h"

using namespace MetaRoad;
using namespace UE::Geometry;

static TAutoConsoleVariable<int32> CVarBuildFingerprint(
	TEXT("meta.road.BuildFingerprint"),
	0,
	TEXT("Log a hash of every finished MetaRoad build -- the base mesh, and each layer mesh as it lands.\n")
	TEXT("Off by default. Turn it on to settle 'did this change anything?' with a number: rebuild the same\n")
	TEXT("road before and after, and compare, instead of comparing screenshots."),
	ECVF_Default);

namespace
{

constexpr uint64 FnvOffsetBasis = 0xcbf29ce484222325ull;
constexpr uint64 FnvPrime       = 0x00000100000001b3ull;

/** FNV-1a spelled out rather than GetTypeHash(): this number is compared across rebuilds of the plugin and
 *  potentially across engine versions, and GetTypeHash's implementation is free to change under us. */
FORCEINLINE void Feed(uint64& H, uint64 Value)
{
	for (int32 Byte = 0; Byte < 8; ++Byte)
	{
		H ^= (Value >> (Byte * 8)) & 0xffull;
		H *= FnvPrime;
	}
}

/**
 * Quantise, then hash.
 *
 * The build should be bit-exact from one run to the next, so raw bits would do -- but a refactor may
 * legitimately re-associate an arithmetic expression without moving any geometry, and 0.1 micron sits far
 * below anything a road cares about while staying far above that noise. A difference this misses is one no
 * screenshot could have shown either.
 *
 * A non-finite value hashes to a fixed marker rather than trapping on the cast, and deliberately to a
 * conspicuous one: a NaN reaching a vertex is exactly what this is here to catch.
 */
FORCEINLINE void FeedReal(uint64& H, double Value)
{
	if (!FMath::IsFinite(Value)) { Feed(H, 0x7FF8000000000000ull); return; }
	Feed(H, static_cast<uint64>(static_cast<int64>(FMath::RoundToDouble(Value * 10000.0))));
}

/**
 * The SAME double, unquantised -- every bit of it.
 *
 * FeedReal's 1e-4 rounding is right for comparing meshes, but it is far coarser than the arithmetic that
 * decides them: road coordinates are centimetres of magnitude 1e4..1e6, where a double still resolves about
 * 1e-10 cm, and FDelaunay2 picks every triangle with exact predicates over the full 53-bit mantissa. So two
 * builds can agree to within a micron -- an identical FeedReal hash -- and still hand the triangulator
 * different numbers. Use this where the question is "were these bit-identical", not "is this the same road".
 */
FORCEINLINE void FeedRealExact(uint64& H, double Value)
{
	uint64 Bits;
	FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
	// -0.0 and +0.0 compare equal but differ in bits; normalise so a sign flip on zero is not a false alarm.
	if (Bits == 0x8000000000000000ull) { Bits = 0; }
	Feed(H, Bits);
}

FORCEINLINE void FeedInt(uint64& H, int32 Value) { Feed(H, uint64(uint32(Value))); }

FORCEINLINE void FeedVector(uint64& H, const FVector& V)
{
	FeedReal(H, V.X); FeedReal(H, V.Y); FeedReal(H, V.Z);
}

/**
 * Hash an FName BY ITS CHARACTERS, never by GetTypeHash.
 *
 * An FName's hash derives from its entry in the global name table, and that table is filled in registration
 * order -- so the same name gets a different number depending on what else the editor happened to load first.
 * Hashing it would make the fingerprint differ between two runs that built identical geometry, which is the
 * one failure mode that would render this whole file useless.
 */
FORCEINLINE void FeedName(uint64& H, const FName& Name)
{
	const FString Text = Name.ToString();
	for (const TCHAR Ch : Text) { Feed(H, uint64(uint32(Ch))); }
	Feed(H, uint64(uint32(Text.Len())));
}

/**
 * Two hashes over the same elements, and the pair is the point.
 *
 * Sequential is the strong one: it moves if anything moves, order included -- and order is load-bearing here,
 * because the claim order decides material slot order and colour element numbering.
 *
 * Commutative is the diagnostic: Sequential drifting while Commutative holds means the content is identical
 * and only the ORDER moved, which turns "the hash changed" from the end of an investigation into the start of
 * one. Summed rather than XORed: XOR cancels duplicates, and a pair of identical elements is worth noticing.
 *
 * FOR THAT TO WORK the caller must NOT fold an element's array slot into its hash -- doing so makes every
 * element's hash move under a permutation, and the sum with it, so the diagnostic silently reports "content
 * changed" for a pure reorder. It said exactly that here for a while. Fold in the element's own stable
 * IDENTITY (a VID, an EID) where it has one, and nothing where it does not (a triangle, a polygon: their
 * position in the array IS the thing being tested).
 */
struct FDualHash
{
	uint64 Sequential = FnvOffsetBasis;
	uint64 Commutative = 0;
	int32  Count = 0;

	void Add(uint64 ElementHash)
	{
		Feed(Sequential, ElementHash);
		Commutative += ElementHash;
		++Count;
	}
};

FString Format(const TCHAR* Label, const FDualHash& H)
{
	return FString::Printf(TEXT("%s %d/%016llx/%016llx"), Label, H.Count, H.Sequential, H.Commutative);
}

} // namespace

void BuildFingerprint::FeedArrangementSample(FRoadTriangulationData& Data, const FVector2D& Point)
{
	if (!IsEnabled()) { return; }

	uint64 H = FnvOffsetBasis;
	FeedRealExact(H, Point.X);
	FeedRealExact(H, Point.Y);

	Feed(Data.SampleDigestSequential, H);
	Data.SampleDigestCommutative += H;   // order-blind half, same reasoning as FDualHash
	++Data.SampleDigestCount;
}

bool BuildFingerprint::IsEnabled()
{
	return CVarBuildFingerprint.GetValueOnAnyThread() != 0;
}

void BuildFingerprint::LogBaseMesh(const FRoadTriangulationData& Data)
{
	if (!IsEnabled()) { return; }

	FDualHash Inputs, GraphV, GraphVx, GraphE, Verts, Tris, Polys;

	// Not accumulated here -- the contours are handed to the arrangement during the polygon constructors, long
	// before this runs, so the digest was filled as they went. Presented as a column so it reads in pipeline
	// order alongside the rest: inputs -> samples -> graph -> triangles.
	FDualHash Samples;
	Samples.Sequential = Data.SampleDigestSequential;
	Samples.Commutative = Data.SampleDigestCommutative;
	Samples.Count = Data.SampleDigestCount;

	// STAGE 1 -- the gathered input GEOMETRY, in the order the build received it.
	// Split out because Data.Inputs.Splines comes from AActor::GetComponents, whose order is not contractually
	// stable; if it moved, every VID downstream would be assigned differently and the whole rest of the
	// fingerprint would differ for a reason that has nothing to do with the geometry.
	//
	// The control points, NOT the component's name. These are POOLED CLONES (FRoadSplineEditorComponentPool
	// hands them out via NewObject with an auto-generated name), so their FName depends on how many clones the
	// process has already made -- hashing it made this column report a difference between two runs of the same
	// road purely because other roads had been built in between, which is the opposite of what it is for.
	for (int32 i = 0; i < Data.Inputs.Splines.Num(); ++i)
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, i);
		if (const URoadSplineEditorComponent* S = Data.Inputs.Splines[i].Get())
		{
			const int32 NumPoints = S->GetNumberOfSplinePoints();
			FeedInt(H, NumPoints);
			FeedInt(H, S->IsClosedLoop() ? 1 : 0);
			// EXACT bits, not FeedReal. graphVx established that the coordinates reaching the triangulator drift
			// below the 1e-4 quantisation between a fresh process and one that has already built other roads;
			// this column is what says whether that drift is already present in what the POOLED CLONE delivers,
			// or is manufactured later, inside the build. A quantised hash here could not tell the two apart.
			for (int32 P = 0; P < NumPoints; ++P)
			{
				const FVector L = S->GetLocationAtSplinePoint(P, ESplineCoordinateSpace::Local);
				FeedRealExact(H, L.X); FeedRealExact(H, L.Y); FeedRealExact(H, L.Z);
				const FVector Arrive = S->GetArriveTangentAtSplinePoint(P, ESplineCoordinateSpace::Local);
				const FVector Leave  = S->GetLeaveTangentAtSplinePoint(P, ESplineCoordinateSpace::Local);
				FeedRealExact(H, Arrive.X); FeedRealExact(H, Arrive.Y); FeedRealExact(H, Arrive.Z);
				FeedRealExact(H, Leave.X);  FeedRealExact(H, Leave.Y);  FeedRealExact(H, Leave.Z);
			}
			// The reparam table too: ConvertSplineToPolyline samples through it, so a clone whose table was
			// rebuilt differently produces different samples from identical control points.
			FeedRealExact(H, S->GetSplineLength());
			FeedInt(H, S->GetRoadLayout().Sections.Num());
		}
		Inputs.Add(H);
	}

	// STAGE 2 -- the planar graph, which is what the triangulation actually consumes (MakeDelaunay2 reads
	// Graph.GetVertex, never Vertices3d). If this matches but Tris does not, the triangulator is the variable;
	// if this differs, the arrangement was already built differently and the triangulator is innocent.
	if (Data.HasArrangement())
	{
		const FDynamicGraph2d& Graph = Data.GetGraph();
		for (int32 VID = 0; VID < Graph.MaxVertexID(); ++VID)
		{
			if (!Graph.IsVertex(VID)) { continue; }
			uint64 H = FnvOffsetBasis;
			FeedInt(H, VID);
			const FVector2d P = Graph.GetVertex(VID);
			FeedReal(H, P.X); FeedReal(H, P.Y);
			GraphV.Add(H);

			// The SAME vertices, unquantised. graphV answers "is this the same road"; graphVx answers "are
			// these the same numbers" -- and only the second is the question the triangulator asks, because
			// its exact predicates see the whole mantissa. Two builds agreeing on graphV while graphVx moves
			// means sub-micron drift upstream, and the triangulator is then innocent of the difference in tris.
			uint64 HX = FnvOffsetBasis;
			FeedInt(HX, VID);
			FeedRealExact(HX, P.X); FeedRealExact(HX, P.Y);
			GraphVx.Add(HX);
		}
		for (const int32 EID : Graph.EdgeIndices())
		{
			const FDynamicGraph2d::FEdge E = Graph.GetEdgeCopy(EID);
			uint64 H = FnvOffsetBasis;
			FeedInt(H, EID);
			FeedInt(H, E.A); FeedInt(H, E.B); FeedInt(H, E.Group);
			GraphE.Add(H);
		}
	}

	for (int32 VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		const FArrangementVertex3d& V = Data.Vertices3d[VID];
		uint64 H = FnvOffsetBasis;
		FeedInt(H, VID);
		FeedVector(H, V.Vertex);
		FeedVector(H, V.Normal);
		FeedReal(H, V.HeightScale);
		FeedReal(H, V.ProfileDrop);
		// Fed even though it is already inside V.Vertex.Z: the point of a separate channel is that Snap to
		// Ground and the smoothing take Z apart and put it back, so a fingerprint that only saw the sum could
		// not tell a lost displacement from a moved surface.
		FeedReal(H, V.NoiseOffset);
		// Infos is keyed by POINTER, so its iteration order is address-dependent and cannot be hashed. The
		// count still catches a vertex gaining or losing an owner, which is the failure that matters here --
		// "Mesh is broken" is precisely the >= 1 owner per vertex rule.
		FeedInt(H, V.Infos.Num());
		Verts.Add(H);
	}

	for (int32 Index = 0; Index < Data.Triangles.Num(); ++Index)
	{
		const FIndex3i& T = Data.Triangles[Index];
		uint64 H = FnvOffsetBasis;
		// NO Index here: a triangle's identity is its three vertices, and its slot is exactly what the
		// commutative half is supposed to be blind to. Sequential still sees a reorder, because it folds the
		// elements in order.
		FeedInt(H, T.A); FeedInt(H, T.B); FeedInt(H, T.C);
		Tris.Add(H);
	}

	for (int32 Index = 0; Index < Data.Polygons.Num(); ++Index)
	{
		const FProceduralPolygon& Poly = *Data.Polygons[Index];
		uint64 H = FnvOffsetBasis;
		// No Index -- see the note on Triangles. GetObjectIndex() below is the polygon's own stable identity.
		FeedInt(H, int32(Poly.GetType()));
		FeedInt(H, Poly.GetObjectIndex());
		FeedReal(H, Poly.GetMaterialPriority());
		// The claim SEQUENCE, not just its length: first-writer-wins makes the order the thing that decides
		// which polygon actually paints a triangle two of them both claim.
		for (const int TID : Poly.TrianglesIDs) { FeedInt(H, TID); }
		FeedInt(H, Poly.Boundary.Num());
		FeedInt(H, Poly.Holes.Num());
		Polys.Add(H);
	}

	// Printed in PIPELINE ORDER, so the first column that moves names the stage that introduced the variation:
	//   inputs -> graphV -> graphE -> tris -> verts -> polys
	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad fingerprint: base -- %s | %s | %s | %s | %s | %s | %s | %s"),
		*Format(TEXT("inputs"), Inputs), *Format(TEXT("samples"), Samples),
		*Format(TEXT("graphV"), GraphV), *Format(TEXT("graphVx"), GraphVx),
		*Format(TEXT("graphE"), GraphE),
		*Format(TEXT("tris"), Tris), *Format(TEXT("verts"), Verts), *Format(TEXT("polys"), Polys));
}

void BuildFingerprint::LogLayerMesh(const TCHAR* LayerName, const FDynamicMesh3& Mesh,
                                    const TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>>& MaterialSlots)
{
	if (!IsEnabled()) { return; }

	FDualHash Verts, Tris, Slots;

	for (const int32 VID : Mesh.VertexIndicesItr())
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, VID);
		const FVector3d P = Mesh.GetVertex(VID);
		FeedReal(H, P.X); FeedReal(H, P.Y); FeedReal(H, P.Z);
		Verts.Add(H);
	}

	const FDynamicMeshAttributeSet* Attrs = Mesh.HasAttributes() ? Mesh.Attributes() : nullptr;
	const FDynamicMeshMaterialAttribute* MaterialID = (Attrs && Attrs->HasMaterialID()) ? Attrs->GetMaterialID() : nullptr;
	const FDynamicMeshColorOverlay* Colors = (Attrs && Attrs->HasPrimaryColors()) ? Attrs->PrimaryColors() : nullptr;
	const int32 NumUVLayers = Attrs ? Attrs->NumUVLayers() : 0;

	for (const int32 TID : Mesh.TriangleIndicesItr())
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, TID);

		const FIndex3i T = Mesh.GetTriangle(TID);
		FeedInt(H, T.A); FeedInt(H, T.B); FeedInt(H, T.C);

		if (Mesh.HasTriangleGroups()) { FeedInt(H, Mesh.GetTriangleGroup(TID)); }
		if (MaterialID) { FeedInt(H, MaterialID->GetValue(TID)); }

		// UVs and colours are read THROUGH the overlay at each corner, never by element id: the ids are an
		// allocation detail a legitimate refactor may renumber, so hashing them would report a difference
		// where the rendered result is identical. What is hashed is what is drawn.
		for (int32 Layer = 0; Layer < NumUVLayers; ++Layer)
		{
			const FDynamicMeshUVOverlay* UV = Attrs->GetUVLayer(Layer);
			if (!UV || !UV->IsSetTriangle(TID)) { continue; }
			const FIndex3i Elements = UV->GetTriangle(TID);
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const FVector2f Value = UV->GetElement(Elements[Corner]);
				FeedReal(H, Value.X); FeedReal(H, Value.Y);
			}
		}

		if (Colors && Colors->IsSetTriangle(TID))
		{
			const FIndex3i Elements = Colors->GetTriangle(TID);
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const FVector4f C = Colors->GetElement(Elements[Corner]);
				FeedReal(H, C.X); FeedReal(H, C.Y); FeedReal(H, C.Z); FeedReal(H, C.W);
			}
		}

		Tris.Add(H);
	}

	for (int32 Index = 0; Index < MaterialSlots.Num(); ++Index)
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, Index);
		// The slot NAME only. The resolved UMaterialInterface depends on what the project has assigned, so
		// hashing it would make two machines building identical geometry disagree.
		FeedName(H, MaterialSlots[Index].Key);
		Slots.Add(H);
	}

	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad fingerprint: %s -- %s | %s | %s"),
		LayerName, *Format(TEXT("verts"), Verts), *Format(TEXT("tris"), Tris), *Format(TEXT("slots"), Slots));
}

FString BuildFingerprint::DescribeSnapshot(const FRoadSnapshotScope& Scope)
{
	FDualHash ScopeH, Lanes, Points, Borders, Contours, Cuts, Verts, Tris, Zones, Owners, Lift;

	// The scope's own frame, as ONE element. Every position below is scope-local, so an actor that moved
	// rebuilds to identical local floats and a different Origin: without this column the whole line would
	// hold while every world position the snapshot resolves to had shifted.
	{
		uint64 H = FnvOffsetBasis;
		FeedName(H, Scope.SubGroup);
		FeedVector(H, Scope.Origin);
		FeedVector(H, Scope.Bounds.Min);
		FeedVector(H, Scope.Bounds.Max);
		FeedInt(H, int32(Scope.BaseMesh.Residency));
		ScopeH.Add(H);
	}

	for (int32 SplineIndex = 0; SplineIndex < Scope.Splines.Num(); ++SplineIndex)
	{
		const FRoadSnapshotSpline& Spline = Scope.Splines[SplineIndex];
		for (int32 SectionIndex = 0; SectionIndex < Spline.Sections.Num(); ++SectionIndex)
		{
			const FRoadSnapshotSection& Section = Spline.Sections[SectionIndex];

			// The plugin's signed convention, so the identity folded below is the one the rest of the codebase
			// names a lane by: > 0 right of the reference line, < 0 left.
			auto FeedLane = [&](const FRoadSnapshotLane& Lane, int32 LaneIndex)
			{
				uint64 H = FnvOffsetBasis;
				FeedInt(H, SplineIndex);
				FeedInt(H, SectionIndex);
				FeedInt(H, LaneIndex);
				FeedName(H, Lane.Type.GetName());
				// The struct's NAME, not the pointer: a UScriptStruct address is a load-order detail.
				FeedName(H, Lane.ZoneStruct ? Lane.ZoneStruct->GetFName() : NAME_None);
				FeedInt(H, Lane.bIsForward ? 1 : 0);
				Feed(H, uint64(Lane.ZoneTags.GetValue()));
				FeedInt(H, Lane.BoundaryIndex);
				for (const FRoadSnapshotZoneSpan& Span : Lane.ZoneSpans)
				{
					FeedReal(H, Span.S0);
					FeedReal(H, Span.S1);
					FeedName(H, Span.ZoneType.GetName());
				}
				Lanes.Add(H);

				// NO index folded into a point: its slot in the array IS what is being tested (the order is
				// the direction of travel), exactly as for a triangle in the base line.
				for (const FRoadSnapshotPoint& P : Lane.Points)
				{
					uint64 PH = FnvOffsetBasis;
					FeedReal(PH, P.Quat.X); FeedReal(PH, P.Quat.Y); FeedReal(PH, P.Quat.Z); FeedReal(PH, P.Quat.W);
					FeedReal(PH, P.Position.X); FeedReal(PH, P.Position.Y); FeedReal(PH, P.Position.Z);
					FeedReal(PH, P.SOffset);
					FeedReal(PH, P.Width);
					FeedReal(PH, P.HeightOffset);
					Points.Add(PH);
				}

				// The VID is the entry's stable identity, so it IS folded; the lift rides beside it because it
				// is stored per ENTRY rather than per vertex — the row along a kerb belongs to two chains with
				// two different, both correct, values.
				auto FeedBorder = [&](const TArray<int32>& Chain, const TArray<float>& ChainLift)
				{
					for (int32 i = 0; i < Chain.Num(); ++i)
					{
						uint64 BH = FnvOffsetBasis;
						FeedInt(BH, Chain[i]);
						FeedReal(BH, ChainLift.IsValidIndex(i) ? ChainLift[i] : 0.0f);
						Borders.Add(BH);
					}
				};
				FeedBorder(Lane.InnerBorder, Lane.InnerBorderLift);
				FeedBorder(Lane.OuterBorder, Lane.OuterBorderLift);
			};

			for (int32 i = 0; i < Section.LeftLanes.Num(); ++i)  { FeedLane(Section.LeftLanes[i],  -(i + 1)); }
			for (int32 i = 0; i < Section.RightLanes.Num(); ++i) { FeedLane(Section.RightLanes[i],   i + 1); }
		}
	}

	for (const FRoadSnapshotBoundary& Boundary : Scope.Boundaries)
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, Boundary.bIsHole ? 1 : 0);
		FeedInt(H, Boundary.ParentIndex);
		for (const int32 VID : Boundary.VertexIDs) { FeedInt(H, VID); }
		Contours.Add(H);
	}

	// The dropped kerbs, in the order they were captured — ring hosts first, then the lane hosts. NO index is
	// folded, for the same reason as a triangle: a cut has no identity apart from where it sits on the road, so
	// its slot in the array IS what the sequential half is testing.
	for (const FRoadSnapshotCurbCut& Cut : Scope.CurbCuts)
	{
		uint64 H = FnvOffsetBasis;
		FeedReal(H, Cut.Location.X); FeedReal(H, Cut.Location.Y); FeedReal(H, Cut.Location.Z);
		FeedReal(H, Cut.SOffset);
		FeedReal(H, Cut.HalfLength);
		FeedInt(H, Cut.SplineIndex);
		FeedInt(H, Cut.SectionIndex);
		FeedInt(H, Cut.LaneIndex);
		Cuts.Add(H);
	}

	const FRoadSnapshotBaseMesh& Mesh = Scope.BaseMesh;

	for (int32 VID = 0; VID < Mesh.Vertices.Num(); ++VID)
	{
		uint64 H = FnvOffsetBasis;
		FeedInt(H, VID);
		const FVector3f& P = Mesh.Vertices[VID];
		FeedReal(H, P.X); FeedReal(H, P.Y); FeedReal(H, P.Z);
		// The pre-snap Z rides with the vertex it belongs to: it is the landscape fit's input, and a change to
		// it moves no rendered geometry at all, so nothing else in this line would notice.
		if (Mesh.PreSnapZ.IsValidIndex(VID)) { FeedReal(H, Mesh.PreSnapZ[VID]); }
		Verts.Add(H);
	}

	// Read through NumTriangles()/GetTriangle() rather than either array: exactly one encoding is populated,
	// and which one is a property of the vertex count rather than of the road.
	const int32 NumTris = Mesh.NumTriangles();
	for (int32 TID = 0; TID < NumTris; ++TID)
	{
		const FIntVector T = Mesh.GetTriangle(TID);
		uint64 H = FnvOffsetBasis;
		FeedInt(H, T.X); FeedInt(H, T.Y); FeedInt(H, T.Z);
		Tris.Add(H);

		// The zone as a NAME. Hashing the slot would report a difference for a table permutation that every
		// consumer is blind to; the name is what a consumer actually reads.
		uint64 ZH = FnvOffsetBasis;
		FeedInt(ZH, TID);
		const uint8 Slot = Mesh.TriangleZones.IsValidIndex(TID) ? Mesh.TriangleZones[TID] : FRoadSnapshotBaseMesh::NotEmitted;
		FeedName(ZH, Mesh.Zones.IsValidIndex(Slot) ? Mesh.Zones[Slot].GetName() : NAME_None);
		Zones.Add(ZH);

		// The claim WINNER, by what it names rather than by its slot -- the table is de-duplicated as it
		// fills, so a slot number is an ordering detail while (kind, spline, section, lane) is the answer.
		// Skipped entirely when the channel is absent, so a count of 0 means "this build did not record
		// owners" rather than "nothing was owned".
		if (const FRoadSnapshotOwner* Owner = Mesh.OwnerOf(TID))
		{
			uint64 OH = FnvOffsetBasis;
			FeedInt(OH, TID);
			FeedInt(OH, int32(Owner->Kind));
			FeedInt(OH, Owner->SplineIndex);
			FeedInt(OH, Owner->SectionIndex);
			FeedInt(OH, Owner->LaneIndex);
			Owners.Add(OH);
		}
	}

	// EMPTY means "no lift channel", and that is why this loop is guarded rather than writing zeros: a count of
	// 0 says the road carries no kerb anywhere, which is a different fact from a kerb of height zero.
	if (!Mesh.VertexLift.IsEmpty())
	{
		// The centroid, so one number per triangle covers both halves of the channel — the mask through
		// IsLifted and the values through LiftAt, which is the pair the type says to read it with.
		const FVector Centroid(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);
		for (int32 TID = 0; TID < NumTris; ++TID)
		{
			uint64 H = FnvOffsetBasis;
			FeedInt(H, TID);
			FeedInt(H, Mesh.IsLifted(TID) ? 1 : 0);
			FeedReal(H, Mesh.LiftAt(TID, Centroid));
			Lift.Add(H);
		}
	}

	return FString::Printf(TEXT("%s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s"),
		*Format(TEXT("scope"), ScopeH), *Format(TEXT("lanes"), Lanes), *Format(TEXT("points"), Points),
		*Format(TEXT("borders"), Borders), *Format(TEXT("contours"), Contours), *Format(TEXT("cuts"), Cuts),
		*Format(TEXT("verts"), Verts), *Format(TEXT("tris"), Tris),
		*Format(TEXT("zones"), Zones), *Format(TEXT("owners"), Owners), *Format(TEXT("lift"), Lift));
}

void BuildFingerprint::LogSnapshot(const FRoadSnapshotScope& Scope)
{
	if (!IsEnabled()) { return; }

	UE_LOG(LogMetaRoad, Log, TEXT("MetaRoad fingerprint: snapshot '%s' -- %s"),
		*Scope.SubGroup.ToString(), *DescribeSnapshot(Scope));
}
