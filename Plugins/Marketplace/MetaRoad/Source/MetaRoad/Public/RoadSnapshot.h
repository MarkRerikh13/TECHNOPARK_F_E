/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "Components/RoadSplineComponent.h"
#include "RoadSnapshot.generated.h"

class URoadSplineComponent;

/**
 * Road snapshot — a persistent snapshot of the GENERATED road, produced by the mesh-build pipeline
 * (FRoadSnapshotOp, the "RoadSnapshot" layer) and stored directly on the source AMetaRoad
 * (AMetaRoad::RoadSnapshot). One FRoadSnapshotScope per (actor, SubGroup) build scope.
 *
 * POSITIONS ARE SCOPE-LOCAL. Every position in a scope is an FVector3f relative to
 * FRoadSnapshotScope::Origin, and the ONLY supported way to read one is FRoadSnapshotScope::ToWorld.
 * Two reasons, and the second is the one that bites:
 *   - float32 has 24 bits of mantissa. Absolute world coordinates on a World Partition map reach 1e7 cm,
 *     where a float resolves to ~1 cm — visible on a kerb. Relative to a scope origin the same float
 *     resolves to ~1e-4 cm over a 100 m junction.
 *   - it halves the snapshot, which is the whole point of storing float at all.
 * A consumer that adds Origin by hand is a consumer that will forget to, on the one path nobody tested.
 *
 * Moving the actor stales the data (see CheckPlacement) — Origin is a numeric anchor, NOT a pivot: it does
 * not make the geometry relative to the actor and does not survive a move.
 *
 * FRoadSnapshot::bStale is raised by MetaRoad::MarkRoadDirty() and cleared only when a build commits
 * fresh scopes (live preview, bake, or the Details panel's "Update" button).
 *
 * Consumers: ZoneGraph build (Pro, editor), the road projector, PCG (runtime — the data survives cooking,
 * except the editor-only LandscapeMesh channel), Landscape fitting in GeneratedMesh mode (Pro, editor).
 */

/**
 * One triangle of the base mesh, packed to 16-bit indices — 6 bytes instead of FIntVector's 12.
 *
 * Alignment 2, so three of them pack with no padding. Read through FRoadSnapshotBaseMesh::GetTriangle
 * rather than directly: a scope past 65 535 vertices is stored 32-bit instead, and this array is empty there.
 */
USTRUCT()
struct FRoadSnapshotTri16
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY()
	uint16 A = 0;

	UPROPERTY()
	uint16 B = 0;

	UPROPERTY()
	uint16 C = 0;
};

/**
 * Whether the scope carries its SURFACE — the triangulation — and when it does not, WHY not.
 *
 * It does not describe the vertex pool, which is captured unconditionally because the contours and the lane
 * borders index into it. `FRoadSnapshotScope::HasMeshVertices()` is that question, and the two answers are
 * independent: Absent with a pool is the normal state of a road no consumer reads.
 *
 * The one place they meet is a STRIP, which drops both — see FRoadSnapshot::StripSurface.
 */
UENUM()
enum class ERoadSurfaceResidency : uint8
{
	/** No surface captured — no consumer was declared on the actor when this scope was built. The default. */
	Absent,

	Present,

	/**
	 * Captured in the editor and dropped at cook time — and with it the vertex pool, so a scope that carried
	 * only the pool reports this too. It says "the cook dropped this scope's geometry", which is true in both
	 * cases; it does not claim a surface existed.
	 *
	 * Distinct from Absent on purpose: in a packaged game "nothing was ever captured here" and "it was
	 * captured and the cook settings threw it away" need different messages, and a consumer that cannot tell
	 * them apart reports a configuration mistake as missing data.
	 */
	StrippedOnCook,

	/**
	 * Captured, and deliberately NOT saved — AMetaRoad::SurfaceStorage is TransientRebuildOnDemand, so the
	 * mesh lived in this editor session only and this scope was loaded without it.
	 *
	 * The THIRD flavour of absence, and it needs its own value for the same reason StrippedOnCook does: the
	 * fix is different. Absent means "declare a consumer", StrippedOnCook means "change the cook mode",
	 * NotLoaded means "rebuild the road" — and it is the only one a button can act on.
	 *
	 * Note what it takes with it once contours became indices into the mesh: a NotLoaded scope has no usable
	 * contours or lane borders either, so the boundary node and the ZoneGraph export go quiet on that road
	 * until it is rebuilt. That is the real price of transient storage, and it is why it is opt-in per actor.
	 */
	NotLoaded,
};

/**
 * How much of the snapshot survives cooking.
 *
 * It ships by design — PCG and the projector are runtime consumers — but it is DERIVED data with no way to
 * rebuild it in a packaged game, so what ships is a deliberate choice rather than a default.
 */
UENUM()
enum class ERoadSnapshotCookMode : uint8
{
	/** Nothing ships. Correct when no runtime consumer reads road data; the smallest package. */
	None,

	/**
	 * DEAD — kept only so an existing package resolves it, and migrated to Full by AMetaRoad::PostLoad.
	 *
	 * It meant "ship the lanes and the contours, drop the base mesh", and that stopped being expressible the
	 * moment contours and lane borders became INDEX CHAINS into that mesh: dropping the mesh would ship
	 * indices pointing at nothing. Removing the enumerator outright was the alternative and is worse — a
	 * UPROPERTY enum resolves by NAME, so an unknown one falls back to the FIRST value, which is None, and
	 * every road configured this way would silently ship nothing at all.
	 */
	LanesAndContours_DEPRECATED UMETA(Hidden),

	/** Everything, base mesh included — the default, and now the only way to ship anything. */
	Full,
};

/**
 * Whether the base mesh is SAVED with the level, or rebuilt each session.
 *
 * The cost it addresses is DISK, not memory: a city's worth of surface is tens of megabytes of derived data
 * inside the .umap, rewritten on every road rebuild and carried through source control. In RAM the same data
 * is unremarkable.
 */
UENUM()
enum class ERoadSurfaceStorage : uint8
{
	/** Saved with the level. Loads instantly, costs disk. The default. */
	Persistent,

	/**
	 * Lives in the editor session only; a load leaves the scope with Residency NotLoaded until the road is
	 * rebuilt.
	 *
	 * Read the price before choosing it: contours and lane borders are index chains into this mesh, so a
	 * road loaded without it has NO contours and NO borders either — the exclusion mask and the ZoneGraph
	 * export go quiet on that road until a rebuild. It suits a road being authored, not one being shipped.
	 *
	 * It cannot be "transient in the editor, persistent in a cook": a cook serialises what is LOADED, so a
	 * mesh that was never saved is not in the cooker's memory either.
	 */
	TransientRebuildOnDemand,
};

/**
 * Do the roads this one is CONNECTED to still say what they said when it was built?
 *
 * Four answers, and none of them collapses into another. See FRoadSnapshot::CheckSeamInputs.
 */
UENUM()
enum class ESeamInputState : uint8
{
	/** Committed before the digest existed. Not "unchanged" -- simply not asked. */
	Unknown,

	Matches,

	/** A connected road's authored data moved. This road's seam half is built against numbers that are gone. */
	Changed,

	/**
	 * The digest is honest about a gather that was not. A neighbour was named and not reachable -- an
	 * unloaded World Partition cell, a component not yet registered -- so the seam at that joint was skipped
	 * rather than guessed. The digest of that build will keep matching forever; what changed is whether the
	 * missing road can be reached, which the digest cannot see. Always needs a rebuild once it can.
	 */
	Incomplete,
};

/** Does the stored geometry still belong where the actor is? Unknown is a THIRD answer, not a Matches. */
UENUM()
enum class ERoadSnapshotPlacement : uint8
{
	/** Committed before the transform was recorded. Not "at the origin", not "unmoved" — unknown. */
	Unknown,

	Matches,

	/**
	 * The actor moved after the commit. Every position in the snapshot is stale by that delta, and nothing
	 * recomputes them: MarkRoadDirty only raises bStale, and a transform change does not even go through it.
	 */
	Moved,
};

USTRUCT()
struct FRoadSnapshotPoint
{
	GENERATED_USTRUCT_BODY()

	/**
	 * FIRST BY LAYOUT, NOT BY IMPORTANCE — do not reorder.
	 *
	 * TQuat is `struct alignas(16)`. Declared after a 12-byte position it forces padding before itself AND
	 * pads the struct tail; declared first it costs nothing. On the pre-compression layout that reordering
	 * alone was 96 -> 80 bytes.
	 *
	 * FLOAT, not FQuat. "Do not touch FQuat" is about the FIELD surviving — three consumers read
	 * SOffset/Width/Quat as a triple — and says nothing about precision. A float quaternion resolves a road
	 * frame to ~1e-4 degrees, and it is what takes this struct from 64 bytes to 48.
	 */
	UPROPERTY()
	FQuat4f Quat{};

	/** Scope-local. Read it with FRoadSnapshotScope::ToWorld, never by adding Origin at the call site. */
	UPROPERTY()
	FVector3f Position{};

	/**
	 * Arc length from the spline start, cm.
	 *
	 * MONOTONIC BUT NOT ASCENDING: a lane's points run ALONG TRAFFIC, so MakeSnapshotPolyline reverses the
	 * polyline on a reversed lane and this DESCENDS there. Anything binary-searching it must bracket by
	 * min/max rather than assume a direction — otherwise it is wrong on half the lanes of a symmetric road.
	 */
	UPROPERTY()
	float SOffset = 0.f;

	/** Lane width at this station, cm. */
	UPROPERTY()
	float Width = 0.f;

	/**
	 * How far the BUILT surface sits above the base mesh at this point — the kerb lift of a sidewalk zone
	 * (FRoadZoneSidewalk::DefaultHeight, the Sidewalk Height attribute) with any curb-cut ramp already
	 * folded in. Zero on a driving lane by construction.
	 *
	 * It is stored because the base mesh is at STREET LEVEL everywhere: FSidewalksOp displaces its own layer
	 * along the vertex normal rather than raising the shared surface, so a vertical ray into the base mesh —
	 * which is how this snapshot samples Z — returns street level even under a 15 cm kerb.
	 *
	 * Position ALREADY INCLUDES it. It is kept beside it so a consumer can recover street level, or fade
	 * something into a curb-cut ramp, without re-deriving a rule that lives in the polygon layer. It is also
	 * why two chains sampling the same curve diverge at a driving|sidewalk seam — both values are correct,
	 * and taking the max of them is the shipped 7.5 cm carriageway bug.
	 */
	UPROPERTY()
	float HeightOffset = 0.f;

	// 40 bytes of content, 48 with tail padding forced by the quaternion's 16-byte alignment. Those 8 bytes
	// are WASTE, not a bonus — the only way to reclaim them is to drop the quaternion, which three consumers
	// forbid. Do not "use them up" with a field nobody asked for.
};

/**
 * One stretch of a lane whose zone TYPE differs from the lane's own, produced by the RoadZone lane attribute.
 *
 * A light echo of MetaRoad::FRoadLaneZoneSpan, deliberately: that one carries a whole
 * TInstancedStruct<FRoadZone>, whose material and decal pointers are editor-resolved render data with no
 * business in a persisted snapshot. What a consumer asks a snapshot is "what KIND of surface is at this S",
 * and the type name answers it.
 *
 * Half-open [S0, S1) in absolute arc length, sorted, non-overlapping. The stretch BEFORE the first span has
 * no span and keeps the lane's own Type — building a total partition from these without that fallback makes
 * the head of every overridden lane read as "no zone", which is the mistake the schematic's ZoneSections and
 * the PCG node both had to be fixed for.
 */
/**
 * A DROPPED CURB, stored so a consumer can find the ramp.
 *
 * It is in the snapshot because it passes the source rule exactly: the build CONSUMED it and it CHANGED the
 * surface (the ramp is real geometry). And it cannot be recovered from anything else that is stored — a cut
 * is ~200 cm of road while the lane's stations sit ~500 cm apart, so the ramp falls between them and the
 * stored heights read as though the kerb were whole all the way along.
 *
 * ALONG THE ROAD only. HalfLength is the extent in S, so |S - SOffset| <= HalfLength is "on the ramp"; there
 * is no lateral extent here, and a consumer that wants one has the lane's own width to work with. Storing the
 * cut's lateral reach would mean storing the two conventions that relate it to Alpha as well, and neither of
 * them is a fact about the road -- they are a fact about how the attribute is authored.
 */
USTRUCT()
struct FRoadSnapshotCurbCut
{
	GENERATED_USTRUCT_BODY()

	/** Scope-local, like every position here. Read it with FRoadSnapshotScope::ToWorld. */
	UPROPERTY()
	FVector3f Location = FVector3f::ZeroVector;

	/** Absolute arc length of the cut's centre along its spline. */
	UPROPERTY()
	float SOffset = 0.f;

	/** Half the cut's extent along S, falloffs included. */
	UPROPERTY()
	float HalfLength = 0.f;

	/** The lane the ramp is on. A ring-hosted cut belongs to no lane and leaves these at their defaults. */
	UPROPERTY()
	int16 SplineIndex = -1;

	UPROPERTY()
	int16 SectionIndex = -1;

	/** Signed, the plugin convention. 0 = not a lane, i.e. a cut on a closed ring. */
	UPROPERTY()
	int8 LaneIndex = 0;

	bool IsOnLane() const { return LaneIndex != 0 && SplineIndex >= 0 && SectionIndex >= 0; }
};

/** What kind of thing owns a triangle of the surface. */
UENUM()
enum class ERoadSnapshotOwnerKind : uint8
{
	/** A lane of a road spline — SplineIndex / SectionIndex / LaneIndex all address it. */
	Lane,

	/** A closed spline's filled interior (FRoadLayout::LoopedRoadZone). Addressed by SplineIndex alone. */
	LoopedZone,

	/** An authored feature's fill — a crosswalk stripe, an island, a polygon stamp. Addressed by nothing
	 *  else yet: the features themselves are editor-only and are not in the snapshot. */
	Feature,

	/** The filled interior of a junction — paved, enclosed by roads, owned by no polygon at all. It is an
	 *  OWNER KIND rather than an absence because "nobody claimed it" and "it is the eye" are different
	 *  facts, and only the second one means a vehicle can drive there. */
	Island,
};

/**
 * One claimant of surface triangles.
 *
 * The indices address the scope's own arrays — Splines, then Sections, then the signed lane index the whole
 * plugin uses (> 0 right of the reference line, < 0 left). They are stored rather than resolved because a
 * polygon is a build-time object that does not survive the build, and because an INDEX is what a consumer can
 * act on: it names the lane in the same terms FRoadSnapshotLane is stored under.
 */
USTRUCT()
struct FRoadSnapshotOwner
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY()
	ERoadSnapshotOwnerKind Kind = ERoadSnapshotOwnerKind::Lane;

	UPROPERTY()
	int16 SplineIndex = -1;

	UPROPERTY()
	int16 SectionIndex = -1;

	/** Signed, the plugin convention. 0 = not a lane. */
	UPROPERTY()
	int8 LaneIndex = 0;

	bool operator==(const FRoadSnapshotOwner& Other) const
	{
		return Kind == Other.Kind && SplineIndex == Other.SplineIndex
			&& SectionIndex == Other.SectionIndex && LaneIndex == Other.LaneIndex;
	}

	/** So the capture can de-duplicate claimants through a TMap while it fills the table. */
	friend uint32 GetTypeHash(const FRoadSnapshotOwner& Owner)
	{
		return HashCombine(
			HashCombine(::GetTypeHash(static_cast<uint8>(Owner.Kind)), ::GetTypeHash(Owner.SplineIndex)),
			HashCombine(::GetTypeHash(Owner.SectionIndex), ::GetTypeHash(Owner.LaneIndex)));
	}
};

USTRUCT()
struct FRoadSnapshotZoneSpan
{
	GENERATED_USTRUCT_BODY()

	/** float to match FRoadSnapshotPoint::SOffset — mixing float and double stations invites a comparison
	 *  that is right on one road and off by a micron on the next. */
	UPROPERTY()
	float S0 = 0.f;

	UPROPERTY()
	float S1 = 0.f;

	UPROPERTY()
	FRoadZoneType ZoneType;
};

USTRUCT()
struct FRoadSnapshotLane
{
	GENERATED_USTRUCT_BODY()

	/** Centre line (Alpha 0.5). The ONLY chain carrying a full frame; the borders are positions only. */
	UPROPERTY()
	TArray<FRoadSnapshotPoint> Points;

	/**
	 * Alpha 0 and Alpha 1 edges as VIDs into FRoadSnapshotBaseMesh::Vertices — the lane's real edges in the
	 * mesh, not a resampling of the same curve.
	 *
	 * THIS IS A DIFFERENT THING FROM WHAT IT REPLACED, and the difference is the point. The old chains came
	 * from ConvertSplineToPolyline at Alpha 0/1 with Z taken by a vertical ray: analytic samples that landed
	 * NEAR the surface. These are FProceduralPolygon_RoadLane's own InsideLineVertices / OutsideLineVertices —
	 * the vertex rows the surface is actually built from, the same ones FCurbsOp and FMarksOp sweep. So a
	 * border point IS a surface point now, exactly, rather than to within a chord tolerance.
	 *
	 * Consequences worth knowing before reading them:
	 *   - their DENSITY is the mesh's (Target Edge Length and the grading), not the snapshot's own
	 *     tolerances, which now govern the centre line alone;
	 *   - they are still sampled independently of Points, so the three chains share no station list and
	 *     cannot be paired index-for-index. That was true before and stays true;
	 *   - a border vertex still has no SOffset and no Width. That is a price, not a design.
	 *
	 * Read with FRoadSnapshotScope::VertexWorld.
	 */
	UPROPERTY()
	TArray<int32> InnerBorder;

	UPROPERTY()
	TArray<int32> OuterBorder;

	/**
	 * KERB LIFT per border ENTRY, cm — empty, or exactly as long as the chain beside it.
	 *
	 * PER ENTRY AND NOT PER VERTEX, which is the whole reason these exist rather than a lookup into
	 * FRoadSnapshotBaseMesh::VertexLift. The vertex row along a kerb belongs to the driving lane AND to the
	 * pavement: it carries 0 from one side and the full lift from the other, and both are correct — the same
	 * fact that makes the base mesh resolve its lift per TRIANGLE. That row appears in two chains at once (the
	 * driving lane's OuterBorder and the sidewalk's InnerBorder), so one number per VID cannot serve both.
	 * The owning polygon IS known where these are captured, so there is no ambiguity to resolve here, only a
	 * value to record.
	 *
	 * Without them the borders read the POOL, which is at street level everywhere: a lane polygon built from
	 * two border chains came back a whole kerb below the pavement it described, while the same lane's centre
	 * line (whose lift is folded into FRoadSnapshotPoint::Position) was correct — so switching Get Road Lane
	 * Data from Polyline to Polygon moved the geometry 15 cm and said nothing.
	 *
	 * EMPTY on a snapshot captured before this channel, which reads as "no lift known" — i.e. exactly the
	 * previous behaviour, so no migration is owed. Read through FRoadSnapshotScope::BorderPointWorld, never
	 * by indexing these beside VertexWorld by hand.
	 */
	UPROPERTY()
	TArray<float> InnerBorderLift;

	UPROPERTY()
	TArray<float> OuterBorderLift;

	/** World AABB of this lane. Double: it is one per lane and every consumer tests it in world space. */
	UPROPERTY()
	FBox Bounds{};

	UPROPERTY()
	FRoadZoneType Type;

	/**
	 * The concrete FRoadZone SUBTYPE the lane was authored with (FRoadZoneDriving / FRoadZoneSidewalk /
	 * a future one), which Type does NOT imply: one subtype carries many type names — Driving, Marking,
	 * Parking and Bus are all FRoadZoneDriving — and the subtype is per-lane authored data, since
	 * FRoadLane::RoadZone is a TInstancedStruct and the project settings record no subtype for a type name.
	 *
	 * It is what answers "is this driveable at all?" without enumerating every registered type name,
	 * including the ones a project registered itself. The mesh pipeline already leans on it: the layer ops
	 * select polygons by subtype (FDriveSurfaceOp / FSidewalksOp / FCurbsOp).
	 *
	 * A hard TObjectPtr rather than an FName so a rename follows CoreRedirects instead of silently failing
	 * to match, and rather than a soft pointer because these are NATIVE runtime-module structs: there is
	 * nothing to defer-load, while a soft path would cost several times the memory per lane. Same choice,
	 * for the same reason, as FRoadLaneAttribute::ScriptStruct.
	 *
	 * Null on snapshots committed before this field existed — rebuild the road to fill it.
	 */
	UPROPERTY()
	TObjectPtr<const UScriptStruct> ZoneStruct;

	UPROPERTY()
	bool bIsForward = false;

	UPROPERTY()
	FZoneGraphTagMask ZoneTags{};

	/**
	 * Stretches where the RoadZone lane attribute overrides Type. EMPTY on a lane without that attribute,
	 * which is the overwhelming case and costs nothing — every reader early-outs on empty and uses Type.
	 */
	UPROPERTY()
	TArray<FRoadSnapshotZoneSpan> ZoneSpans;

	/**
	 * Index into FRoadSnapshotScope::Boundaries of the OUTER contour this lane falls inside; -1 if none.
	 *
	 * Per LANE, not per section, because a section is not guaranteed to sit inside one contour: an actor
	 * whose roads form two separate surfaces can have one section straddling both. It used to live on
	 * FRoadSnapshotSection and was assigned from inside the per-lane loop, so the LAST lane silently decided
	 * for all of them.
	 */
	UPROPERTY()
	int32 BoundaryIndex = -1;

	/**
	 * THE residency predicate — "did a polygon build for this slot?" — and the single place it is spelled.
	 *
	 * The lane arrays are pre-sized from the LAYOUT and filled only where a polygon was produced, so an empty
	 * slot is ordinary, not an error. Consumers had FOUR different spellings of this test (`== 0`, `< 2`,
	 * `>= 2`), which is one bug away from a zero-length ZoneGraph lane. Two points is the real floor: below it
	 * there is no segment to project onto, no direction and no length.
	 */
	bool IsBuilt() const { return Points.Num() >= 2; }
};

USTRUCT()
struct FRoadSnapshotSection
{
	GENERATED_USTRUCT_BODY()

	/**
	 * PRE-SIZED FROM THE LAYOUT, sparsely filled. The array slot IS the lane's identity:
	 * signed index = +(RightIndex + 1) / -(LeftIndex + 1). Four consumers derive identity this way and a
	 * fifth maps it back. Never compact these arrays, never sort them, and never skip an unbuilt lane while
	 * writing them — use IsBuilt() to test, not the array shape.
	 */
	UPROPERTY()
	TArray<FRoadSnapshotLane> LeftLanes;

	UPROPERTY()
	TArray<FRoadSnapshotLane> RightLanes;
};

USTRUCT()
struct FRoadSnapshotSpline
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY()
	TSoftObjectPtr<URoadSplineComponent> RoadSpline;

	UPROPERTY()
	TArray<FRoadSnapshotSection> Sections;
};

/**
 * One contour of the generated surface — ring vertices in order, scope-local, no closing duplicate.
 *
 * Both OUTER contours and HOLES live in one array (FRoadSnapshotScope::Boundaries) rather than two, so an
 * index stays a stable identity and ParentIndex can point into the same list. A roundabout island, the "eye"
 * of a junction and a carved-out marking are holes; everything a consumer masks with needs to know which is
 * which, or it fills the island in.
 *
 * Winding is normalised in XY: outer contours counter-clockwise, holes clockwise. That is what lets a
 * consumer feed outer + holes straight into a fill rule (and, on 5.7+, into FGeneralPolygon2d) without
 * re-deriving orientation.
 */
USTRUCT()
struct FRoadSnapshotBoundary
{
	GENERATED_USTRUCT_BODY()

	/**
	 * VIDs into FRoadSnapshotBaseMesh::Vertices, in ring order — NOT a copy of the positions.
	 *
	 * A contour has always BEEN a chain of mesh vertices: the capture walks FMeshRegionBoundaryLoops and its
	 * loops are mesh VIDs, which the old code materialised into positions as its last step. Storing the
	 * indices instead is the same information at a third of the size, and it removes the possibility of the
	 * two disagreeing at all.
	 *
	 * Read it with FRoadSnapshotScope::BoundaryPointWorld — never index Vertices by hand, because a scope
	 * whose mesh was not loaded (Residency NotLoaded) has indices and no vertices, and the bounds check is
	 * the only thing standing between that and a read past the end.
	 *
	 * WINDING is normalised at capture: outer counter-clockwise, holes clockwise, in XY. Reversing the index
	 * array reverses the ring exactly as reversing positions did.
	 *
	 * **AT STREET LEVEL, INCLUDING WHERE IT RUNS ALONG THE TOP OF A KERB** — stated because it is the one
	 * place this model knowingly reports a height it could report better. A contour indexes the pool, and the
	 * pool is street level everywhere; on a road with a pavement the OUTER contour is the pavement's back
	 * edge, so it reads about a kerb low. The lane borders carry a per-entry lift for exactly this reason
	 * (FRoadSnapshotLane::InnerBorderLift) and the contours deliberately do not:
	 *
	 *   - a border knows WHICH polygon is asking (the lane it belongs to), so its lift is unambiguous; a
	 *     contour belongs to the whole region and has no such asker. Resolving it means walking from each
	 *     boundary edge to the polygon owning the triangle inside it — and that claim map is built inside
	 *     CaptureBaseMesh, which runs AFTER the contours and only when the triangles are opted into, while
	 *     contours are captured unconditionally. So it is a reordering of the capture, not a new array;
	 *   - and almost nothing reads the height: FRoadProjector stores its rings as FVector2D (the Z is dropped
	 *     at ingest), and Get Road Boundary's contours are consumed as a flat exclusion mask.
	 *
	 * Weighed and DECLINED (user, 2026-08-15). The one case it costs is building geometry directly on a
	 * contour spline — a fence or a kerbstone along the pavement edge — which sits a kerb low and must be
	 * lifted by the graph. Revisit if that stops being hypothetical; do it by making the claim map available
	 * unconditionally, never by gating the contour's height on Use With PCG, which would make the same road's
	 * outline move when an unrelated checkbox changes.
	 */
	UPROPERTY()
	TArray<int32> VertexIDs;

	/** True when this ring bounds a HOLE in the surface rather than its outer edge. */
	UPROPERTY()
	bool bIsHole = false;

	/** Index into FRoadSnapshotScope::Boundaries of the contour this hole sits in; -1 on an outer contour. */
	UPROPERTY()
	int32 ParentIndex = -1;
};

/**
 * The scope's base surface prepared for LANDSCAPE FITTING (AMetaRoad::LandscapeFitMode ==
 * GeneratedMesh): compacted world-space positions + triangles of the street-level base mesh, plus the
 * falloff SKIRT baked as a SINGLE triangulated annulus mesh with per-vertex alpha.
 *
 * THE FIT TARGETS THE SINGLE CONTINUOUS MESH, and both words settle something that looks like a defect:
 *   - CONTINUOUS: the region keeps every triangle except those claimed ONLY by a bSkipLandscape lane, so it
 *     includes triangles no surface op emits — the HOLES of the road. Correct: a roundabout island must be
 *     flattened with everything around it, or the original terrain stays inside the ring and pokes up.
 *   - BASE: street level, never the sidewalk top. FSidewalksOp displaces its own layer across a VERTICAL
 *     break (the curb), and terrain must not climb a vertical break.
 *
 * Captured by FRoadSnapshotOp after height resolution, with the PRE-ground-snap Z (so fitting the landscape
 * to it and snapping the road to the landscape converge instead of feeding each other) and the resolved
 * per-vertex FRoadLandscapeSettings::HeightOffset SUBTRACTED. That HeightOffset is the authored Landscape
 * ATTRIBUTE value — "the terrain sits N cm below the road here" — and NOT the kerb lift, which cannot be
 * involved: the base mesh is at street level everywhere and carries no lift to remove.
 *
 * The skirt is plain PER-EDGE quad strips plus convex-corner fans with per-vertex alpha (1 on the boundary
 * fading to 0 at the falloff width). Skirt triangles are ALLOWED TO OVERLAP — hairpin eyes, junction
 * armpits, close parallel stretches: the raster max-composites coverage per pixel, so a gap wider than two
 * falloffs keeps its base terrain instead of being bridged into a web. Editor-only: stripped from cooks.
 *
 * >>> PASS B: this struct still carries its own Positions/Triangles, which duplicate the base mesh the
 * surface channel will hold. The plan turns it into a MODIFIER (a kept-triangle mask + a per-vertex offset)
 * nested inside FRoadSnapshotBaseMesh. Not done yet, and it retires a working pattern when it is:
 * LandscapeRoadSpline.cpp's MakeRoadMeshSource captures a raw pointer to this struct and copies it, which
 * only works while it is self-contained.
 */
USTRUCT()
struct FRoadLandscapeMesh
{
	GENERATED_USTRUCT_BODY()

#if WITH_EDITORONLY_DATA
	/**
	 * Packed bit mask over the OWNING mesh's Triangles, 1 = participates in the fit. Everything except
	 * triangles claimed ONLY by a bSkipLandscape lane (a claim is not a partition — a triangle shared with a
	 * non-skip polygon stays). The bridge-deck opt-out, and the only thing that removes a triangle here.
	 *
	 * NOT the emitted set: the fit follows the CONTINUOUS footprint, so a HOLE in the road is KEPT, or the
	 * original terrain stays inside a roundabout ring and pokes up through it.
	 *
	 * Packed rather than TArray<bool> (8x on tens of thousands of triangles), and not TBitArray, which UHT
	 * cannot reflect at all.
	 */
	UPROPERTY()
	TArray<uint8> KeptTriangleBits;

	/**
	 * Authored Landscape HeightOffset resolved per vertex (per-S attribute -> per-spline overrides -> actor
	 * defaults), 1:1 with the owning mesh's Vertices, cm.
	 *
	 * SUBTRACTED from the pre-snap Z. It is the authored "the terrain sits N cm below the road here", and NOT
	 * the kerb lift, which cannot be involved: the base mesh is at street level everywhere and carries no
	 * lift to remove.
	 */
	UPROPERTY()
	TArray<float> VertexOffset;

	/**
	 * Falloff skirt for the HEIGHT pass: one triangulated annulus (region boundary/ring -> falloff contour),
	 * Z = flattened height. SkirtAlphas is 1:1 with SkirtPositions (1 = fully applied, 0 = blended out).
	 *
	 * WORLD doubles, deliberately unlike everything else in this file. The skirt is NOT a duplicate of the
	 * base mesh — its vertices exist nowhere else (AppendSkirtBand generates them OUTSIDE the region, and its
	 * triangles are allowed to overlap so the raster can max-composite them) — so anchoring it would buy a
	 * few bytes and cost a conversion pass at both ends of the one code path whose failures are silent. The
	 * duplication this struct exists to remove was the INTERIOR, and the interior is now a mask.
	 */
	UPROPERTY()
	TArray<FVector> SkirtPositions;

	UPROPERTY()
	TArray<FIntVector> SkirtTriangles;

	UPROPERTY()
	TArray<float> SkirtAlphas;

	/** Skirt for the WEIGHT-PAINT pass (outer contour at SideFalloff * LayerFactor). Built whenever the
	 *  height skirt is (a duplicate when LayerFactor is ~1); EMPTY means "no painted fade at all" — the
	 *  raster never falls back to the height skirt for the alpha pass. */
	UPROPERTY()
	TArray<FVector> LayerSkirtPositions;

	UPROPERTY()
	TArray<FIntVector> LayerSkirtTriangles;

	UPROPERTY()
	TArray<float> LayerSkirtAlphas;

	/** World AABB of everything above, INCLUDING the skirts — the raster window uses it as-is. Stays a
	 *  double FBox and stays WORLD: it is one per scope and the raster wants no conversion. */
	UPROPERTY()
	FBox Bounds{ ForceInit };
#endif

	/** Does this triangle of the owning mesh take part in the fit? */
	bool IsKept(int32 TID) const
	{
#if WITH_EDITORONLY_DATA
		return KeptTriangleBits.IsValidIndex(TID >> 3)
			&& (KeptTriangleBits[TID >> 3] & (1u << (TID & 7))) != 0;
#else
		return false;
#endif
	}

	/**
	 * "There is a fit to apply." The MASK carries the interior now, so an empty mask is empty even when a
	 * skirt exists — a skirt with nothing to fade FROM is not a fit.
	 *
	 * Whether a fit was WANTED is the actor's LandscapeFitMode, deliberately not mirrored here: the request
	 * belongs with the request.
	 */
	bool IsEmpty() const
	{
#if WITH_EDITORONLY_DATA
		return KeptTriangleBits.IsEmpty();
#else
		return true;
#endif
	}

	void Reset()
	{
#if WITH_EDITORONLY_DATA
		KeptTriangleBits.Reset();
		VertexOffset.Reset();
		SkirtPositions.Reset();
		SkirtTriangles.Reset();
		SkirtAlphas.Reset();
		LayerSkirtPositions.Reset();
		LayerSkirtTriangles.Reset();
		LayerSkirtAlphas.Reset();
		Bounds = FBox(ForceInit);
#endif
	}
};

/**
 * The scope's base mesh: the WHOLE continuous triangulation, with a zone per RENDERED triangle.
 *
 * NAMED "base mesh", not "surface", and that is a correction rather than taste — it stores more than the road.
 * The ROAD SURFACE is the EMITTED SUBSET of it, reachable through IsEmitted and never by iterating Triangles
 * raw: a consumer that loops the array gets the HOLES of the road with nothing to say it did.
 *
 * It stores the whole triangulation because two consumers want two different subsets and only one wants the
 * holes:
 *   - the ROAD SURFACE (projector, PCG) wants what the ops emit, so a junction eye is paved and a roundabout
 *     island is a hole;
 *   - the LANDSCAPE FIT wants the single CONTINUOUS footprint, holes included, or the original terrain stays
 *     inside a roundabout ring and pokes up through it.
 * One pool, two masks. Storing only the emitted set would force the landscape fit to keep a second copy —
 * which is the duplication this channel exists to remove.
 *
 * Vertices are post-ground-snap and at STREET LEVEL, never the sidewalk top: the kerb lift is a per-layer
 * displacement across a VERTICAL break, and neither consumer follows it. A lane reports its own lift through
 * FRoadSnapshotPoint::HeightOffset; terrain must not climb a vertical break.
 *
 * OPT-IN, DEFAULT OFF — the cost is quadratic in 1/TargetEdgeLength, and that dial is turned for mesh quality,
 * not for this. Absence is a DECLARED state (Residency), never an empty array a consumer has to interpret.
 */
USTRUCT()
struct FRoadSnapshotBaseMesh
{
	GENERATED_USTRUCT_BODY()

	/** Zone slot meaning "no surface op emits this triangle" — a HOLE in the road, still part of the
	 *  continuous footprint. A separate mask would be a second array saying what this one already can. */
	static constexpr uint8 NotEmitted = 0xFF;

	UPROPERTY()
	ERoadSurfaceResidency Residency = ERoadSurfaceResidency::Absent;

	/** Scope-local, post-ground-snap, street level. Shares FRoadSnapshotScope::Origin. */
	UPROPERTY()
	TArray<FVector3f> Vertices;

	/**
	 * The WHOLE base triangulation, emitted or not — PACKED to 16-bit indices, 6 bytes a triangle.
	 *
	 * Triangles are the single largest thing in the snapshot (measured: 180 KB of 315 KB on a junction), and
	 * they are indices into an array that has never come close to 65 535 entries — 8 100 on that same
	 * junction, an eightfold margin. Halving them is the cheapest 30 % this structure has.
	 *
	 * Read it through NumTriangles()/GetTriangle(): when a scope DOES exceed the 16-bit range the capture
	 * fills TrianglesWide instead, and a consumer indexing this array directly would silently see none.
	 */
	UPROPERTY()
	TArray<FRoadSnapshotTri16> Triangles;

	/**
	 * 32-bit fallback, populated ONLY when the scope has more than 65 535 vertices; empty otherwise, and the
	 * two are never both non-empty.
	 *
	 * A guard rather than a "cannot happen": silently truncating an index does not lose a triangle, it points
	 * it at the WRONG VERTEX — holes and folds in the surface, with nothing logged anywhere. The margin is
	 * eightfold on the roads measured, and a merged multi-kilometre scope is exactly the case nobody tries
	 * until a customer does.
	 */
	UPROPERTY()
	TArray<FIntVector> TrianglesWide;

	/**
	 * Index into Zones, 1:1 with Triangles; NotEmitted where no surface op renders the triangle.
	 *
	 * A triangle's zone is NOT single-valued in the build — measured at 95 and 108 triangles claimed by
	 * polygons of DIFFERENT zones on the test maps — so it is resolved by the OPS' own order
	 * (GatherSurfacePolygonsSorted, Driving then Sidewalk) with first-writer-wins. That is the rule the
	 * renderer resolves them by; any other tie-break paints a different picture from the mesh.
	 *
	 * uint8 minus the sentinel caps a scope at 255 distinct zones. The capture ENSURES that, never truncates.
	 */
	UPROPERTY()
	TArray<uint8> TriangleZones;

	UPROPERTY()
	TArray<FRoadZoneType> Zones;

	/**
	 * WHO WON EACH TRIANGLE — an index into Owners, or NoOwner.
	 *
	 * The zone above says what a triangle IS; this says whose it is, which is a different question and the one
	 * the build answers and then used to throw away. Several polygons genuinely claim the same triangle at a
	 * junction, and the ops resolve it by a priority sort plus first-writer-wins; nothing downstream could see
	 * that decision, so every consumer needing "which lane is this" had to re-derive it by projecting onto
	 * centre lines and guessing — accurate in the middle of a lane and worst exactly at a seam, where two lanes
	 * are equidistant and the answer matters most.
	 *
	 * OPTIONAL, like the lift: a snapshot from before the channel carries neither array and every consumer
	 * falls back to what it did before, which is why adding it breaks nothing.
	 */
	UPROPERTY()
	TArray<uint16> TriangleOwners;

	UPROPERTY()
	TArray<FRoadSnapshotOwner> Owners;

	/** Read TriangleOwners through this: 0xFFFF is "no owner", which is a real state (an eye, an unclaimed
	 *  triangle, a snapshot from before the channel), not a missing value. */
	static constexpr uint16 NoOwner = 0xFFFF;

	/**
	 * Z BEFORE ground snap, scope-local, 1:1 with Vertices when present.
	 *
	 * Not a debug channel: the landscape fit is defined on it, because fitting the terrain to the SNAPPED road
	 * while the road snaps to the terrain is the feedback loop that walks both downhill. Empty when the build
	 * ran no ground snap — test its own size, never assume it.
	 */
	UPROPERTY()
	TArray<float> PreSnapZ;

	/**
	 * KERB LIFT: how far the RENDERED surface sits above these vertices, cm, 1:1 with Vertices when present.
	 *
	 * The pool is at STREET LEVEL everywhere and deliberately so — FSidewalksOp displaces its own layer along
	 * the vertex normal instead of raising the shared surface, because the landscape fit targets the
	 * continuous surface and terrain must not climb a vertical break. The consequence is that sampling Z off
	 * this mesh under a 15 cm kerb returns street level, which put every prop scattered on a pavement 15 cm
	 * into it. The lane centre lines never had the problem: FRoadSnapshotPoint::HeightOffset already carries
	 * the same number, folded into their stored position.
	 *
	 * Read it through LiftAt(TID, Bary) — NEVER by interpolating this array on its own. See IsLifted().
	 */
	UPROPERTY()
	TArray<float> VertexLift;

	/**
	 * Which triangles the lift APPLIES to, one packed bit each, 1:1 with the triangle count when present.
	 *
	 * THE KERB IS A DISCONTINUITY, and this mask is what expresses it. A vertex row on the kerb seam belongs
	 * to the driving lane AND to the pavement: it carries 0 from one side and the full lift from the other,
	 * and BOTH are correct. A per-vertex channel alone cannot say that, so whoever reads it has to pick — and
	 * picking the max shipped once already: the row rose for everybody, the lane's own triangles interpolated
	 * it inward, and the carriageway came back as a ramp measured at exactly 7.5 cm across a 350 cm lane.
	 *
	 * Resolving by TRIANGLE removes the choice. A triangle belongs to one surface polygon, so the lane's
	 * triangles read zero even on the shared row while the pavement's read the stored value, and the kerb
	 * stays a vertical step — which is what the geometry actually is.
	 *
	 * Packed rather than TArray<bool> (8x), and not TBitArray, which UHT cannot reflect. Same idiom as
	 * FRoadSnapshotLandscape::KeptTriangleBits.
	 */
	UPROPERTY()
	TArray<uint8> LiftedTriangleBits;

	/**
	 * Landscape fitting, expressed OVER the arrays above. Nested rather than a sibling on the scope because
	 * every field of it is an index or a parallel array into this struct — an instance handed out alone is
	 * meaningless. Nesting says that in the type instead of in a comment, and removes a state that would
	 * otherwise need declaring ("a fit was wanted but there is no pool to index").
	 */
	UPROPERTY()
	FRoadLandscapeMesh Landscape;

	/** THE triangle count — never Triangles.Num(), which is zero on a wide scope. */
	int32 NumTriangles() const { return TrianglesWide.IsEmpty() ? Triangles.Num() : TrianglesWide.Num(); }

	/** THE triangle accessor. The packing is an encoding, and no consumer should have to know which one. */
	FIntVector GetTriangle(int32 TID) const
	{
		if (!TrianglesWide.IsEmpty())
		{
			return TrianglesWide[TID];
		}
		const FRoadSnapshotTri16& Tri = Triangles[TID];
		return FIntVector(Tri.A, Tri.B, Tri.C);
	}

	bool IsPresent() const { return Residency == ERoadSurfaceResidency::Present && NumTriangles() > 0; }

	/**
	 * True when this channel holds ANY geometry — the surface, or merely the vertex pool.
	 *
	 * The two are captured separately: the pool is unconditional (the contours and the lane borders index into
	 * it), the triangulation is opt-in. So `IsPresent()` answers "is there a surface" and this answers "is
	 * there anything here to lose", which is what a stripping pass has to ask before deciding whether it
	 * dropped something worth declaring.
	 */
	bool HasAnyGeometry() const { return !Vertices.IsEmpty() || NumTriangles() > 0; }

	/**
	 * The Z the LANDSCAPE FIT is defined on: pre-ground-snap where the snap ran, the stored Z otherwise.
	 *
	 * Pre-snap deliberately — fitting the terrain to the SNAPPED road while the road snaps to the terrain is
	 * the feedback loop that walks both downhill. Scope-local, like everything else here.
	 */
	float BaseZLocal(int32 VID) const
	{
		return PreSnapZ.IsValidIndex(VID) ? PreSnapZ[VID] : Vertices[VID].Z;
	}

	/** THE road-surface test. Iterating Triangles without it yields the footprint, holes included. */
	bool IsEmitted(int32 TID) const
	{
		return TriangleZones.IsValidIndex(TID) && TriangleZones[TID] != NotEmitted;
	}

	/** Does the kerb lift apply to this triangle? See LiftedTriangleBits for why this is per TRIANGLE. */
	bool IsLifted(int32 TID) const
	{
		return LiftedTriangleBits.IsValidIndex(TID >> 3)
			&& (LiftedTriangleBits[TID >> 3] & (1u << (TID & 7))) != 0;
	}

	/**
	 * Who claimed this triangle, or null.
	 *
	 * NULL IS THE ORDINARY ANSWER in three cases, and a consumer must handle it rather than treat it as a
	 * fault: a snapshot from before the channel, a triangle nothing claimed, and the eye of a junction on a
	 * build that recorded it as unowned. Ask this, never TriangleOwners directly — the sentinel and the two
	 * empty-array states are exactly what the accessor exists to hide.
	 */
	const FRoadSnapshotOwner* OwnerOf(int32 TID) const
	{
		if (!TriangleOwners.IsValidIndex(TID))
		{
			return nullptr;
		}
		const uint16 Index = TriangleOwners[TID];
		return Owners.IsValidIndex(Index) ? &Owners[Index] : nullptr;
	}

	/**
	 * The kerb lift at a point inside a triangle, given its barycentric weights — THE one way to read it.
	 *
	 * Zero on a triangle the lift does not apply to, which is what keeps a lane flat along a shared kerb row,
	 * and zero on a snapshot captured before this channel existed: an absent channel means "no lift known",
	 * i.e. exactly the behaviour that shipped before it, rather than a broken read.
	 */
	float LiftAt(int32 TID, const FVector& Bary) const
	{
		if (!IsLifted(TID) || VertexLift.IsEmpty())
		{
			return 0.0f;
		}

		const FIntVector Tri = GetTriangle(TID);
		float Lift = 0.0f;
		for (int32 k = 0; k < 3; ++k)
		{
			if (!VertexLift.IsValidIndex(Tri[k]))
			{
				return 0.0f;
			}
			Lift += VertexLift[Tri[k]] * static_cast<float>(Bary[k]);
		}
		return Lift;
	}

	/** Parallel arrays are an invariant, not a hope — assert it at the boundary, not per triangle. */
	bool IsConsistent() const
	{
		// Exactly one encoding is populated: both non-empty would make NumTriangles() prefer one arbitrarily.
		bool bOk = !(!Triangles.IsEmpty() && !TrianglesWide.IsEmpty())
			&& TriangleZones.Num() == NumTriangles()
			&& (PreSnapZ.IsEmpty() || PreSnapZ.Num() == Vertices.Num());

		// ONE CHECK THAT IS NOT ABOUT LENGTHS, and it is here because every other clause in this function is.
		// A length-only invariant is structurally blind to a change of the element TYPE: when Triangles went
		// from FIntVector to FRoadSnapshotTri16, the tagged-property loader created the old COUNT of
		// default-constructed elements and then refused to convert them (FArrayProperty::ConvertFromType calls
		// EmptyAndAddValues BEFORE conversion, and CannotConvert rolls nothing back). The result was N
		// triangles of (0,0,0) — every length agreed, IsPresent() and IsConsistent() both passed, and the
		// landscape fit flattened a ring of falloff around a road whose interior was degenerate.
		//
		// A zero-area triangle is legal in principle and never produced here in practice, so a run of them at
		// the head is the signature of exactly that failure. Bounded rather than exhaustive: this runs per
		// consumer per query in some paths, and the failure is wholesale — a partially converted array does
		// not exist.
		if (bOk && NumTriangles() > 0)
		{
			const int32 NumProbed = FMath::Min(NumTriangles(), 8);
			int32 NumDegenerate = 0;
			for (int32 TID = 0; TID < NumProbed; ++TID)
			{
				const FIntVector Tri = GetTriangle(TID);
				NumDegenerate += (Tri.X == Tri.Y && Tri.Y == Tri.Z) ? 1 : 0;
			}
			// Pinned by MetaRoad.Snapshot.UsableMeshIsMoreThanLengths: without this clause a triangle array
			// that survived a type change as all-zero elements passes every length check.
			bOk &= (NumDegenerate < NumProbed);
		}

		// The lift is OPTIONAL — a snapshot captured before the channel existed has neither array and reads
		// as "no lift known", which is the pre-channel behaviour rather than a fault. Present, it must be
		// whole: a mask without values would lift by zero, and values without a mask would lift NOTHING,
		// and both look exactly like the bug this channel was added to fix.
		// The owner channel is optional and, like the lift, must be EMPTY OR WHOLE: a per-triangle index array
		// with no table behind it addresses nothing, and a table with no indices names nobody. Both halves
		// present, every index must be in range — an out-of-range one reads as a different lane rather than as
		// a fault, which is the failure this channel exists to remove.
		bOk &= TriangleOwners.IsEmpty() == Owners.IsEmpty();
		if (bOk && !TriangleOwners.IsEmpty())
		{
			bOk &= TriangleOwners.Num() == NumTriangles();
			if (bOk)
			{
				for (const uint16 Index : TriangleOwners)
				{
					if (Index != NoOwner && !Owners.IsValidIndex(Index))
					{
						bOk = false;
						break;
					}
				}
			}
		}

		bOk &= VertexLift.IsEmpty() == LiftedTriangleBits.IsEmpty();
		if (!VertexLift.IsEmpty())
		{
			bOk &= VertexLift.Num() == Vertices.Num()
				&& LiftedTriangleBits.Num() == FMath::DivideAndRoundUp(NumTriangles(), 8);
		}
#if WITH_EDITORONLY_DATA
		if (!Landscape.IsEmpty())
		{
			// The fit indexes THESE arrays, so its own sizes are part of this struct's invariant — and it is
			// defined on the pre-snap Z, which must therefore exist wherever a fit does.
			bOk &= Landscape.KeptTriangleBits.Num() == FMath::DivideAndRoundUp(NumTriangles(), 8)
				&& Landscape.VertexOffset.Num() == Vertices.Num();
		}
#endif
		return bOk;
	}

	void Reset()
	{
		Residency = ERoadSurfaceResidency::Absent;
		Vertices.Reset();
		Triangles.Reset();
		TrianglesWide.Reset();
		TriangleZones.Reset();
		Zones.Reset();
		TriangleOwners.Reset();
		Owners.Reset();
		PreSnapZ.Reset();
		VertexLift.Reset();
		LiftedTriangleBits.Reset();
		Landscape.Reset();
	}
};

/** Snapshot of one (AMetaRoad, SubGroup) build scope. */
USTRUCT()
struct FRoadSnapshotScope
{
	GENERATED_USTRUCT_BODY()

	/** The build scope this data came from. NAME_None for a single-sub-group actor. */
	UPROPERTY()
	FName SubGroup;

	/** This scope's share of FRoadSnapshot::CapturedSeamDigest -- see there. Carried from the build that
	 *  produced the scope, never recomputed. */
	UPROPERTY()
	uint64 SeamDigest = 0;

	/** True when the build of THIS scope could not reach a connected road. */
	UPROPERTY()
	bool bSeamInputsIncomplete = false;

	/**
	 * World anchor every FVector3f in this scope is relative to. Double, and the only double position in the
	 * model. ONE per scope, shared by lanes, borders and contours: a second origin is a second thing to get
	 * wrong, and nothing here spans far enough to need one.
	 *
	 * Zero on a snapshot committed before this field existed, which is self-consistent (the stored floats are
	 * then absolute world) but loses precision in the far field — hence the forced re-stale on load.
	 */
	UPROPERTY()
	FVector Origin = FVector::ZeroVector;

	UPROPERTY()
	TArray<FRoadSnapshotSpline> Splines;

	/** World AABB of the stored geometry (boundaries + lane polylines). */
	UPROPERTY()
	FBox Bounds{ ForceInit };

	UPROPERTY()
	TArray<FRoadSnapshotBoundary> Boundaries;

	/**
	  * Dropped curbs in this scope, from BOTH hosts — the lane attribute and the closed rings.
	  *
	  * Needs no base mesh: these are positions, not indices into one, so a road whose surface was stripped
	  * or never captured still knows where its ramps are.
	  */
	UPROPERTY()
	TArray<FRoadSnapshotCurbCut> CurbCuts;

	/**
	 * The base mesh, and inside it the road surface (its emitted subset). Check Residency, never IsEmpty:
	 * "the channel is off" and "the build produced nothing" are different answers.
	 */
	UPROPERTY()
	FRoadSnapshotBaseMesh BaseMesh;

	// The landscape fit lives INSIDE BaseMesh (BaseMesh.Landscape), because it is a modifier over that mesh
	// rather than a mesh of its own. It used to be a sibling here, carrying a duplicate copy of the geometry.

	// THE one way to read a position out, and the one way to put one in. Adding Origin at a call site is
	// how one of the twenty call sites ends up not adding it.
	FVector ToWorld(const FVector3f& Local) const { return Origin + FVector(Local); }
	FVector ToWorld(const FRoadSnapshotPoint& Point) const { return ToWorld(Point.Position); }
	FVector3f ToLocal(const FVector& World) const { return FVector3f(World - Origin); }

	/**
	 * A mesh vertex in world space, by VID — the one way to read anything the contours and the lane borders
	 * store, now that both are index chains.
	 *
	 * RANGE-CHECKED rather than trusting the index, and the reason is a real state rather than paranoia: a
	 * scope loaded with Residency NotLoaded has its indices and none of its vertices. HasMeshVertices() is
	 * the question to ask FIRST; this returns the origin on a miss so a stray read is visible as a pile of
	 * geometry at the anchor rather than as a crash or as garbage.
	 */
	FVector VertexWorld(int32 VID) const
	{
		return BaseMesh.Vertices.IsValidIndex(VID) ? ToWorld(BaseMesh.Vertices[VID]) : Origin;
	}

	/** True when the index chains below can actually be resolved. */
	bool HasMeshVertices() const { return !BaseMesh.Vertices.IsEmpty(); }

	/**
	 * THE ONE DOOR to the surface: the base mesh if it is both present and internally consistent, else null.
	 *
	 * IsConsistent() states the invariant completely, and used to be a free function nobody was obliged to
	 * call — two consumers of six did. The one that did not is the one whose failure is DESTRUCTIVE rather
	 * than merely empty: the landscape fit re-spelled a single clause of it by hand (the VertexOffset length)
	 * and lost the other (the mask sized to the triangle count), and a mask that had drifted simply read as
	 * "this triangle is not in the fit" — a smaller interior, a full skirt, and no message anywhere.
	 *
	 * Returning a pointer rather than a bool is the point: it cannot be ignored the way a predicate can.
	 */
	const FRoadSnapshotBaseMesh* GetUsableMesh() const
	{
		return (BaseMesh.IsPresent() && BaseMesh.IsConsistent()) ? &BaseMesh : nullptr;
	}

	/** One point of one contour, world space. */
	FVector BoundaryPointWorld(const FRoadSnapshotBoundary& Boundary, int32 Index) const
	{
		return VertexWorld(Boundary.VertexIDs[Index]);
	}

	/**
	 * One point of one LANE BORDER, world space, ON THE RENDERED SURFACE — the pool position plus the kerb
	 * lift this lane sees at that entry.
	 *
	 * THE reason to prefer this over VertexWorld for a border: the pool is at street level everywhere by
	 * design (the landscape fit needs a continuous surface), so a pavement's own edge reads a whole kerb below
	 * the pavement without this. The lift is stored per ENTRY because the row is shared with the lane on the
	 * other side of the kerb — see FRoadSnapshotLane::InnerBorderLift.
	 *
	 * Falls back to street level when the lift channel is absent (a snapshot from before it), which is the
	 * pre-channel behaviour rather than a wrong answer.
	 */
	FVector BorderPointWorld(const FRoadSnapshotLane& Lane, bool bOuter, int32 Index) const
	{
		const TArray<int32>& Chain = bOuter ? Lane.OuterBorder : Lane.InnerBorder;
		const TArray<float>& Lifts = bOuter ? Lane.OuterBorderLift : Lane.InnerBorderLift;

		FVector World = VertexWorld(Chain[Index]);
		// Length-checked against the CHAIN rather than trusted: the two are written together, and a mismatch
		// means the snapshot was written by a version that did not know about one of them.
		if (Lifts.Num() == Chain.Num() && Lifts.IsValidIndex(Index))
		{
			World.Z += Lifts[Index];
		}
		return World;
	}
};

/**
 * The whole per-actor snapshot: every scope plus the staleness state. Written only by the build
 * commit (IRoadMeshBuildHost::TryCommitRoadSnapshot) and by MetaRoad::MarkRoadDirty (bStale).
 */
USTRUCT()
struct FRoadSnapshot
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY()
	TArray<FRoadSnapshotScope> Scopes;

	/** Incremented on every commit — cheap change detection for consumers (ZoneGraph hash, PCG caching). */
	UPROPERTY()
	uint32 Revision = 0;

	/** True = the road changed since Scopes were last committed (set by MetaRoad::MarkRoadDirty). */
	UPROPERTY()
	bool bStale = true;

	/**
	 * The owning actor's transform at the moment these Scopes were committed.
	 *
	 * All snapshot geometry resolves to WORLD space, so moving the actor invalidates every point in it — and
	 * nothing recomputes them: MarkRoadDirty only raises bStale, and a transform change does not even go
	 * through it. Without this a consumer has no way to notice, and places its props at the road's old
	 * location, which reads as a bug in the consumer rather than as stale data.
	 *
	 * The pair below is RAW STORAGE — ask CheckPlacement(), never these two directly. "Absence is a declared
	 * state" is the rule this model follows everywhere (see ERoadSnapshotPlacement); a companion bool is the
	 * same statement in a weaker spelling, and the accessor is what makes the three cases exhaustive so a
	 * consumer cannot silently read "unknown" as "unmoved".
	 */
	UPROPERTY()
	FTransform CapturedActorTransform = FTransform::Identity;

	/** True once CapturedActorTransform has actually been written — see its note about legacy snapshots. */
	UPROPERTY()
	bool bHasCapturedActorTransform = false;

	/**
	 * Unknown (legacy snapshot) / Matches / Moved. Unknown is NOT Matches.
	 *
	 * The default tolerance is GENEROUS on purpose: this is not a precision test, it is "did somebody drag
	 * the actor". A sub-millimetre difference from a serialisation round trip must not condemn a whole road.
	 */
	ERoadSnapshotPlacement CheckPlacement(const FTransform& CurrentActorTransform, double Tolerance = 0.1) const
	{
		if (!bHasCapturedActorTransform)
		{
			return ERoadSnapshotPlacement::Unknown;
		}
		return CurrentActorTransform.Equals(CapturedActorTransform, Tolerance)
			? ERoadSnapshotPlacement::Matches
			: ERoadSnapshotPlacement::Moved;
	}

	/**
	 * A hash of everything this road's build gathered from the roads it is CONNECTED to -- the seam frames,
	 * the texture origins, the external cross-section profiles, and the neighbours it flagged.
	 *
	 * WHY A ROAD NEEDS TO REMEMBER SOMETHING ABOUT ITS NEIGHBOURS AT ALL. Two joined roads are two separate
	 * meshes that must read as one surface, and each side derives its half from the OTHER side's authored
	 * data. So an edit to road A changes what road B's mesh should be, while changing nothing inside B --
	 * and MarkRoadDirty is actor-scoped, so B is never told. This is what lets the question be asked the
	 * other way round: recompute the digest, compare, and B knows whether it is still correct.
	 *
	 * A HASH AND NOT THE DATA. The alternative is storing the neighbours' inputs and diffing them, which
	 * doubles the snapshot's cross-actor surface and invites a consumer to read them as truth. Nothing needs
	 * the values; the only question ever asked is "same as when I was built".
	 *
	 * The pair below is RAW STORAGE -- ask CheckSeamInputs(), never these two directly. Same rule as
	 * CapturedActorTransform above, and for the same reason.
	 */
	UPROPERTY()
	uint64 CapturedSeamDigest = 0;

	/** True once CapturedSeamDigest has actually been written -- a snapshot committed before this existed
	 *  has none, and must not read as agreeing. */
	UPROPERTY()
	bool bHasCapturedSeamDigest = false;

	/**
	 * Unknown (legacy snapshot) / Matches / Changed / Incomplete. FOUR states, and the fourth is the one a
	 * three-state version gets wrong: a build whose neighbour was not loaded produced a correct digest of an
	 * INCOMPLETE gather, and that road genuinely needs rebuilding once the cell loads. Reading it as Matches
	 * would leave the seam torn with nothing to point at.
	 */
	ESeamInputState CheckSeamInputs(uint64 CurrentDigest) const
	{
		if (!bHasCapturedSeamDigest)
		{
			return ESeamInputState::Unknown;
		}
		if (bSeamInputsIncomplete)
		{
			return ESeamInputState::Incomplete;
		}
		return CapturedSeamDigest == CurrentDigest ? ESeamInputState::Matches : ESeamInputState::Changed;
	}

	/** True when the build that produced CapturedSeamDigest could not reach a connected road. */
	UPROPERTY()
	bool bSeamInputsIncomplete = false;

	const FRoadSnapshotScope* FindScope(FName SubGroup) const
	{
		return Scopes.FindByPredicate([SubGroup](const FRoadSnapshotScope& Scope) { return Scope.SubGroup == SubGroup; });
	}

	bool HasData() const
	{
		for (const FRoadSnapshotScope& Scope : Scopes)
		{
			if (Scope.Splines.Num() || Scope.Boundaries.Num())
			{
				return true;
			}
		}
		return false;
	}

	/** True when any scope was loaded without the surface it was built with — transient storage. */
	bool HasUnloadedSurface() const
	{
		for (const FRoadSnapshotScope& Scope : Scopes)
		{
			if (Scope.BaseMesh.Residency == ERoadSurfaceResidency::NotLoaded)
			{
				return true;
			}
		}
		return false;
	}

	/**
	 * The stored data does not match the road: edited since the last commit, never built, or loaded without
	 * the surface it needs. The single rule behind both the actor Details "Snapshot" row and the level-wide
	 * actionable message.
	 *
	 * The third case is what makes transient storage usable rather than mysterious: a road that loaded
	 * without its mesh has no contours and no lane borders either, and it reports itself as needing a
	 * rebuild through the same notice and the same button as every other reason.
	 */
	bool IsOutOfDate() const { return bStale || !HasData() || HasUnloadedSurface(); }

	/**
	 * Drops every geometry channel that is an INDEX CHAIN — the contours and the lane borders — leaving the
	 * lane centre lines, which are stored as positions and read the same in every version.
	 *
	 * For loading a package that predates `FMetaRoadCustomVersion::SnapshotIndexedContours`. Those chains
	 * were `TArray<FVector3f>` there and are `TArray<int32>` now, so nothing converts and they deserialize
	 * EMPTY — present, well-formed and meaningless.
	 *
	 * **`bStale` alone is not protection, and assuming it was is what crashed the editor.** Three consumers
	 * read a stale snapshot deliberately (ZoneGraph warns and builds anyway; the landscape fit does the same;
	 * PCG reports it per data and carries on), so "mark it stale and let the user rebuild" leaves them all
	 * walking a zero-length ring. ZoneGraph indexed `BoundaryPoints[Begin]` with `Begin == Num()` and took
	 * the whole editor down with it. An EMPTY channel is a state every consumer already handles; a
	 * half-migrated one is not.
	 */
	void DropIndexedGeometry()
	{
		for (FRoadSnapshotScope& Scope : Scopes)
		{
			Scope.Boundaries.Empty();
			for (FRoadSnapshotSpline& Spline : Scope.Splines)
			{
				for (FRoadSnapshotSection& Section : Spline.Sections)
				{
					// The per-entry lifts go with their chains: they are indexed BY THE CHAIN, not by a VID, so
					// keeping them would leave a parallel array describing entries that no longer exist.
					auto DropBorders = [](FRoadSnapshotLane& Lane)
					{
						Lane.InnerBorder.Empty();
						Lane.OuterBorder.Empty();
						Lane.InnerBorderLift.Empty();
						Lane.OuterBorderLift.Empty();
					};
					for (FRoadSnapshotLane& Lane : Section.LeftLanes)  { DropBorders(Lane); }
					for (FRoadSnapshotLane& Lane : Section.RightLanes) { DropBorders(Lane); }
				}
			}
		}
	}

	/**
	 * Drops what the cook mode says not to ship. Applied to a COPY at save time, never to the live actor.
	 *
	 * Dropping the base mesh sets its Residency to StrippedOnCook rather than clearing it to Absent, which is
	 * the whole reason that value exists: in a packaged game "the author never captured a surface" and "the
	 * author captured one and the cook settings dropped it" call for different messages, and a consumer that
	 * cannot tell them apart reports a packaging choice as missing data.
	 */
	void StripForCook(ERoadSnapshotCookMode Mode)
	{
		// TWO answers now, not three. "Lanes and contours without the mesh" died when contours became index
		// chains into it: what would have shipped is a set of indices addressing an empty array. The dropped
		// enumerator is migrated to Full by AMetaRoad::PostLoad, so this never sees it.
		if (Mode == ERoadSnapshotCookMode::None)
		{
			Scopes.Empty();
		}
	}

	/**
	 * Drops the base mesh from every scope, leaving a DECLARED absence — the shared half of two callers that
	 * mean different things: the cook (StrippedOnCook) and transient storage (NotLoaded).
	 *
	 * Note what goes with it: the contours and the lane borders are index chains into these vertices, so a
	 * scope stripped this way keeps its lane centre lines and nothing else that is geometric. **They are
	 * DROPPED here rather than left dangling**, and that is the whole reason this calls DropIndexedGeometry:
	 * the arrays live OUTSIDE FRoadSnapshotBaseMesh, so Reset() cannot reach them, and a chain left pointing
	 * into an emptied pool is not empty — VertexWorld is range-checked and answers Origin, so every ring comes
	 * back as N COINCIDENT POINTS AT THE ACTOR PIVOT. That reads as valid geometry to anything that does not
	 * check first: the ZoneGraph export built zones whose whole boundary was one point (with real lanes inside
	 * them, so its "empty zone" warning stayed quiet), FRoadProjector measured DistanceToEdge — a Blueprint
	 * call available on any road — to the pivot, and Get Road Lane Data emitted lane polygons there. Exactly
	 * one of the four consumers asked HasMeshVertices() first.
	 *
	 * So "no vertices" has ONE representation now, and it is the empty channel every consumer already handles.
	 * This is the same rule the SnapshotIndexedContours migration follows for the same reason (see
	 * DropIndexedGeometry): if the old bits mean nothing in the new state, DROP them — an empty channel is a
	 * state everyone handles, a half-valid one is not.
	 *
	 * The test is HasAnyGeometry, deliberately NOT IsPresent: a road no consumer reads still carries the
	 * VERTEX POOL, and dropping that costs it its contours just the same. Asking "was there a surface" would
	 * stamp such a scope Absent — "nobody asked for one" — while it silently lost the rings it did have.
	 */
	void StripSurface(ERoadSurfaceResidency Reason)
	{
		for (FRoadSnapshotScope& Scope : Scopes)
		{
			const bool bHadGeometry = Scope.BaseMesh.HasAnyGeometry();
			Scope.BaseMesh.Reset();
			Scope.BaseMesh.Residency = bHadGeometry ? Reason : ERoadSurfaceResidency::Absent;
		}

		// The pool and everything indexing into it go together. See the note above: this is not tidiness, it is
		// what stops four consumers from reading a ring of coincident points as a real contour.
		//
		// Pinned by MetaRoad.Snapshot.StripDropsIndexChains and MetaRoad.ZoneGraph.StrippedScopeBuildsNoZone;
		// removing this line reproduces the shipped state exactly — 1 contour and 40 border indices addressing
		// an emptied pool, and a ZoneGraph zone whose whole boundary collapses onto the actor pivot.
		DropIndexedGeometry();
	}
};
