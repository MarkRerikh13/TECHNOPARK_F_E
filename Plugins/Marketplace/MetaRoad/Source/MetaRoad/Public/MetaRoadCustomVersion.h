/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Misc/Guid.h"

/**
 * Custom serialization version for the MetaRoad plugin.
 *
 * Exists so PostLoad migrations can tell "this package predates the change" from "this package is already
 * migrated". That distinction cannot be made from the data alone: a UPROPERTY marked deprecated still LOADS but is
 * no longer SAVED, so after one migrate+save the deprecated fields read back as their C++ defaults — an unguarded
 * PostLoad copy would then clobber the migrated values on the SECOND load.
 *
 * Add new entries directly above VersionPlusOne; never renumber existing ones.
 */
struct METAROAD_API FMetaRoadCustomVersion
{
	enum Type
	{
		/** Before any version change was made. */
		BeforeCustomVersionWasAdded = 0,

		/** UMarkSplineComponent's five flat Chevron* properties were folded into FMarkChevronProfile ChevronProfile.
		 *  The migration itself has since been DELETED along with the deprecated fields, so nothing reads this value
		 *  any more — it stays because entries are serialized by number and must never be renumbered or removed. */
		ChevronProfileStruct,

		/** The landscape configuration moved from the spline components to AMetaRoad (fit mode + target
		 *  landscape pointer + the seven value defaults); the component value fields became bOverride* pairs.
		 *  PostLoad migration on both spline component types: lift the deprecated component Landscape pointer
		 *  onto the owning actor (first non-null wins) and enable each override whose stored value differs
		 *  from the C++ default — so a pre-change level behaves identically after the move. */
		LandscapeActorDefaults,

		/** AMetaRoad::LandscapeImprint — the serialized record of where the actor last wrote into the
		 *  landscape edit layer, which incremental updates clear before redrawing. A package saved before
		 *  this has no record, so its actors load with bValid = false and the first update of that
		 *  landscape rebuilds the whole layer once (which stamps a valid imprint on every actor). */
		LandscapeImprint,

		/** FRoadSnapshot positions became SCOPE-LOCAL FVector3f relative to FRoadSnapshotScope::Origin, and
		 *  FRoadSnapshotPoint's rotation became FQuat4f.
		 *
		 *  The tagged-property loader CONVERTS the old values (FVector -> FVector3f goes through
		 *  TVector<float>::SerializeFromMismatchedTag), so nothing is lost structurally — but Origin is a new
		 *  property, absent from the package, so it loads as zero and the converted floats are read as
		 *  ABSOLUTE world coordinates. That is self-consistent and imprecise: float32 resolves ~1 cm at World
		 *  Partition distances, which is visible on a kerb.
		 *
		 *  So the migration is not a conversion but a RE-STALE: AMetaRoad::PostLoad raises bStale on a
		 *  snapshot older than this, and the user rebuilds once. EDITOR ONLY — a cooked build has no pipeline
		 *  to rebuild with, and staling there would break the snapshot permanently instead of imprecisely. */
		SnapshotLocalPositions,

		/**
		 * Contours and lane borders became INDEX CHAINS into FRoadSnapshotBaseMesh::Vertices, and the base
		 * mesh became mandatory wherever a consumer is declared.
		 *
		 * Nothing converts: an older snapshot carries positions in arrays that are now int32, so the data is
		 * not merely imprecise, it is a different type. The road is re-staled and rebuilt once.
		 */
		SnapshotIndexedContours,

		/**
		 * FRoadSnapshotBaseMesh gained TriangleOwners/Owners — who claimed each surface triangle.
		 *
		 * NEEDS NO MIGRATION, and that is a property of the channel rather than luck: an older snapshot loads
		 * with both arrays empty, FRoadSnapshotBaseMesh::OwnerOf answers null for every triangle, and every
		 * consumer falls back to what it did before the channel existed. Contrast SnapshotIndexedContours,
		 * where the old bits meant something DIFFERENT in the new type and had to be dropped outright.
		 */
		SnapshotTriangleOwners,

		/**
		 * FRoadSnapshotScope gained CurbCuts — where the dropped kerbs are.
		 *
		 * No migration, for the same reason as the channel above: an older snapshot loads with an empty
		 * array, and "no cuts recorded" is exactly what every consumer did before the channel existed.
		 */
		SnapshotCurbCuts,

		//~ NOTE: ERoadSurfaceMode (which replaced FRoadZoneTypeDetails::bIsDecal) deliberately has NO entry
		//~ here. Removing the old flag outright, with no migration, was a decision; the two places existing
		//~ content changes behaviour because of it are listed at ERoadSurfaceMode in MetaRoadTypes.h.

		// -----<new versions can be added above this line>-----
		VersionPlusOne,
		LatestVersion = VersionPlusOne - 1
	};

	/** Unique tag for this version set. */
	static const FGuid GUID;

	FMetaRoadCustomVersion() = delete;
};
