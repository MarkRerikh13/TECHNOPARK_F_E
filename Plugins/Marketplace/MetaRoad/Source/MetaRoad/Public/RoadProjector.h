/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadTypes.h"
#include "RoadSnapshot.h"

#include "RoadProjector.generated.h"

class AMetaRoad;

/**
 * The answer to "what road is at this point" — the reverse of everything else the road data does.
 *
 * Identity and GEOMETRY only. Attribute VALUES (a speed limit, a signal) are deliberately absent: the snapshot
 * does not carry them, and the stage that would have put them there was dropped once runtime road generation
 * became the plan. A consumer that needs one joins this identity against Get Road Attribute Keys.
 */
USTRUCT(BlueprintType)
struct METAROAD_API FMetaRoadPointInfo
{
	GENERATED_BODY()

	/** A lane was resolved. False when nothing was within range, or no road had a built snapshot. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bFound = false;

	/** The point lies WITHIN the resolved lane's width. False = the lane is merely the nearest one. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bInsideLane = false;

	/**
	 * The point lies on the road SURFACE, by the built contours — which is a different question from
	 * bInsideLane and answers the case no lane can: the paved middle of a junction belongs to no lane at all.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bInsideSurface = false;

	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FSoftObjectPath ActorReference;

	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FSoftObjectPath SplineRef;

	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FName SubGroup;

	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	int32 SectionIndex = INDEX_NONE;

	/** Signed, per the plugin convention: > 0 right of the reference line, < 0 left, 0 = none resolved. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	int32 LaneIndex = 0;

	/** Arc length from the spline start, at the projection. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double S = 0.0;

	/** Signed lateral offset from the lane's centre line [cm]. Same sign convention as ROffset. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double R = 0.0;

	/** Lateral position across the lane: 0 at the inner edge, 1 at the outer, 0.5 on the centre line. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double Alpha = 0.5;

	/** Lane width at this S [cm]. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double Width = 0.0;

	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FRoadZoneType ZoneType;

	/** The FRoadZone SUBTYPE — answers "is this driveable at all" without enumerating type names. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	TObjectPtr<const UScriptStruct> ZoneStruct;

	/** The lane runs with the spline direction. Point order already follows traffic. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bForward = false;

	/**
	 * The point is on a DROPPED KERB — the ramp where a pavement lowers to street level.
	 *
	 * ALONG THE ROAD, and the limit is worth knowing before leaning on it: a cut is recorded with its extent
	 * in S and the lane it sits on, so this answers "this stretch of this lane is ramped", not "this exact
	 * square metre is sloped". Laterally it means the lane, because the cut's own reach across the pavement
	 * is authored as a fraction whose two conventions are a fact about the attribute rather than the road.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bOnRamp = false;

	/** Distance to the nearest recorded curb cut's centre [cm], clamped to the search radius. A road with no
	 *  cuts — or a snapshot from before they were recorded — reports the clamp, never a false zero. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double DistanceToCurbCut = 0.0;

	/**
	 * Height of the BUILT surface under the query point, including the kerb lift.
	 *
	 * Blended ACROSS the lane from its three stored chains (inner border, centre line, outer border), so it
	 * carries the lateral tilt — the cross-section gutter and superelevation. Taking the centre line alone
	 * would hand a point at the kerb the height of the middle of the road, which on a road with a gutter is
	 * tens of centimetres out.
	 *
	 * Accuracy ALONG the road is still bounded by the snapshot's station spacing (a chord between samples).
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double SurfaceZ = 0.0;

	/** Road up-vector at the projection — carries superelevation, so props stand on a banked road. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FVector Normal = FVector::UpVector;

	/**
	 * Road forward at the projection, ALONG TRAFFIC — the lane's own direction, already negated on a lane
	 * that runs against the spline (bForward says which it was).
	 *
	 * The frame this comes out of was always here: the candidate slerps the lane's stored quaternion, which
	 * carries the full road frame. Only the up-vector was kept, so every consumer that wanted a heading had to
	 * rebuild one from a single axis — and FRotationMatrix::MakeFromZ answers that with an ARBITRARY yaw
	 * (on a level road it degenerates to a fixed world axis, so every prop faced the same way regardless of
	 * where the road went). Carrying the tangent costs one FVector and removes the guess.
	 *
	 * Zero-length when no lane was found; test bFound before building a frame from it.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FVector Forward = FVector::ZeroVector;

	/** 2D distance from the query point to the resolved lane's centre line [cm]. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double Distance2D = 0.0;

	// --- What the SURFACE TRIANGLE knows -----------------------------------------------------------------
	//
	// Present only where the base-mesh channel was captured (opt-in, off by default) AND the point is over an
	// emitted triangle. Everything above is answered from the lane polylines and needs no channel.

	/**
	 * True when the query landed on an emitted surface triangle, i.e. the three fields below are real.
	 *
	 * NOT the same question as bInsideSurface, and both are worth having: that one is point-in-contour and
	 * works with no base mesh at all, this one needs the channel and is what makes the zone/normal below
	 * meaningful. A point can be inside the contour with this false — the road was built without the channel.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	bool bOnEmittedSurface = false;

	/**
	 * The zone of the TRIANGLE under the point, which is a different answer from ZoneType above.
	 *
	 * ZoneType is the resolved LANE's own type. This one is what the build actually claimed at this spot, so
	 * it follows the RoadZone attribute's S-varying spans (a Parking stretch inside a Driving lane reports
	 * Parking here and Driving there), and it exists in places no lane covers — the paved middle of a
	 * junction, a wide pedestrian fill. That is the whole reason to capture the channel for scatter:
	 * "gravel on Shoulder only", "no manhole on a crosswalk".
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FRoadZoneType SurfaceZoneType;

	/**
	 * FACE normal of that triangle — faceted and exact, deliberately not the smooth road frame in `Normal`.
	 *
	 * The two answer different questions and neither replaces the other: `Normal` is the road's own up at
	 * this station (superelevation included) and is what stands a prop upright; this is the actual facet the
	 * point sits on, which is what a puddle, a runoff or a "flat enough" test needs. On a cross-section
	 * gutter they differ by the gutter's own slope, which is exactly the signal.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	FVector SurfaceNormal = FVector::UpVector;

	/** Angle between SurfaceNormal and world up [degrees]. 0 = level. Derived, but it is the quantity a
	 *  graph actually filters on, and deriving it downstream costs a maths node per point. */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double Slope = 0.0;

	/**
	 * 2D distance to the nearest edge of the paved area [cm] — the kerb, or the rim of a hole.
	 *
	 * UNSIGNED: which side of it the point is on is `bInsideSurface`, and one sign convention is enough.
	 * Available from the CONTOURS, so unlike the three fields above it does NOT need the base-mesh channel.
	 *
	 * It is what expresses "nothing within 50 cm of the edge" and "wear that fades from the kerb", neither
	 * of which any other field can approximate: a lane's own `Alpha` is lateral within ONE lane, so it says
	 * nothing about the lane beyond it, and at a junction it is meaningless.
	 *
	 * Clamped to the search radius rather than scanned to infinity — a point far from any road is far from
	 * any kerb, and a filter asking "> 50 cm" wants that to pass.
	 */
	UPROPERTY(BlueprintReadOnly, Category = MetaRoad)
	double DistanceToEdge = 0.0;
};

namespace MetaRoad
{
	/**
	 * Answers FMetaRoadPointInfo for arbitrary world points, against the BUILT road (the snapshot).
	 *
	 * Built once, queried many times — the whole reason it is a class and not a function. A point-by-point
	 * scan of every lane is quadratic, and a city is tens of thousands of lanes: without the index the query
	 * would work and be unusable, which is worse than not working.
	 *
	 * NOT related to URoadSplineComponent::LineTrace, and deliberately so. That one answers "which lane did
	 * the user click" from the AUTHORING model, because the draw tools must work on a road that has never been
	 * built. This one answers against the built surface, because a consumer placing geometry cares where the
	 * road IS, not where it was drawn. Two contracts, two data sources; neither should call the other.
	 */
	class METAROAD_API FRoadProjector
	{
	public:
		/** Adds a road's committed snapshot. Roads with no snapshot contribute nothing and are not an error. */
		void AddRoad(const AMetaRoad& Road);

		/** Builds the spatial index. Call once, after every AddRoad. */
		void Build();

		bool IsEmpty() const { return Lanes.IsEmpty(); }

		/** Number of roads whose snapshot was empty — the caller reports this ONCE, never per point. */
		int32 GetNumRoadsWithoutData() const { return NumRoadsWithoutData; }

		/**
		 * Take the lane from the surface's OWNER channel where it answers, instead of from the geometric search.
		 *
		 * The build resolves genuinely overlapping claims (priority sort, then first-writer-wins) and records
		 * the winner per triangle; the geometric rule — the most central lane among those containing the point
		 * — is a guess at the same thing, accurate mid-lane and worst exactly at a seam. So this is strictly
		 * the better answer where it is available, and it is still OFF by default.
		 *
		 * WHY OFF. It is not a correction of something broken, it is a different answer to a question that
		 * already had a defensible one: measured on a junction fixture, agreement with the build goes from 498
		 * of 582 triangles to 560, so about a TENTH of that junction's lane-owned surface reports a different
		 * lane index with this on. Content keys off that index — a graph filtering by lane scatters differently
		 * the moment it changes — so switching it on is the caller's decision, not a silent upgrade.
		 *
		 * Needs the base-mesh channel: the owners ride with the surface, so a road that stored none falls back
		 * to the geometric search whatever this is set to. Costs nothing to leave on for such a road.
		 *
		 * Query-time, so one index serves both answers — set it between queries if a caller wants both.
		 */
		void SetLaneFromSurface(bool bEnabled) { bLaneFromSurface = bEnabled; }
		bool IsLaneFromSurface() const { return bLaneFromSurface; }

		/**
		 * A SCOPE SEAM IS NOT A KERB, and treating it as one is a defect rather than a second opinion.
		 *
		 * A road is built per scope, and each scope's contour is a CLOSED ring — so the butt end where one
		 * scope meets its neighbour is part of both rings and lands in the edge index like any kerb. Every
		 * consumer of DistanceToEdge then sees a phantom edge straight across the carriageway at every joint:
		 * a graph filtering "at least N cm from the edge" cuts a 2N cm stripe out of a road that has no edge
		 * there. Measured on the shipped patch sample at N = 180, that is a 360 cm band with no patches in it.
		 *
		 * ON by default, and that is the difference from SetLaneFromSurface. That one is off because it is a
		 * different answer to a question which already had a defensible one. This one corrects an answer that
		 * contradicts its own contract: DistanceToEdge is documented as the distance to the edge of the PAVED
		 * AREA, and across a seam the paved area continues. The flag exists to restore the old answer, not to
		 * opt into the fix.
		 *
		 * BUILD-TIME, unlike SetLaneFromSurface: it decides what enters the edge index, so set it before
		 * Build(). Setting it afterwards does nothing until the next Build().
		 */
		void SetSeamsAreNotEdges(bool bEnabled) { bSeamsAreNotEdges = bEnabled; }
		bool AreSeamsNotEdges() const { return bSeamsAreNotEdges; }

		/**
		 * Contour segments dropped as scope seams [count]. Report it ONCE per execution, never per point.
		 *
		 * Both sides of a joint are dropped — each scope's cap is its own contour and each is tested on its
		 * own — so the count runs at roughly twice the number of segments across one joint. Zero while two
		 * scopes plainly meet is the signal that the test found no pavement on the far side: the caps are
		 * further apart than the probe offset, which is a build problem rather than an index one.
		 */
		int32 GetNumSeamSegmentsDropped() const { return NumSeamSegmentsDropped; }

		/**
		 * Resolves the road at a world location.
		 *
		 * MaxDistance bounds the search from the lane's EDGE, not its centre, so a wide lane is not favoured
		 * over a narrow one by the cutoff.
		 */
		FMetaRoadPointInfo Project(const FVector& Location, double MaxDistance = 5000.0) const;

	private:
		/** One lane's built geometry, copied BY VALUE — the snapshot is committed on the game thread while a
		 *  query may run off it. */
		struct FLane
		{
			TArray<FVector> Positions;
			TArray<double>  SOffsets;
			TArray<double>  Widths;
			TArray<FQuat>   Quats;

			/** The lane's lateral edges, kept for the HEIGHT blend only.
			 *
			 *  They are sampled INDEPENDENTLY of the centre line — different counts, different stations — so
			 *  they cannot be paired with it per station. Each is projected onto separately instead, which
			 *  needs no pairing at all. */
			TArray<FVector> InnerBorder;
			TArray<FVector> OuterBorder;

			FSoftObjectPath ActorReference;
			FSoftObjectPath SplineRef;
			FName SubGroup;
			int32 SectionIndex = INDEX_NONE;
			int32 LaneIndex = 0;
			FRoadZoneType Type;
			const UScriptStruct* ZoneStruct = nullptr;
			bool bIsForward = false;

			/** Stretches where the RoadZone attribute overrides Type. Empty on almost every lane. */
			TArray<FRoadSnapshotZoneSpan> ZoneSpans;

			/** Which lateral SIGN points at the lane's OUTER edge. Resolved by probing the stored inner
			 *  border rather than derived — see the note in the .cpp. */
			double OuterSign = 1.0;
		};

		/** A contour of the built surface, flattened to 2D. Holes point at their parent by index. */
		struct FRing
		{
			TArray<FVector2D> Points;
			bool bIsHole = false;
			int32 ParentIndex = INDEX_NONE;

			/**
			 * Which ingested scope this ring came from — needed ONLY to tell a scope seam from a real kerb.
			 *
			 * Two rings of the SAME scope may legitimately share a segment (a fill against its own hole);
			 * two rings of DIFFERENT scopes sharing one means the paved area continues across it. Without
			 * this the rule "a segment seen twice is a seam" would delete a genuine kerb wherever one
			 * scope's island rim happened to coincide with another scope's outer contour.
			 */
			int32 ScopeIndex = INDEX_NONE;

			/**
			 * World Z of each point, parallel to Points — kept ONLY so the seam test can say which deck a
			 * contour belongs to.
			 *
			 * Without it the test is flat: an overpass's kerb runs, in XY, straight across the paved area of
			 * the road underneath, so "paved on both sides" would be true and a real kerb would vanish from
			 * the edge index several hundred cm above the surface that answered for it.
			 *
			 * This is the pool height, WITHOUT the kerb lift — the lift lives on the triangles (see AddRoad)
			 * and a contour is a chain of vertex indices, not of triangles. It is a deck selector, never an
			 * answer: every comparison against it is banded far wider than any kerb.
			 */
			TArray<double> PointZ;
		};

		struct FSegmentRef
		{
			int32 LaneIndex = 0;
			int32 PointIndex = 0;
		};

		/** One segment of one contour — the same shape as FSegmentRef, deliberately a separate type so a
		 *  lane index and a ring index cannot be handed to the wrong grid. */
		struct FEdgeRef
		{
			int32 RingIndex = 0;
			int32 PointIndex = 0;
		};

		/**
		 * One triangle of a scope's EMITTED surface, in world space — the exact height source.
		 *
		 * Present only when the road was built with the base-mesh channel on, which is OFF by default. When it
		 * is absent the height falls back to blending the lane's three chains, which is right ON a lane and
		 * wrong anywhere no lane covers: the middle of a junction, a wide pedestrian fill. That is the whole
		 * reason this exists, and why its absence is reported rather than silently tolerated.
		 */
		struct FSurfaceTri
		{
			FVector A, B, C;

			/** The zone the BUILD claimed at this triangle — already resolved through the RoadZone attribute's
			 *  spans, so it is not derivable from the owning lane. Copied at ingest with the positions. */
			FRoadZoneType Zone;

			/** Index into Lanes of the lane the BUILD says owns this ground, or INDEX_NONE.
			 *
			 *  Resolved at ingest, where the snapshot's (spline, section, lane) indices and this index still
			 *  sit side by side. INDEX_NONE covers every ordinary case the channel does not answer: a snapshot
			 *  from before it existed, a junction eye, a crosswalk fill — and the query then falls back to the
			 *  geometric search, which is what it always did. */
			int32 OwnerLane = INDEX_NONE;
		};

		TArray<FLane> Lanes;
		TArray<FRing> Rings;
		TArray<FSurfaceTri> SurfaceTris;

		/** Curb cuts in world space, with the lane they belong to already resolved to a Lanes index
		  * (INDEX_NONE for a ring cut, which belongs to none). */
		struct FCurbCut
		{
			FVector Location = FVector::ZeroVector;
			double SOffset = 0.0;
			double HalfLength = 0.0;
			int32 LaneIndex = INDEX_NONE;
		};
		TArray<FCurbCut> CurbCuts;

		TMap<FIntPoint, TArray<FSegmentRef>> Grid;

		/** Triangle indices per cell, same cell size as the segment grid. Empty when no road had a surface. */
		TMap<FIntPoint, TArray<int32>> SurfaceGrid;

		/** Contour segments per cell, same cell size again. Holes are in here with the outers: the nearest
		 *  edge of the paved area is an edge whichever kind of ring it belongs to.
		 *
		 *  Read by DistanceToEdge and by nothing else — IsInsideSurface walks Rings directly — which is what
		 *  makes dropping the seam segments from here a change to one answer rather than to the index. */
		TMap<FIntPoint, TArray<FEdgeRef>> EdgeGrid;

		double CellSize = 500.0;

		int32 NumRoadsWithoutData = 0;

		/** Roads that HAD a snapshot but no base-mesh channel — the reason a height may be approximate. */
		int32 NumRoadsWithoutSurface = 0;

		/** See SetLaneFromSurface. Off, so an existing caller keeps the answer it had. */
		bool bLaneFromSurface = false;

		/** See SetSeamsAreNotEdges. ON, because the answer it replaces is wrong rather than merely different. */
		bool bSeamsAreNotEdges = true;

		/** See GetNumSeamSegmentsDropped. Filled by Build(). */
		int32 NumSeamSegmentsDropped = 0;

		/** Monotonic across every AddRoad, so FRing::ScopeIndex is unique over ROADS as well as sub-groups —
		 *  a seam between two actors is the case this whole mechanism is for. */
		int32 NumScopesIngested = 0;

	public:
		/**
		 * How many indexed roads carry no surface channel, so heights off their lanes are the chain blend
		 * rather than the mesh. Report it ONCE per execution, never per point.
		 */
		int32 GetNumRoadsWithoutSurface() const { return NumRoadsWithoutSurface; }

		/** True when at least one road contributed surface triangles. */
		bool HasSurface() const { return !SurfaceTris.IsEmpty(); }

		/**
		 * Exact height from the emitted surface, barycentric in the containing triangle. False when the point
		 * is outside every stored triangle — including when no road stored any.
		 *
		 * PUBLIC because "how high is the road at this XY" has more than one caller, and every extra spelling
		 * of it has been wrong in its own way: reading the authoring reference line ignores the gutter and the
		 * snap, interpolating a lane's centre polyline ignores the cross-slope, and taking the nearest lane
		 * is metres out in a junction eye. A consumer that already knows WHERE it wants a height — a feature
		 * vertex, an attribute key, a reconstructed lateral position — should ask this rather than grow a
		 * fourth. Project() is for consumers that do not yet know which road they are on.
		 *
		 * PASS QueryZ WHENEVER YOU HAVE ONE. The index is keyed on XY alone, so stacked roads (an overpass and
		 * the road under it) and the two sides of a kerb seam are all candidates for the same XY; without a
		 * height to compare against, the choice among them falls back to which triangle is more strictly
		 * interior, and exactly on a seam that is arbitrary. It is a TIE-BREAK only: a query with one
		 * containing triangle answers identically with and without it.
		 */
		bool SampleSurfaceZ(const FVector2D& Point, double& OutZ, const double* QueryZ = nullptr) const;

		/** Everything the surface triangle under one XY knows. */
		struct FSurfaceSample
		{
			double Z = 0.0;
			FVector Normal = FVector::UpVector;
			FRoadZoneType Zone;

			/** See FSurfaceTri::OwnerLane. INDEX_NONE is the ordinary "the ground does not say". */
			int32 OwnerLane = INDEX_NONE;
		};

		/** As SampleSurfaceZ, plus the triangle's zone and face normal. One walk, one containment test —
		 *  SampleSurfaceZ is this with the extras dropped, not a second implementation. QueryZ has the same
		 *  meaning here, and matters MORE: the zone and the normal of the wrong stacked road are wrong in ways
		 *  a height alone does not reveal. */
		bool SampleSurface(const FVector2D& Point, FSurfaceSample& Out, const double* QueryZ = nullptr) const;

		/**
		 * 2D distance to the nearest contour of the built surface [cm], or a negative value when no contour
		 * is indexed at all.
		 *
		 * UNSIGNED, and deliberately: which side the point is on is already answered by bInsideSurface, and a
		 * second sign convention is a second thing to get backwards. Holes count as edges — the inner rim of
		 * a roundabout island is as much a kerb as the outer one.
		 *
		 * MaxDistance bounds the search: past it the answer is clamped rather than scanned for, because a
		 * scatter filter asking "at least 50 cm from the edge" does not care whether the true answer is 40 m
		 * or 400.
		 */
		bool DistanceToEdge(const FVector2D& Point, double& OutDistance, double MaxDistance = 5000.0) const;

		/**
		 * The emitted surface triangles whose XY bounds meet Region — the AREA counterpart of the point query,
		 * over the same grid, the same triangle array and the same cell size.
		 *
		 * DELIBERATELY A SUPERSET. A triangle is registered in every cell its bounds span, so a returned one
		 * may miss Region entirely. Filtering here would be a second, coarser containment test beside the
		 * caller's exact one, and the two would disagree at the edges — which is the shape of a defect that
		 * only appears on slivers. The caller clips; the clip IS the test.
		 *
		 * Deduplicated, because a triangle spanning several cells is otherwise returned once per cell and a
		 * caller that missed that gets each fragment twice — coincident geometry rather than an obvious fault.
		 */
		void QuerySurfaceTriangles(const FBox2D& Region, TArray<int32>& OutIndices) const;

		/**
		 * The world corners of one indexed triangle, as returned by QuerySurfaceTriangles.
		 *
		 * Z ALREADY CARRIES THE KERB LIFT — it is baked into these copies at ingest (see AddRoad), which is
		 * what makes the lift a per-TRIANGLE property here as it is in the snapshot. A consumer must NOT add
		 * FRoadSnapshotBaseMesh::LiftAt on top: that reads the same centimetres twice, and on a pavement it
		 * reads them twice at the kerb only, so the surface comes out with a step where the road has none.
		 */
		void GetSurfaceTriangle(int32 Index, FVector& OutA, FVector& OutB, FVector& OutC) const;

		/**
		 * The zone the BUILD claimed at one indexed triangle — resolved at ingest, so it already follows the
		 * RoadZone attribute's S-varying spans rather than the owning lane's own type.
		 *
		 * This is the same answer FMetaRoadPointInfo::SurfaceZoneType gives for a point, asked per triangle
		 * so an AREA can be filtered before any geometry is cut. Without it a consumer has to cut first and
		 * discover afterwards that half its result is on the pavement.
		 */
		const FRoadZoneType& GetSurfaceTriangleZone(int32 Index) const;

	private:
		FIntPoint ToCell(const FVector2D& Point) const;
		bool IsInsideSurface(const FVector2D& Point) const;

		/** The containing triangle and its barycentric weights, or INDEX_NONE. The ONE place the walk, the edge
		 *  tolerance AND the rule for choosing among several containing triangles live; both public samplers
		 *  are thin readers of it. */
		int32 FindSurfaceTriangle(const FVector2D& Point, double& OutU, double& OutV, double& OutW,
		                          const double* QueryZ = nullptr) const;
	};
}
