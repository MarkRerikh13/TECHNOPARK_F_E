/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "RoadSurfaceNoise.h" // FRoadSurfaceNoiseField

class AMetaRoad;
class URoadSplineComponent;

namespace MetaRoad
{
	struct FRoadBuildInputs;

	/**
	 * EVERYTHING THIS SCOPE NEEDS TO KNOW ABOUT THE ROADS IT IS CONNECTED TO, and the one place that asks.
	 *
	 * A build scope is one (AMetaRoad, SubGroup) pair: one arrangement, one base mesh. Roads join across that
	 * boundary through URoadConnection -> ULaneConnection, and five separate things have to cross it for the
	 * two meshes to read as one surface. They used to be gathered inline in FRoadTriangulationOp::SetActorWithRoads,
	 * which had grown to seven unrelated responsibilities; they are here because they share ALL of the
	 * following, and nothing else in that function shares any of it:
	 *
	 *  - THE GAME THREAD, not by preference but by necessity. The build runs on a worker over CLONED splines
	 *    (URoadSplineEditorComponent) and a clone carries no connections at all -- CloneFrom copies neither
	 *    Pred/SuccessorConnection, FRoadLaneSection's copy ctor nulls every lane connection, and
	 *    bDontCreateLaneConnections stops UpdateLayout making new ones, so IsConnected() on a clone is ALWAYS
	 *    false. The far road is not cloned at all, so its layout, length, transform and settings exist only
	 *    on live UObjects. TBackgroundModelingComputeSource::StartNewCompute calls MakeNewOperator() before
	 *    StartBackgroundTask, which is the window this runs in.
	 *
	 *  - THE AUTHORED MODEL AND NOTHING ELSE. No FRoadSnapshot, no mesh, no build result of any kind. That is
	 *    a deliberate constraint and the reason there is no build ORDER here: a neighbour that has never been
	 *    built, or whose snapshot is stale, or which is mid-rebuild, answers exactly the same. "A waits for B"
	 *    does not exist, and cannot be introduced by accident as long as this file includes no snapshot header.
	 *
	 *  - BOTH DIRECTIONS OF EVERY LINK. A URoadConnection names a ULaneConnection and never the reverse, so a
	 *    road that holds only the LANE side of a junction -- which is the receiving road at EVERY junction --
	 *    has both its own road endpoints free and learns nothing from asking them. Walking one direction
	 *    produces a channel that works on exactly one of the two roads at every joint, which for an agreement
	 *    is the same as not working.
	 *
	 * Being one function also gives the cross-actor invalidation its digest: the thing that decides whether a
	 * neighbour must rebuild is a hash of what THIS produces, computed by calling THIS -- never a second
	 * derivation that can drift from it.
	 */
	struct FRoadCrossScopeNoise
	{
		bool bEnabled = false;
		FRoadSurfaceNoiseField Field;
	};

	/**
	 * Fill the five cross-scope channels of `Out` for one scope.
	 *
	 * ScopeSplines is the scope's LIVE road splines, already filtered by sub-group -- membership of that array
	 * is what "inside this scope" means here, and it is why the same code serves an actor split into
	 * sub-groups and two separate actors with no branch between them.
	 *
	 * bOutNeighbourNotLoaded is raised when a link is NAMED and not reachable (an unloaded package, a
	 * component not registered yet). It is a latch for one warning per build, never one per joint.
	 */
	void GatherCrossScopeInputs(
		const AMetaRoad& Actor,
		const TArray<const URoadSplineComponent*>& ScopeSplines,
		const FRoadCrossScopeNoise& Noise,
		FRoadBuildInputs& Out,
		bool& bOutNeighbourNotLoaded);

	/**
	 * A hash of everything this actor's build would gather from the roads it is connected to -- across every
	 * one of its sub-group scopes.
	 *
	 * COMPUTED BY CALLING THE GATHER, never by re-deriving what the gather does. A parallel derivation is a
	 * second definition of the same thing, and the one that drifts is always the one nobody runs: a digest
	 * that stops noticing an input is a seam that silently stops being rebuilt. So this stands up a scratch
	 * FRoadBuildInputs, runs GatherCrossScopeInputs into it, and hashes the result.
	 *
	 * ORDER-INDEPENDENT BY CONSTRUCTION. Each record is hashed on its own and the record hashes are SORTED
	 * before they are folded, so neither the component order (which nothing pins) nor the sub-group map's
	 * iteration order can change the answer. Records are keyed by the spline's FName rather than its index,
	 * because an index into a per-scope filtered array is not a name of anything that survives an edit.
	 *
	 * QUANTISATION IS ALWAYS FINER THAN THE CONSUMER'S OWN TOLERANCE, and that bias is deliberate and
	 * one-directional: too fine costs one extra rebuild, which is loud and harmless; too coarse fails
	 * SILENTLY, leaving the seam torn. 0.01 cm on a station against the 1 cm SeamStationTolerance the apply
	 * matches with; 1e-4 on a unit vector, about 0.006 degrees, against a defect measured at 5.7 degrees.
	 *
	 * bOutIncomplete reports that the gather could not reach a connected road, which the digest itself cannot
	 * express: the number is a perfectly stable hash of an incomplete answer.
	 */
	METAROADMESHBUILD_API uint64 ComputeCrossScopeDigest(const AMetaRoad& Actor, bool& bOutIncomplete);

	/** One scope's share of that digest, hashed from what the gather produced. Called by the gather itself,
	 *  which is what keeps the number and the data it describes from ever being one edit apart. */
	uint64 HashCrossScopeInputs(const TArray<const URoadSplineComponent*>& ScopeSplines,
		const FRoadBuildInputs& Inputs);

	/** Combine an actor's per-scope digests into its one number. Sorts first: scope order is not pinned
	 *  anywhere and must not reach the answer. */
	uint64 FoldSeamDigests(TArray<uint64> ScopeDigests);

	/**
	 * Every road this actor is joined to through an authored connection, in either direction.
	 *
	 * The cascade's adjacency. Deliberately NOT filtered by anything -- whether a neighbour actually needs a
	 * rebuild is the digest's question, and answering it here would mean two places deciding it.
	 */
	METAROADMESHBUILD_API void GatherJoinedActors(const AMetaRoad& Actor, TArray<AMetaRoad*>& Out);

	/** How many joints out the cascade walks. THE SAME cap the texture-origin walk uses, not a second knob:
	 *  the chain it follows IS that chain. Termination comes from the visited set; this is a budget on top. */
	inline constexpr int32 MaxSeamCascadeDepth = 64;

	/**
	 * Which roads an edit to `Edited` actually invalidates -- the body behind
	 * FMetaRoadDelegates::GatherSeamDependentsDelegate.
	 *
	 * ANSWERS "needs rebuilding", not "is connected". The digest comparison is the gate and lives here rather
	 * than at the call site, because everything it needs -- what a build gathers, and what that road stamped
	 * when it was built -- is here. Returning every neighbour would rebuild the world on every drag.
	 */
	void GatherSeamDependents(const AMetaRoad& Edited, TArray<AMetaRoad*>& OutNeedRebuild);

	/**
	 * How far a station may sit from a seam joint's and still be THE SAME PLACE, cm.
	 *
	 * ONE constant for two decisions that must not drift apart: which joints share a vertex row (the gather
	 * merges those) and which vertices belong to a joint (FRoadTriangulationData::FinalizeVertexGeometry
	 * matches those). Two different numbers would produce a frame nothing applies, or a row two frames both
	 * claim. The row is a cross section, so its whole width shares one station exactly; the tolerance only
	 * absorbs the projection that filled FRoadVertexInfo::Pos.
	 */
	inline constexpr double SeamStationTolerance = 1.0;
}
