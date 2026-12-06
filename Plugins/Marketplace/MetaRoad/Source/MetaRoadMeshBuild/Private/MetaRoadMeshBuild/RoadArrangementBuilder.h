/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h" // FLineInfo, IRoadConstraintSink
#include "MetaRoadMeshBuild/ArrangementMatch.h"  // ArrangementMatch::FParams (FRoadCompletionSink::TagMatchedPath)

struct FRoadPolygonData;

namespace MetaRoad
{
	struct FRoadTriangulationData;
	struct FRoadCurbCutSite;
	class FRoadVertexTable;

/**
 * FRoadArrangementBuilder -- the OPEN phase of the build, expressed as a lifetime.
 *
 * PRIVATE, and this file is why the Public/Private line was worth redrawing at all. The whole design below is
 * an argument that a builder exists ONLY inside a lexical scope in FRoadTriangulationOp::CalculateResult and
 * that a polygon receives one as a ctor PARAMETER, never as a member -- while Public/ was simultaneously
 * advertising the type to any module that cared to hold one. Nothing outside this module ever did.
 *
 * WHAT IT REPLACES. The rule "everything is inserted before Vertices3d is sized" was expressed by the fact
 * that the code lived in a polygon CONSTRUCTOR -- which is how a 203-line constructor came about: the
 * constructor was standing in for a phase marker. It could not be moved out, because a polygon reached the
 * arrangement through a public non-const reference to the whole build (FProceduralPolygon::Owner), and there
 * was nowhere else for the write to go.
 *
 * Now there is. Inserting requires holding a builder; a builder exists only inside the arrange stages of
 * FRoadTriangulationOp::CalculateResult, as a local in a lexical scope; and Close() -- which is what sizes the
 * vertex table -- ends it. After Close() there is nowhere to insert: the restriction is not documented, it is
 * inexpressible. That is what lets FProceduralPolygon::Owner finally be `const`.
 *
 * A polygon receives the builder as a PARAMETER, never as a member, so it cannot insert after its own
 * construction has finished.
 *
 * The reach-through this type could not originally close -- FRoadTriangulationData::Arrangement was a public
 * TUniquePtr, whose const operator-> hands back a NON-const FArrangement2d* -- is closed now: the field is
 * private and this class is one of the three friends allowed to write it, one per phase. See the friend list at
 * the bottom of FRoadTriangulationData for what that makes impossible.
 */
class METAROADMESHBUILD_API FRoadArrangementBuilder : public IRoadConstraintSink
{
public:
	/**
	 * CREATES the arrangement (bounds hint from Data.Bounds, which Initialize has finished by now) and sets
	 * VertexSnapTol -- both moved verbatim out of BuildStages::Initialize, where they ran because no phase type
	 * existed yet. The lifetime is total now: before this constructor there is nothing to write to, and after
	 * Close() there is nowhere to write.
	 *
	 * VertexSnapTol arrives as an argument rather than being poked into the field afterwards, because every
	 * later use of it is a read.
	 */
	FRoadArrangementBuilder(FRoadTriangulationData& InData, double VertexSnapTol);

	/** Closes the phase if a stage bailed out before doing so. Close() is idempotent, so the explicit call at
	 *  the end of the arrange scope stays the one that reads as intentional. */
	virtual ~FRoadArrangementBuilder();

	FRoadArrangementBuilder(const FRoadArrangementBuilder&) = delete;
	FRoadArrangementBuilder& operator=(const FRoadArrangementBuilder&) = delete;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ The three insertion primitives. Moved here verbatim from FProceduralPolygon, the sample-digest feed
	//~ included -- that feed is part of the build fingerprint's `samples` column, so it must not drift.

	/** Insert an OPEN polyline (segments [i,i+1]); returns {PID, VID_A=first, VID_B=last} (VID_B=-1 for a 2-point loop). */
	FLineInfo InsertPolyline(const TArray<FVector2D>& Points, int GID);

	/** Insert a CLOSED ring (segments [i,(i+1)%N], so the wrap is included); returns a loop FLineInfo (VID_A==VID_B).
	 *  Optional SkipSeg (indexed like Points) omits segments whose start index is set -- used by a magnetic fill whose
	 *  matched spans are tagged later instead of inserted. */
	FLineInfo InsertClosedRing(const TArray<FVector2D>& Points, int GID, const TBitArray<>* SkipSeg = nullptr);

	/** One untracked constrained edge (GID = Other, PID = -1) -- the "rung" idiom, and the whole of
	 *  IRoadConstraintSink. A TRACKED edge would get a PID, and FindPolyline recovers a polygon's boundary by
	 *  walking PID chains, so a hook that could insert one would silently divert its host's boundary. */
	virtual void AddConstraintEdge(const FVector2D& A, const FVector2D& B) override;

	/** Records a lane-hosted curb cut for the snapshot -- see IRoadConstraintSink::RecordLaneCurbCut.
	 *  Appends to FRoadTriangulationData::LaneCurbCuts and touches no geometry at all. */
	virtual void RecordLaneCurbCut(const FRoadLaneCurbCutRecord& Record) override;

	//~ ---------------------------------------------------------------------------------------------------------
	//~ Two named exceptions. Neither is equivalent to a primitive above, and both are named here rather than
	//~ left as a raw reach-through so that the polygon layer's contact with the arrangement stays countable.

	/**
	 * A ring inserted as N-1 segments with NO wrap, reported as a loop unconditionally (VID_A == VID_B).
	 * FProceduralPolygon_RoadLoop's only insert.
	 *
	 * NOT InsertPolyline / InsertClosedRing, and deliberately not collapsed into either:
	 *   - the loop runs `i < Num-1` (i.e. it assumes the last point DUPLICATES the first) while the ring's own
	 *     winding computation twenty lines earlier runs `(i + 1) % Num` (i.e. it assumes the opposite). Both
	 *     cannot be right. If the point IS duplicated this is exactly InsertPolyline; if it is not, this misses
	 *     the closing segment while still reporting IsLoop(). Establishing which is a separate job.
	 *   - InsertClosedRing is wrong either way: its %-wrap would add a degenerate segment to a duplicated-point
	 *     array.
	 *   - it does NOT feed the sample digest, so collapsing it would move the fingerprint's `samples` column on
	 *     every road carrying a looped zone -- i.e. destroy the very instrument that would check the collapse.
	 */
	FLineInfo InsertRingAsPolyline(const TArray<FVector2D>& Points, int GID);

	/**
	 * Allocate a polyline id for edges the caller did NOT create.
	 *
	 * A magnetized feature line adds no geometry: ArrangementMatch tags edges the arrangement already has, so
	 * the chain can be recovered by FindPolyline like a welded one. "Allocate an id for edges I did not create"
	 * is a third operation, and this is its name.
	 */
	int32 AllocatePolylineIdForExistingEdges();

	/**
	 * Put a vertex where `Near` wants one by SPLITTING the constrained edge already there — never by inserting a
	 * second edge beside it. Writes the exact resulting position to OutPoint; false = no edge within Radius, and
	 * the caller must then decide whether it has any business adding geometry there at all.
	 *
	 * THIS IS THE ONLY WAY TO ADD A VERTEX TO A SEAM. Two polygons share a boundary by sharing its arrangement
	 * edges, so a vertex that both sides must see has to come from splitting one of those edges: SplitEdge copies
	 * the GID and the PID onto both halves, so every chain recovered through that PID picks the new vertex up, on
	 * both sides, by construction.
	 *
	 * Inserting a near-duplicate instead is the failure this exists to prevent, and it is not hypothetical: a
	 * magnetized fill deliberately inserts NOTHING along a matched span (its own sampled ring is only an
	 * approximation of the real edge), so laying that approximation back over the seam crosses it, splits it at
	 * arbitrary points and leaves each side with vertices the other does not have. `Radius` therefore wants to be
	 * a few centimetres — enough to cover an approximation error, small enough not to reach a different edge.
	 *
	 * A projection landing on an existing vertex returns that vertex and splits nothing: SplitEdgeAtPoint writes
	 * the position blindly, and FDelaunay2 runs with bAutomaticallyFixEdgesToDuplicateVertices = false, so a
	 * coincident pair costs a dropped constraint and a leaking winding fill.
	 */
	bool SplitConstraintNear(const FVector2D& Near, double Radius, FVector2D& OutPoint);

	//~ ---------------------------------------------------------------------------------------------------------

	/**
	 * Surface polygons a lane's PRO Polygon attribute derives while its constructor runs.
	 *
	 * The one mutation of the open phase that is not an arrangement write, and it belongs to the same disease:
	 * the build's working list of fills GROWS during construction. It is here so that FProceduralPolygon::Owner
	 * can be const, and so the growth is visible as a phase operation rather than as `Owner.SurfacePolygons.Append`
	 * buried in a polygon. Order is load-bearing -- gathered fills first, then derived ones in lane order, which
	 * is what fixes FProceduralPolygon_Simple's index and GetObjectIndex().
	 */
	void AddSurfacePolygons(TArray<FRoadPolygonData>&& Fills);

	/**
	 * Register a curb cut as a SCOPE-WIDE site (FRoadTriangulationData::CurbCutSites).
	 *
	 * Here, and not on the completion sink, because the ring a cut is anchored to is the polygon's own authored
	 * geometry — known while it inserts, and the same numbers it carves its contour from. The site is pure data;
	 * nothing reads it until BuildStages::ApplyCurbCuts, long after this phase has closed. Invalid sites (a
	 * degenerate window, zero Depth) are dropped here so the consumer has no error case.
	 */
	void AddCurbCutSite(FRoadCurbCutSite&& Site);

	/** Split constrained edges longer than MaxEdgeLength (MetaRoad::BoundaryConditioner). THE LAST OPERATION
	 *  THAT MAY CHANGE AN EDGE -- which is precisely why it is a method here and not a free call: it has to
	 *  happen while the phase is still open. Returns the number of vertices inserted. */
	int32 ConditionBoundaries(double MaxEdgeLength, int32 MaxNewVertices);

	/** Graded overload: the limit is a function of position, so a boundary near the kerb is split finer than
	 *  one in the middle of the carriageway. See MetaRoad::BoundaryConditioner for how the two ends of an edge
	 *  are combined, and FRoadSizingField for where the sizes come from. */
	int32 ConditionBoundaries(TFunctionRef<double(const UE::Math::TVector2<double>&)> MaxEdgeLengthAt,
	                          int32 MaxNewVertices);

	/** Graded, plus a per-EDGE override for the end caps this scope shares with a neighbouring one, so both
	 *  sides put the same vertices on the shared row. See MetaRoad::BoundaryConditioner::FSeamLimitAt --
	 *  the override REPLACES the field rather than clamping it, because the value is an agreement. */
	int32 ConditionBoundaries(TFunctionRef<double(const UE::Math::TVector2<double>&)> MaxEdgeLengthAt,
	                          TFunctionRef<double(int32)> SeamLimitAt, int32 MaxNewVertices);

	/**
	 * End the open phase: size Vertices3d from the graph (FRoadVertexTable::SyncToGraph).
	 *
	 * THE HUG CONTRACT is established by this call -- index i of the table is the 3D lift of graph vertex i --
	 * and it is why the phase has to end somewhere nameable. Idempotent.
	 */
	void Close();

	/** For the arrange stages' own diagnostics; a polygon reads the arrangement through its const Owner. */
	const FRoadTriangulationData& GetData() const { return Data; }

private:
	FRoadTriangulationData& Data;
	bool bClosed = false;
};

/**
 * FRoadCompletionSink -- what may still be written once the graph is final.
 *
 * The symmetric counterpart of FRoadArrangementBuilder: that one is the open phase, this is what is left after
 * Close(). A polygon's OnCompleteArrangement recovers its boundary from the now-final graph and lifts the
 * vertices it owns into 3D; those are writes, and with a const Owner they need a channel. Reads of the graph
 * need none -- they go through Owner like everything else.
 *
 * Deliberately a pair of references rather than a class: it grants exactly two things and hides nothing, so
 * there is no behaviour for it to own.
 */
struct METAROADMESHBUILD_API FRoadCompletionSink
{
	explicit FRoadCompletionSink(FRoadTriangulationData& InData);

	/** The 3D lift, sized by FRoadArrangementBuilder::Close(). Written through FProceduralPolygon::AddVertexInfo. */
	FRoadVertexTable& Vertices;

	/** Indexed 1:1 with FRoadBuildInputs::FeatureLines; only FProceduralPolygon_FeatureLine publishes into it. */
	TArray<TArray<int32>>& FeatureLinePaths;

	/**
	 * Re-validate a construction-time VID path against the final graph and stamp its edges with PID
	 * (ArrangementMatch::RevalidateAndTagPath). THE COMPLETION PHASE'S ONLY WRITE TO THE ARRANGEMENT.
	 *
	 * A NAMED OPERATION rather than an FArrangement2d& member, because the postcondition IS the licence: it adds
	 * no vertex and no edge -- AppendEdgePolylinesID only stamps an edge that already exists -- and that is what
	 * keeps Vertices3d, sized by Close() one phase earlier, exactly right. Asserted across the call rather than
	 * believed. Handing out a mutable arrangement here would have granted SplitEdgeAtPoint as well, and a split
	 * in this phase silently invalidates the very chains the surrounding loop is recovering.
	 */
	bool TagMatchedPath(TArrayView<const FVector2d> Approx, const ArrangementMatch::FParams& Params,
	                    TArray<int>& InOutPath, int32 PID);

private:
	FRoadTriangulationData& Data;
};

} // namespace MetaRoad
