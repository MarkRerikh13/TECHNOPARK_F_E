/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace UE::Geometry { class FDynamicMesh3; }
class UMaterialInterface;
struct FRoadSnapshotScope;

namespace MetaRoad
{
	struct FRoadTriangulationData;

/**
 * A hash of a finished build, logged so that "this refactor changed nothing" becomes a number instead of a
 * pair of screenshots.
 *
 * WHY THIS EXISTS. This subsystem has no automated tests and no cheap way to acquire them: a build's output is
 * a mesh whose correctness is judged by looking at a road. Every refactor of it therefore rests on a claim --
 * "behaviour preserved" -- that nothing checks. That is a bad footing for restructuring 18k lines, and it is
 * what this closes. It is not a test of whether the mesh is RIGHT; it is a test of whether it is the SAME.
 *
 * Off unless `meta.road.BuildFingerprint 1`, so it costs nothing in normal use.
 *
 * WHAT IT DOES NOT COVER, so that a matching pair of numbers is not read as more than it is: the spline-mesh
 * layer (it emits components through USplineMeshOpPreviewWithBackgroundCompute, not an FDynamicMesh3), and the
 * LANDSCAPE FIT nested in the snapshot (editor-only, and it has an instrument of its own in
 * `meta.road.LandscapeUpdateStats`). A change confined to either is invisible here and still needs looking at.
 *
 * The road SNAPSHOT used to be on that list and no longer is — see DescribeSnapshot below.
 */
namespace BuildFingerprint
{
	/** Cheap enough to call before doing any work; every Log* below re-checks it anyway. */
	bool IsEnabled();

	/**
	 * Fold one 2D point, AS HANDED TO THE ARRANGEMENT, into the build's sample digest. No-op unless enabled.
	 *
	 * Hashed by raw bits, because the question it answers is about the low bits: the graph's stored coordinates
	 * drift sub-micron between a fresh process and a warm one while the gathered spline input is bit-identical,
	 * and only two steps sit between those two facts -- sampling the spline, and inserting the samples. This
	 * measures the boundary between them.
	 */
	void FeedArrangementSample(FRoadTriangulationData& Data, const FVector2D& Point);

	/** The base mesh: vertices, triangles, per-polygon claims, boundaries. Runs on the compute thread. */
	void LogBaseMesh(const FRoadTriangulationData& Data);

	/**
	 * One layer's output mesh: positions, topology, group and material IDs, every UV layer, vertex colours,
	 * and the material slot names in order.
	 *
	 * UV and colour values are hashed THROUGH the overlay at each triangle corner, never by element id: the
	 * ids are an allocation detail that a legitimate refactor may renumber, and hashing them would report a
	 * difference where the rendered result is identical. What is hashed is what is drawn.
	 */
	void LogLayerMesh(const TCHAR* LayerName, const UE::Geometry::FDynamicMesh3& Mesh,
	                  const TArray<TPair<FName, TWeakObjectPtr<UMaterialInterface>>>& MaterialSlots);

	/**
	 * ONE COMMITTED SCOPE of the road snapshot, as a line of the same shape as the mesh columns above.
	 *
	 * The snapshot is the plugin's serialized ABI — ZoneGraph, PCG, the landscape fit and the projector all
	 * read it — and until now nothing said whether a change moved it. "The mesh is byte-identical" says
	 * nothing about the snapshot: the two are produced by different ops from the same arrangement, so a
	 * change to the CAPTURE is invisible in every column of the base line.
	 *
	 * Columns, in capture order, so the first one that moves names what changed:
	 *
	 *     scope -> lanes -> points -> borders -> contours -> cuts -> verts -> tris -> zones -> owners -> lift
	 *
	 * `scope` is one element (sub-group, origin, bounds, residency) — it is what catches an actor that MOVED,
	 * which changes every world position while every stored float stays put. `lanes` is identity and payload
	 * (type, zone struct, direction, tags, spans, boundary index) with no geometry; `points` is the centre
	 * lines; `borders` the two VID chains and their per-entry kerb lift; `contours` the boundary chains with
	 * their hole/parent structure; `cuts` the dropped kerbs and which lane each is on; `verts`/`tris` the
	 * base-mesh pool; `zones` the per-triangle zone as a NAME; `owners` who the build says claimed each
	 * triangle; `lift` the per-triangle kerb lift. The last two count 0 when their channel is absent, which is
	 * a different fact from a road with no kerb and no claimant.
	 *
	 * Read the pair in each cell exactly as for the mesh lines: sequential moves if anything moves, order
	 * included; commutative holding while sequential moves means only the ORDER changed.
	 *
	 * TWO THINGS IT DELIBERATELY DOES NOT SEE. A permutation of the `Zones` table that preserves the name on
	 * every triangle — nothing downstream can see that either, since `Get Road Surface` renumbers slots per
	 * output mesh. And the landscape fit, per the note above.
	 *
	 * Returns the line rather than logging it, and is EXPORTED, so the suite can ask which column a given
	 * change moves without a cvar and without parsing the log. The direction stays inward: this is a question
	 * the test asks, not an answer another module may depend on.
	 */
	METAROADMESHBUILD_API FString DescribeSnapshot(const FRoadSnapshotScope& Scope);

	/** DescribeSnapshot for one committed scope, logged. No-op unless enabled. */
	void LogSnapshot(const FRoadSnapshotScope& Scope);
}

} // namespace MetaRoad
