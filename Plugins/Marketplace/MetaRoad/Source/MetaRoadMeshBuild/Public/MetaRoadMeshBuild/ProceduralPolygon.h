/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "RoadFeature.h"                 // FMagneticSpan (magnetized-fill span matching)
#include "Attributes/RoadLaneAttributeZone.h" // MetaRoad::FRoadLaneZoneSpan (the RoadZone lane attribute)
#include "MetaRoadMeshBuild/Geometry/Arrangement2d.h"      // GUIFlags::WasOverlaped — the other half of the flag space (static_assert below)
#include "Polygon2.h"
#include "CompGeom/Delaunay2.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "Util/ProgressCancel.h"
#include "MetaRoadMeshBuild/Utils/GeomUtils.h"
#include "RoadConstraintSink.h"

struct FRoadLaneAttributePolygonCustomizationValue;

namespace MetaRoad
{
	// SCOPED, not global — see the same note in Public/MetaRoadMeshBuild/Utils/MeshUtils.h. This header is the widest reach in the
	// plugin (70 of 285 .cpp files include it, directly or not), so its global directive was the single largest
	// namespace leak here. Strictly speaking it is redundant even scoped: :12 pulls Geometry/Arrangement2d.h,
	// which already opens UE::Geometry inside namespace MetaRoad. Kept explicit so this header does not depend
	// on a sibling fork's private choice.
	using namespace UE::Geometry;

	struct FProceduralPolygon;
	struct FRoadTriangulationData;
	class FRoadVertexTable;

	//~ The two write channels of the build, one per phase (MetaRoadMeshBuild/RoadArrangementBuilder.h). A polygon
	//~ holds a CONST Owner and receives these as parameters, so what it may write is decided by which phase it
	//~ is in, not by what it can reach.
	class FRoadArrangementBuilder;  // open phase: inserts
	struct FRoadCompletionSink;     // after Close(): the 3D lift + the published feature-line chains

	/**
	 * Which road zone an arrangement edge came from. OR-combined when inserts overlap, so a GID can only ever be used
	 * to EXCLUDE ("is CenterLine set?"), never to identify ("is this the driving surface?") — and note 0 is a valid
	 * value, meaning a zone that is neither Driving nor Sidewalk (Marking/Median/Parking/Tram, ProceduralPolygon.cpp).
	 *
	 * uint8 on purpose: Geometry/Arrangement2d.h reopens this namespace for GUIFlags::WasOverlaped, which sits at bit
	 * 8 precisely so it cannot collide with these. Keep zone bits inside 0-7; see the note there for the bug that
	 * arose when the two headers each guessed at free bits.
	 */
	namespace GUIFlags
	{
		static uint8 DrivingSurface = 1 << 0;
		static uint8 SidewalksSoft  = 1 << 1;
		static uint8 SidewalksHard  = 1 << 2;
		static uint8 CenterLine     = 1 << 3;

		static uint8 Other          = 1 << 7;

		// The two headers cannot merge (generic geometry must not depend on road zones), so the bit reservation is
		// enforced here instead of trusted: this is the one place that sees BOTH halves of the namespace.
		static_assert(WasOverlaped > (int32)MAX_uint8,
			"GUIFlags::WasOverlaped must stay above the uint8 zone bits (MetaRoadMeshBuild/Geometry/Arrangement2d.h). Overlapping them "
			"silently mislabels edges rather than failing -- which is exactly how the '1 < 31' aliasing bug survived.");
	}


	/**
	 * FRoadVertexInfo
	 */
	struct FRoadVertexInfo
	{
		const FProceduralPolygon * Poly;
		FRoadPosition Pos;
		double Alpha0;
		double Alpha1;
		int VID;
		/**
		 * This vertex sits on the SEAM of a closed-loop lane, where S is both 0 and the spline length.
		 *
		 * It was one value of a seven-value ERoadVertexInfoFlags (Inside / Outside / BeginCap / EndCap /
		 * LoopSeam / OverlapPoly / LoopPoly). The other six were written at every call site and READ NOWHERE --
		 * the whole channel had exactly four readers and all four tested LoopSeam. The argument was still
		 * mandatory, so every caller had to name a value that meant nothing, and the enum read as though the
		 * build tracked where a vertex came from. It does not.
		 *
		 * OR-combined across polygons, like the flags were: a vertex reached first as a cap and then as a seam
		 * is a seam. */
		bool bLoopSeam = false;
		double HeightOffset;
	};

	/**
	 * FArrangementVertex3d
	 */
	struct METAROADMESHBUILD_API FArrangementVertex3d
	{
		TMap<const FProceduralPolygon*, FRoadVertexInfo> Infos;
		FVector Vertex;
		FVector Normal;

		/**
		 * Per-VERTEX multiplier on the resolved sidewalk lift [0..1], MIN-combined across polygons — the shared
		 * "this vertex is cut down" channel used by the CLOSED-RING curb-cut hosts (looped road zone, sidewalk
		 * spline fill). 1.0 = untouched.
		 *
		 * It exists because the two consumers of the lift disagree by design: the sidewalk SURFACE takes the MAX
		 * of every polygon's HeightOffset at the vertex (FSidewalksOp), while a CURB takes the OWNING polygon's
		 * (RoadPolygonUtils::MakePolyline). A cut can only ever lower one polygon's HeightOffset, so wherever a
		 * ring coincides with another sidewalk polygon at full height the MAX cancelled the cut on the surface
		 * while the curb still dropped. A min-combined scale applied at BOTH sites cannot be cancelled.
		 *
		 * WRITTEN BY ONE STAGE, NEVER BY A POLYGON — BuildStages::ApplyCurbCuts, from the scope-wide
		 * FRoadTriangulationData::CurbCutSites. A ramp is a property of a PLACE: applied from the authoring
		 * polygon's FillVertexInfo (as it first was) it reached only that polygon's own vertices and stopped dead
		 * at the seam with the neighbouring lane, which is the bug this channel is now free of.
		 *
		 * The LANE host deliberately does NOT use it: FRoadLaneAttributeCurbCutValue::GetHeightOffset keeps
		 * baking its cut straight into FRoadVertexInfo::HeightOffset, so the lane path stays bit-identical (its
		 * scale simply remains 1.0).
		 */
		double HeightScale = 1.0;

		/** MIN-combine a cut factor into HeightScale (cuts compose multiplicatively only through the strongest). */
		void ApplyHeightScale(double InScale) { HeightScale = FMath::Min(HeightScale, InScale); }

		/**
		 * How far this vertex is lowered by the EDGE PROFILE (gutter), in cm, >= 0. Subtracted from Vertex.Z once,
		 * after the OverlapRadius kernel and before FinalizeVertexGeometry.
		 *
		 * Kept SEPARATE from Vertex.Z rather than folded straight into it, because Snap to Ground overwrites Z
		 * outright on the game thread -- ApplyGroundSnap re-applies this so the profile survives, and traces from
		 * Vertex.Z + ProfileDrop so a deep drop cannot walk the trace window out of SnapTraceHeightAbove.
		 */
		double ProfileDrop = 0.0;

		/**
		 * How far this vertex is displaced by the SURFACE NOISE, in cm, SIGNED -- the worn-road roughening.
		 * Added to Vertex.Z once, immediately after the edge profile is subtracted.
		 *
		 * Kept separate from Vertex.Z for the two reasons ProfileDrop is, and it inherits both:
		 *  - the cotan smoothing is a low-pass filter over Z and this field is exactly the sharp, deliberately
		 *    authored detail it removes, so FinalizeVertexGeometry takes it OFF before the solve and puts it
		 *    back after. Without that the noise is erased silently, and only on scopes holding more than one
		 *    spline (the gate the smoothing runs behind) -- which reads as "the noise works on some roads".
		 *  - Snap to Ground overwrites Z outright on the game thread; ApplyGroundSnap re-applies this so the
		 *    bumps survive the terrain trace, and traces from the un-noised height so a peak cannot walk the
		 *    trace window out of SnapTraceHeightAbove.
		 *
		 * Signed where ProfileDrop is not: a gutter only ever lowers, noise goes both ways.
		 */
		double NoiseOffset = 0.0;
	};

	/**
	 * ERoadPolygonType
	 */
	enum ERoadPolygonType
	{
		RoadLane,
		SplineLoop,
		Simple,
		FeatureLine
	};

	/**
	 * FLineInfo 
	 * Notes:
	 * If VID_B == -1 means the line contain only one point (VID_A)
	 * If VID_A == VID_B means the line is loop
	 * if VID_A == -1 means line is not valid
	 */
	struct FLineInfo
	{
		int PID = -1;
		int VID_A = -1;
		int VID_B = -1;

		inline bool IsValid() const { return VID_A != -1; }
		inline bool IsLoop() const { return IsValid() && VID_A == VID_B; }
	};

	/**
	 * FTriInfo -- one polygon's three per-vertex Infos for one triangle, as a READ-ONLY view.
	 *
	 * const because FindTri() is const and reaches them through the polygon's const Owner. Nothing has ever
	 * written through it: every user (UV layers, GetSOffset, per-triangle zone resolution) reads. The one place
	 * an Info is written is AddVertexInfo, which takes the vertex table explicitly.
	 */
	struct FTriInfo
	{
		const FRoadVertexInfo* A;
		const FRoadVertexInfo* B;
		const FRoadVertexInfo* C;

		inline bool IsValid() const { return A && B && C; }
		inline const FRoadVertexInfo& GetVertexInfo(int VID) const
		{
			check(IsValid());
			auto& Ret = A->VID == VID ? *A : (B->VID == VID ? *B : *C);
			check(Ret.VID == VID);
			return Ret;
		}
	};

	/**
	 * FProceduralPolygon
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon
	{


		FProceduralPolygon(const FRoadTriangulationData& Owner)
			: Owner(Owner)
		{}

		virtual ~FProceduralPolygon(){}

		virtual ERoadPolygonType GetType() const = 0;

		/** Recover this polygon's boundary VID chain from the now-final graph and lift the vertices it owns.
		 *  Runs AFTER FRoadArrangementBuilder::Close(), so the graph is read-only in every way that matters and
		 *  Sink is the only thing that may be written. */
		virtual bool OnCompleteArrangement(FRoadCompletionSink& Sink) = 0;

		/** Fill Vertices[VID].Infos[this]. Base impl: find-or-add, OR-combine the seam flag on an existing entry, else
		 *  create one with the common fields + XY from the graph, delegating the subtype lift (Pos Z/Quat/ROffset/SOffset
		 *  + HeightOffset) to FillVertexInfo. RoadLane overrides this whole method (it needs a UV-parameterized 2-overload
		 *  variant); the other subtypes override only FillVertexInfo.
		 *
		 *  The table is a PARAMETER, not Owner.Vertices3d: this is the polygon layer's one write into the build, it
		 *  happens in two different phases (completion and the triangle claim), and passing it is what states at every
		 *  call site that the polygon computes while the table is written. */
		virtual void AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam) const;

		/** The subtype lift of ONE vertex: Pos Z/Quat/ROffset/SOffset, and optionally HeightOffset.
		 *
		 *  Info is the entry just created in the vertex's Infos, and it is the ONLY thing an override may write:
		 *  anything shared by several polygons at one vertex belongs to a stage, not to whichever polygon happened
		 *  to reach it first (FArrangementVertex3d::HeightScale is the worked example). */
		virtual void FillVertexInfo(FRoadVertexInfo& Info, int VID, FVector2d V2d) const {}

		virtual const TInstancedStruct<FRoadZone>& GetRoadZone() const = 0;

		/**
		 * How deeply this polygon takes part in the road body -- see ERoadSurfaceMode.
		 *
		 * PER POLYGON, never per vertex and never per S. It used to be asked per (vertex, polygon) pair, by
		 * resolving the zone at that vertex's SOffset and looking its type up in the project's zone-type map;
		 * that made an unregistered type name silently mean "decal", and it forced the height pass to carry a
		 * caveat about which S a closed lane's seam vertex resolves to. Neither question exists now.
		 *
		 * Default Surface: a polygon is the road where it lies unless its producer says otherwise.
		 */
		virtual ERoadSurfaceMode GetSurfaceMode() const { return ERoadSurfaceMode::Surface; }

		/** Does this polygon's height take part in resolving a shared vertex's Z (and feed the overlap blend)?
		 *  The one question ResolveHeight / BlendOverlaps ask, so the mapping from mode to answer is spelled
		 *  once: only Surface authors, Inlay and Overlay ride on what is already there. */
		bool AuthorsSurfaceHeight() const { return GetSurfaceMode() == ERoadSurfaceMode::Surface; }

		//~ S-varying zone. Only FProceduralPolygon_RoadLane ever answers differently (the RoadZone lane
		//  attribute overrides the BASE FRoadZone fields over a sub-range); every other polygon keeps one
		//  zone for its whole surface, so the defaults below ARE the old behaviour.
		//  Note what deliberately does NOT go through these: the concrete zone SUBTYPE, which decides which
		//  op a polygon feeds (drive surface / sidewalk / curbs) and is resolved once per polygon.

		/** Zone in effect at absolute arc length SOffset. Default: the polygon-wide zone (S ignored). */
		virtual const TInstancedStruct<FRoadZone>& GetRoadZoneAt(double SOffset) const { return GetRoadZone(); }

		/** Zone in effect on ONE claimed triangle. Default: the polygon-wide zone (TID ignored). */
		virtual const TInstancedStruct<FRoadZone>& GetRoadZoneForTri(int TID) const { return GetRoadZone(); }

		/** Every distinct zone this polygon can present along S -- for op-level "does this polygon take part
		 *  at all?" gates that must not miss a zone only some of the surface has. Resets Out; never empty. */
		virtual void GetDistinctRoadZones(TArray<const TInstancedStruct<FRoadZone>*>& Out) const;

		virtual FText GetDescription() const = 0;
		/** Write this polygon's UV layers for one claimed triangle. Every scale it needs lives in Owner.Params
		 *  (DefaultUVDensity / UV0ScaleFactor / UV1ScaleFactor / UVMaxSize), so nothing is threaded through the
		 *  call sites -- adding a UV param to FRoadTriangulationParams needs no signature or op change. */
		virtual bool SetUVLayers(FDynamicMesh3& Mesh, int TID) const = 0;

		/**
		 * Does this polygon texture itself with the WORLD-PLANAR mapping (SetPlanarDensityUVLayers) rather than
		 * with a road-following one?
		 *
		 * A planar fill replaces UV0, UV1 AND UV2 at once (the helper writes the same coordinate into all three)
		 * with a map that has no relation to the lanes it abuts -- a total discontinuity rather than a phase
		 * shift, and the largest one on the surface by area. Kept BESIDE SetUVLayers so the answer and the
		 * mapping cannot drift apart; a type switch elsewhere would go silently wrong when a fifth polygon kind
		 * appears.
		 */
		virtual bool HasPlanarUVMapping() const { return false; }

		virtual double GetMaterialPriority() const = 0;
		virtual int GetObjectIndex() const = 0;

		/**
		 * How much this surface's MOVEMENT matters against the surfaces overlapping it -- FRoadLane's
		 * TrafficPriority, or MetaRoad::DefaultTrafficPriority for anything that is not a lane.
		 *
		 * NOT GetMaterialPriority. That one sorts the triangle CLAIM and decides who owns a triangle; this one
		 * decides which decals are worth drawing where several land on the same triangle, and does not affect
		 * ownership at all. The two are deliberately separate numbers: a service road may be painted over a
		 * main carriageway at a junction (material) while still being the one whose rut is dropped first
		 * (traffic).
		 *
		 * Not pure virtual, unlike its two neighbours: a fill, a loop island and a feature line have no lane
		 * and no opinion, and the neutral default is the honest answer rather than a decision each kind would
		 * have to invent.
		 */
		virtual double GetTrafficPriority() const { return MetaRoad::DefaultTrafficPriority; }

		/**
		 * Which ROAD SPLINE this polygon belongs to, or INDEX_NONE for anything that is not one.
		 *
		 * GetObjectIndex() cannot answer this: every kind of polygon overrides it with an index of its own
		 * KIND (a fill returns its own slot), so a fill and a lane can report the same number while belonging
		 * to nothing in common. RTTI is off in this module, so there is no cast to fall back on either.
		 *
		 * It exists for the one question the smoothing has to ask -- "do two different splines meet at this
		 * vertex?" -- and answering INDEX_NONE for features is the right answer there rather than a gap: a
		 * marking stamped ON a lane shares that lane's vertices, and counting it as a second owner would put
		 * a seam around every road marking.
		 */
		virtual int GetSplineIndexOrNone() const { return INDEX_NONE; }

		const UE::Geometry::FGeometryResult& GetResult() const { return ResultInfo; }

		/**
		 * Planar world-DENSITY UV for one claimed triangle, replicated into every UV layer the mesh has.
		 *
		 * The shared mapping of the two FILL polygons (looped road zone and simple fill). Their two overrides
		 * were ~50 lines each and differed in exactly ONE expression -- which FRoadTextureTransform the shape
		 * carries -- so that expression is the parameter and the rest is here.
		 */
		bool SetPlanarDensityUVLayers(FDynamicMesh3& Mesh, int TID, const FRoadTextureTransform& Tex) const;

		FTriInfo FindTri(int TID) const;
		/** "Do not fill me": an OPEN chain, or no chain at all.
		 *
		 *  The empty case is why this is not simply `Boundary.Num() && ...`. Every failure path in
		 *  OnCompleteArrangement returns before building Boundary, and CompleteArrangement ignores the bool it
		 *  returns -- so a polygon that failed to recover stayed in Data.Polygons with an empty Boundary and
		 *  answered "no, I am a closed fillable polygon". ClaimTriangles then ran a NonZeroWinding fill over an
		 *  empty edge set, claiming an arbitrary region and painting it with this polygon's material, silently.
		 *  Answering "not fillable" makes a failed polygon claim nothing, which is the only safe reading. */
		inline bool IsPolyline() const { return Boundary.Num() == 0 || Boundary[0].A != Boundary.Last().B; }

		//~ There are no insertion methods here any more. Inserting requires holding a FRoadArrangementBuilder, which
		//~ a polygon only ever receives as a constructor PARAMETER -- so a polygon cannot touch the arrangement once
		//~ it exists, and the "everything is inserted before the vertex table is sized" rule is a lifetime rather
		//~ than a comment. See MetaRoadMeshBuild/RoadArrangementBuilder.h.

		/** Shared recovery tail for a CLOSED filling polygon: after LineVertices is recovered, AddVertexInfo each
		 *  vertex, build the directed Boundary, and force clockwise winding (reversing LineVertices/Boundary/Poly2d together).
		 *  Used by RoadLoop and Simple; RoadLane (Holes side-effects) and FeatureLine (open boundary) build their own. */
		void BuildClosedRingBoundary(FRoadVertexTable& Vertices);

		/** Recover ONE inner ring from its own PID and APPEND it to Holes as a CW FIndex2i chain -- the inner-ring
		 *  counterpart of BuildClosedRingBoundary, deliberately the same three steps: AddVertexInfo every vertex (a
		 *  hole ring is THIS polygon's own geometry, so the ">= 1 Info per graph vertex" rule is ours to satisfy),
		 *  build the directed chain, force CW so OpUtils::MergeBoundaries' reversal cancels the outer winding.
		 *
		 *  Returns false and APPENDS NOTHING when the chain cannot be recovered or is degenerate. That is the point
		 *  of the return value: an EMPTY entry in Holes is byte-identical to no hole at all at MergeBoundaries time,
		 *  so a caller that pushed one would be silently reporting a hole it did not make.
		 *
		 *  Poly2d is deliberately NOT touched -- it stays the OUTER ring, which is what the UV centring and every
		 *  Contains() test read. Used by Simple today; on the base so a second host is a three-line change. */
		bool BuildClosedRingHole(FRoadVertexTable& Vertices, const FLineInfo& HoleLineInfo);

		//~ ---------------------------------------------------------------------------------------------------------
		//~ Surface refinement (TargetEdgeLength). A polygon does NOT decide where extra vertices go -- density
		//~ is a property of the SURFACE, not of one shape, which is why the whole decision lives in
		//~ MetaRoad::SurfaceRefine (RoadSurfaceRefine.h) and only these two hooks remain here: "what area do I
		//~ cover" (Poly2d + Holes) and "which vertices did the refiner attribute to me".

		/** VIDs of the isolated interior vertices the refiner attributed to this polygon. Kept so the claim stage
		 *  can guarantee the ">=1 FRoadVertexInfo per graph vertex" invariant even if one of them somehow escapes
		 *  the per-polygon triangle claim. */
		TArray<int> InteriorSampleVIDs;

		/** Holes are stored as FIndex2i VID edge lists; rebuild them as polygons for containment tests.
		 *  Call once per pass, not per candidate. Empty for every polygon except a closed-loop RoadLane today. */
		void BuildHolePolygons(TArray<UE::Geometry::FPolygon2d>& Out) const;

		/**
		 * The whole build, READ-ONLY.
		 *
		 * It used to be a public NON-const reference, and that was not an oversight to be tidied away -- it was a
		 * dependency: const-methods wrote into Owner.Vertices3d, a lane constructor grew the input list, and the
		 * curb-cut attribute (a file outside RoadMeshBuild entirely) reached through it into the arrangement. Each
		 * of those now has a phase-scoped channel instead (FRoadArrangementBuilder, FRoadCompletionSink,
		 * IRoadConstraintSink), which is what makes const possible at all.
		 *
		 * The arrangement is no longer part of that: it is private on FRoadTriangulationData, behind GetArrangement()
		 * / GetGraph(), with three friends -- one per phase. What still launders const here is `Polygons`, a
		 * TArray<TUniquePtr<FProceduralPolygon>>: the same TUniquePtr trick, the same fix, not yet done.
		 */
		const FRoadTriangulationData& Owner;

		TArray<FIndex2i> Boundary; // ClockWise
		TArray<TArray<FIndex2i>> Holes; // ClockWise
		TArray<int> TrianglesIDs;
		TArray<int> LineVertices;        // ordered boundary vertex list (loop / simple polygons)
		UE::Geometry::FPolygon2d Poly2d; // 2D polygon, built on arrangement completion
		UE::Geometry::FGeometryResult ResultInfo;



	};

	/**
	 * FProceduralPolygon_RoadBase 
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon_RoadBase: public FProceduralPolygon
	{
		FProceduralPolygon_RoadBase(const FRoadTriangulationData& Owner, int SplineIndex)
			: FProceduralPolygon(Owner)
			, SplineIndex(SplineIndex)
		{
		}
		virtual ~FProceduralPolygon_RoadBase()
		{
		}

		virtual double GetMaterialPriority() const override;
		virtual int GetObjectIndex() const override { return SplineIndex; }
		virtual int GetSplineIndexOrNone() const override { return SplineIndex; }

		const URoadSplineEditorComponent& GetRoadSpline() const;
		URoadSplineEditorComponent& GetRoadSpline();

		const UE::Geometry::FAxisAlignedBox2d& GetSplineBounds() const;
		UE::Geometry::FAxisAlignedBox2d& GetSplineBounds();

		int GetSplineIndex() const { return SplineIndex; }

	private:
		int SplineIndex;
	};

	/**
	 * FProceduralPolygon_RoadLane
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon_RoadLane: public FProceduralPolygon_RoadBase
	{
		FProceduralPolygon_RoadLane(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SplineIndex, int SectionIndex, int LaneIndex, double MaxSquareDistanceFromSpline, double MaxSquareDistanceFromCap, double MinSegmentLength);

		virtual bool OnCompleteArrangement(FRoadCompletionSink& Sink) override;

		virtual ERoadPolygonType GetType() const override { return ERoadPolygonType::RoadLane; }
		virtual void AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam) const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZone() const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZoneAt(double SOffset) const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZoneForTri(int TID) const override;
		virtual void GetDistinctRoadZones(TArray<const TInstancedStruct<FRoadZone>*>& Out) const override;
		virtual FText GetDescription() const override;
		virtual double GetTrafficPriority() const override;
		virtual bool SetUVLayers(FDynamicMesh3& Mesh, int TID) const override;

		const FRoadLaneSection& GetSection() const;
		const FRoadLane& GetLane() const;
		const TMap<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute>& GetLaneAttributes() const;
		double GetStartOffset() const;
		double GetEndOffset() const;

		/**
		 * A raw `FRoadVertexInfo::Pos.SOffset` resolved into THIS polygon's own S window.
		 *
		 * On a CLOSED spline the seam has two equally correct S values -- 0 and the arc length -- and
		 * `UpRayIntersection`'s `FindNearest` picks between them on floating-point noise. Harmless for a
		 * POSITION; wrong for anything that then evaluates a curve keyed in absolute S, because the other branch
		 * reads the road at the far end of the ring. It produced `Alpha0 = 2.0` in UV0 and a decal that faded
		 * itself out at the join.
		 *
		 * PUBLIC because more than one consumer needs it and two spellings would drift: the lane frame in
		 * `AddVertexInfo`, and `FDecalsOp`'s longitudinal rim measure. An open spline is returned untouched.
		 */
		double ResolveFrameSOffset(double RawS) const;

		/**
		 * THE lane frame at an offset: the two R coordinates of this lane's edges, road ROffset included, with
		 * the S resolved into this polygon's own window first.
		 *
		 * It exists because the expression it replaces was written SIX times across three files -- once in
		 * AddVertexInfo, once in the UV diagnostic, once in FDecalsOp, three times in the surface mask field --
		 * each with its own handling of S. Three of the six forgot to resolve it, and those three WERE three of
		 * the six defects the ring seam produced: `Alpha0 = 2.0`, a lane width of 0 feeding the decal width mask,
		 * and the same zero in the mask field's LaneWidth seed. They were fixed one at a time, and fixing one
		 * copy while its neighbour still held the raw value shipped two regressions in a row.
		 *
		 * So the rule stops being a discipline and becomes the only spelling available -- the same move
		 * FRoadVertexTable and FRoadArrangementBuilder already make for their own invariants.
		 *
		 * `RawSOffset` may be a raw `FRoadVertexInfo::Pos.SOffset` or an already-unwrapped `GetSOffset`; both
		 * resolve to the same window.
		 */
		void GetLaneEdgesAt(double RawSOffset, double& OutInnerR, double& OutOuterR) const;

		/** |outer - inner| from GetLaneEdgesAt. The road ROffset cancels, but it is still taken through the same
		 *  call so the width and the edges can never be measured at two different S. */
		double GetLaneWidthAt(double RawSOffset) const;

		/**
		 * Did THIS POLYGON'S recovered boundary chain close on the same VID? It is NOT "is the road a ring",
		 * and confusing the two produced FIVE separate defects in one afternoon -- all silent, all only on a
		 * closed road carrying more than one FRoadLaneSection:
		 *
		 *   - UV tile alignment snapped against the vertex bounds instead of the arc length, so V landed
		 *     mid-texel at the join;
		 *   - UV2 stopped aligning at all;
		 *   - `RegionUtils::GatherCapEdges` read the join as a real spline end, seeding the patch vertex-colour
		 *     mask with a 1000 cm band across the carriageway;
		 *   - `AddVertexInfo` evaluated the lane frame at the wrong branch of S, giving `Alpha0 = 2.0` in UV0;
		 *   - `FDecalsOp` faded its decals to nothing at the join, reading it as the end of the run.
		 *
		 * A lane spans the whole ring only when ONE section covers it. Add a second and every lane in the road
		 * answers false here while the road is still a ring. So: anything asking "must V wrap", "is this a real
		 * end of the road", "may I evaluate a curve keyed in absolute S at this offset" wants
		 * `GetRoadSpline().IsClosedLoop()` -- see `IsRingRoad()` below, which is that question spelled out.
		 *
		 * The three remaining callers are correct as they stand (curb end caps, the mark polyline's repeated
		 * seam vertex, the aligned-rows ring length): each genuinely asks about this polygon's own chain.
		 */
		bool IsLoop() const { return bIsLoop; }

		/** "Is the ROAD a ring" -- the question IsLoop() is repeatedly mistaken for. True whatever the section
		 *  count, so it stays right when a closed road is split. */
		bool IsRingRoad() const { return GetRoadSpline().IsClosedLoop(); }

		enum class ERoadLaneSide
		{
			Inner,
			Outer
		};

		TArray<FRoadPosition> GetPolyline(int LaneIndex, double Alpha) const;
		TArray<FRoadPosition> GetCenterPolyline(double S0, double S1) const;
		TArray<FRoadPosition> GetPolyline(FProceduralPolygon_RoadLane::ERoadLaneSide Side) const;

		int GetSectionIndex() const { return SectionIndex; }
		int GetLaneIndex() const { return LaneIndex; }

		/**
		 * The polyline ids of the two end caps.
		 *
		 * Exposed because they are the ONLY handle on a cap that exists BEFORE OnCompleteArrangement: the VID
		 * chains below (BeginCapVertices/EndCapVertices) are recovered there, while a PID is assigned when the
		 * cap is inserted and survives every split (FDynamicGraph::SplitEdge copies it onto both halves). The
		 * boundary conditioner runs before that recovery and still has to know which contour is a real edge of
		 * the asphalt -- see RegionUtils::GatherExemptCapPIDs.
		 *
		 * -1 on a lane that has no cap of that kind (a loop's EndCap, the zero-width centre lane).
		 */
		int GetBeginCapPID() const { return BeginCapInfo.PID; }
		int GetEndCapPID() const { return EndCapInfo.PID; }

		TArray<int> InsideLineVertices;
		TArray<int> EndCapVertices;
		TArray<int> OutsideLineVertices;
		TArray<int> BeginCapVertices;

		FAxisAlignedBox2d LocalSplineBounds; // X - SOffset, Y - ROffset


	private:
		void AddVertexInfo(FRoadVertexTable& Vertices, int VID, bool bLoopSeam, bool bWithUV1) const;
		bool ProcessPolyline(FRoadVertexTable& Vertices, const FLineInfo& LineInfo, TArray<int>& VIDs, bool bLoopSeam);

		/**
		 * What `meta.road.LogUVOutliers` needs that SetUVLayers has already computed.
		 *
		 * The diagnostic lives outside SetUVLayers because it had grown to roughly two hundred lines INSIDE the
		 * function that writes UVs -- three times the mapping it was there to watch. Everything here is an input
		 * the mapping produced anyway, so the probe derives nothing of its own and cannot drift from what was
		 * written.
		 */
		struct FUVProbe
		{
			int32 TID = INDEX_NONE;
			const FRoadVertexInfo* Corners[3] = { nullptr, nullptr, nullptr };
			double WrittenS[3] = { 0.0, 0.0, 0.0 };   // GetSOffset, i.e. seam-unwrapped
			double AlignedUV0 = 0.0;
			double AlignedUV1 = 0.0;
			double SnapLength = 0.0;                  // what AlignedUVScale snapped against
			int32  UVMaxSize = 0;
		};

		/** One layer's worth of the UV diagnostic. Silent unless meta.road.LogUVOutliers is on; see the cvars in
		 *  RoadLanePolygon.cpp for what each threshold catches and, more importantly, what it cannot. */
		void ProbeUVLayer(const FUVProbe& Probe, int32 Layer, double NominalU, double NominalV,
		                  const FVector2f& UV_A, const FVector2f& UV_B, const FVector2f& UV_C) const;

		//~ -----------------------------------------------------------------------------------------------------
		//~ The three seams of construction. They were one 203-line constructor, which is what a phase marker looks
		//~ like when the language is not asked to express it: "insert before the table is sized" was true only
		//~ because the code sat in a ctor. With FRoadArrangementBuilder saying that instead, the seams that were
		//~ always there can be named -- and exactly one of the three touches the graph.
		//~
		//~ ORDER IS LOAD-BEARING and byte-observable: inside -> outside -> endcap -> begincap -> zone seams ->
		//~ attribute hooks. Any permutation renumbers the vertices and every index derived from them.

		/** What the lane's shape is, before anything is inserted: the two boundary polylines, both caps, and the
		 *  zone GID. PURE -- it samples the spline and touches neither the graph nor Owner. */
		struct FLaneContour
		{
			TArray<FVector2D> Inside;
			TArray<FVector2D> Outside;
			TArray<FVector2D> BeginCap;
			TArray<FVector2D> EndCap;
			int GID = 0;
		};
		FLaneContour BuildLaneContour(double MaxSquareDistanceFromCap) const;

		/** THE ONLY PHASE THAT TOUCHES THE OPEN ARRANGEMENT. Sets bIsLoop and the four FLineInfos; returns false
		 *  having named which line failed in ResultInfo. */
		bool InsertLaneContour(FRoadArrangementBuilder& Builder, const FLaneContour& Contour);

		/** Last, on a COMPLETE polygon: the polygon-customization hooks (curb cuts, through the narrow sink), then
		 *  the PRO Polygon attribute's derived fills. */
		void RunLaneAttributeHooks(FRoadArrangementBuilder& Builder);

		/** Carve one constrained edge across the lane at each zone boundary (see GetZoneSpans). Ctor-time only,
		 *  and only AFTER the two boundary polylines are final: a boundary whose vertex did not survive into
		 *  them (a sidewalk cap truncates the lane ends) must not get an edge, or its endpoint would be a
		 *  vertex no polygon owns and the build would fail "Mesh is broken". */
		void InsertZoneBoundaryEdges(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& InsideLine2D, const TArray<FVector2D>& OutsideLine2D);

	private:
		/** Resolved RoadZone-attribute spans over this lane, sorted and contiguous. EMPTY on the (vastly more
		 *  common) lane without the attribute -- every GetRoadZone* override early-outs on that, so the
		 *  no-attribute path costs nothing and stays bit-identical to before the feature.
		 *
		 *  Each entry owns a COPY of the merged zone, whose OverrideMaterial / OverrideDecal are bare
		 *  UObject pointers for GC (FRoadTriangulationData is plain C++ behind a TSharedPtr and is never
		 *  walked by the reference collector -- same situation as FRoadPolygonData::RoadZone, see
		 *  RoadTriangulationData.h). They stay alive because the ORIGINALS live in the cloned
		 *  URoadSplineEditorComponent's lane attribute, which FRoadBuildInputs::Splines roots with a
		 *  TStrongObjectPtr for the whole build.
		 *
		 *  Private, with no accessor: the public GetZoneSpans() had no callers at all. Note that
		 *  LaneProxy.cpp re-derives its own spans through MetaRoad::BuildRoadLaneZoneSpans rather than
		 *  reading these -- that duplication is now cemented, and is worth collapsing separately. */
		TArray<FRoadLaneZoneSpan> ZoneSpans;
		int SectionIndex;
		int LaneIndex;
		double MaxSquareDistanceFromSpline;
		double MinSegmentLength;
		FLineInfo InsideLineInfo;
		FLineInfo EndCapInfo;
		FLineInfo OutsideLineInfo;
		FLineInfo BeginCapInfo;
		bool bIsLoop;

		/**
		 * meta.road.LogUVOutliers bookkeeping: the worst U/V stretch this polygon has produced so far.
		 *
		 * It exists because A SILENT DETECTOR IS INDISTINGUISHABLE FROM AN ABSENT ONE, and that ambiguity cost
		 * three debugging rounds: the scan reported nothing, which was read as "the UVs are clean" when it could
		 * equally have meant "this build does not contain the check". Logging each new maximum guarantees at
		 * least one line whenever the cvar is on, so silence can only ever mean the code is not there.
		 *
		 * `mutable` because SetUVLayers is const and this is a diagnostic -- the same allowance
		 * FRoadTriangulationData::DebugDraw already has.
		 */
		mutable double WorstUVStretchSeen[2] = { 0.0, 0.0 };
	};

	/**
	 * FProceduralPolygon_RoadLoop
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon_RoadLoop : public FProceduralPolygon_RoadBase
	{
		FProceduralPolygon_RoadLoop(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SplineIndex, double MaxSquareDistanceFromSpline, double MinSegmentLength);

		virtual ERoadPolygonType GetType() const override { return ERoadPolygonType::SplineLoop; }
		virtual bool OnCompleteArrangement(FRoadCompletionSink& Sink) override;
		virtual void FillVertexInfo(FRoadVertexInfo& Info, int VID, FVector2d V2d) const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZone() const override;
		virtual ERoadSurfaceMode GetSurfaceMode() const override;
		virtual FText GetDescription() const override;
		virtual bool SetUVLayers(FDynamicMesh3& Mesh, int TID) const override;
		virtual bool HasPlanarUVMapping() const override { return true; }

	private:
		/** Run Fn for every CLOSED-RING customization key on a section centre line, with the key's ABSOLUTE S
		 *  (Section.SOffset + Key.SOffset). The ring spans the whole spline while the keys are stored per
		 *  section, so this is the one place that bridges the two. */
		void ForEachRingCustomization(TFunctionRef<void(const FRoadLaneAttributePolygonCustomizationValue&, double AbsS)> Fn) const;

		/** World XY of the ring at S, pushed InwardDistance cm toward the island interior. */
		FVector2D SampleRingInward(double S, double InwardDistance) const;

		/** Carve every ring-cut contour (inner chain + rungs) into the arrangement. Ctor-time only. */
		void InsertRingCutContours(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& RingPoints2D);

		/** Hand every centre-line curb cut to FRoadTriangulationData::CurbCutSites. Ctor-time only. */
		void RegisterCurbCutSites(FRoadArrangementBuilder& Builder) const;

		FLineInfo LineInfo;

		/** Which R direction points INTO the island: -1 when the sampled ring runs counter-clockwise in XY
		 *  (interior to the LEFT of travel, i.e. decreasing R), +1 when clockwise.
		 *
		 *  Cached in the ctor and never re-derived: BuildClosedRingBoundary forces its own CW winding onto
		 *  Poly2d/LineVertices, and it does so AFTER FillVertexInfo has already run for the boundary vertices —
		 *  so reading the winding back later would be both too late and a different answer. */
		double InwardSignR = -1.0;

		/** Ring length [cm] (= spline length). S wraps here, so a cut may straddle the seam. */
		double RingLength = 0.0;
	};

	/**
	 * FProceduralPolygon_Simple
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon_Simple : public FProceduralPolygon
	{
		FProceduralPolygon_Simple(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int SimplePolygonIndex);

		virtual ERoadPolygonType GetType() const override  { return ERoadPolygonType::Simple; }
		virtual bool OnCompleteArrangement(FRoadCompletionSink& Sink) override;
		virtual void FillVertexInfo(FRoadVertexInfo& Info, int VID, FVector2d V2d) const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZone() const override;
		virtual ERoadSurfaceMode GetSurfaceMode() const override;
		virtual FText GetDescription() const override;
		virtual bool SetUVLayers(FDynamicMesh3& Mesh, int TID) const override;
		virtual bool HasPlanarUVMapping() const override { return true; }
		virtual double GetMaterialPriority() const override;
		virtual int GetObjectIndex() const override;

	protected:
		/** Per-node sidewalk height at a boundary vertex's 2D position: project onto the source ring
		 *  (Owner.SurfacePolygons[SimplePolygonIndex].Vertices) and lerp the bracketing VertexHeights. Caller must
		 *  ensure VertexHeights is sized 1:1 with Vertices (>= 2). */
		double EvaluateHeightAt2D(const FVector2d& V2d) const;

		/** Validate and insert every inner contour of this fill, each with its OWN PID so OnCompleteArrangement can
		 *  recover it independently of the boundary. A ring that is degenerate, self-intersecting, not STRICTLY
		 *  inside OuterPoints2D, or overlapping an already-accepted hole is dropped with a warning -- the fill then
		 *  comes out solid there, which is wrong but valid, where letting it through is a hard build failure.
		 *  Ctor-time only, after the boundary insert and before InsertCurbCutContours. */
		void InsertHoleRings(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& OuterPoints2D, int GID);

		/** Carve every curb cut's inner chain + rungs into the arrangement, and register each cut as a scope-wide
		 *  site. Ctor-time only. */
		void InsertCurbCutContours(FRoadArrangementBuilder& Builder, const TArray<FVector2D>& RingPoints2D);

		/** Hand one cut to FRoadTriangulationData::CurbCutSites, windowed to the stretch of ring it can reach. */
		void RegisterCurbCutSite(FRoadArrangementBuilder& Builder, const FRoadCurbCutPlacement& Placement) const;

		/** Cumulative arc length of the source ring (Num + 1 entries; last = total). Built in the ctor only when
		 *  the fill actually carries curb cuts — nothing else needs it. */
		TArray<double> RingArcs;

		/** A magnetized boundary span that MATCHED a real arrangement path at ctor time, so its own (approximate)
		 *  segments were skipped instead of inserted. OnCompleteArrangement tags Path with this polygon's PID and
		 *  FindPolyline then recovers the boundary along the real road-lane geometry.
		 *  A span that does NOT match is never recorded here -- its segments are inserted like any plain fill's, which
		 *  is what keeps every vertex owned. (Skipping a span we cannot tag would strand the fill's other inserted
		 *  vertices with no Infos and fail the whole build at the height pass.) */
		struct FMagneticSpanRec
		{
			int32 VidA = INDEX_NONE;
			int32 VidB = INDEX_NONE;
			FMagneticSpan Span;
			TArray<int> Path; // matched at ctor time; re-validated (and re-matched if a later insert split it) on complete
		};
		TArray<FMagneticSpanRec> MagneticSpanRecs;

		/** Resolve each span to a real arrangement path, recording the ones that matched into MagneticSpanRecs and
		 *  flagging their segments in OutSkipSeg (indexed like Points2D) so the caller inserts everything else. */
		//~ Takes no builder: matching only READS the arrangement (FindPinnedVertex / MatchPolyline), and reads go
		//~ through the const Owner like every other read.
		void MatchMagneticSpans(const TArray<FVector2D>& Points2D, const TArray<FMagneticSpan>& Spans, TBitArray<>& OutSkipSeg);

		FLineInfo LineInfo;

		/** One FLineInfo per hole ring that PASSED validation and was inserted, in insertion order. NOT 1:1 with
		 *  Owner.SurfacePolygons[i].Holes -- a rejected hole gets no entry, so index arithmetic between the two is
		 *  invalid by construction. */
		TArray<FLineInfo> HoleLineInfos;

		/** The cleaned 2D hole rings, parallel to HoleLineInfos. Kept from the ctor because InsertCurbCutContours
		 *  must reject a cut contour that reaches INTO a hole: such a point is a graph vertex this fill will not
		 *  claim, i.e. a vertex no polygon owns, which hard-fails the height pass with "Mesh is broken". */
		TArray<TArray<FVector2D>> HolePoints2D;

		int SimplePolygonIndex;
		GeomUtils::FPolygonIntersectApproximation IntersectApproximation;
	};

	/**
	 * FProceduralPolygon_FeatureLine — a FRoadFeatureLine turned into an EXACT arrangement VID chain (published to
	 * FeatureLineWeldedPaths) that the sweep ops walk so the mark/curb hugs the mesh edges. Two ways in, one recovery:
	 *   - HugMode == Weld:      INSERT the line as CenterLine-GID constraint edges (splitting whatever it crosses).
	 *   - HugMode == Magnetize: INSERT NOTHING -- pin the endpoints, MatchPolyline the line's approximation onto the
	 *                           real geometry underneath it, and TAG that existing-edge path (RevalidateAndTagPath) at
	 *                           completion. Open lines only (RoadBaseOp gates closed magnetize out -> drape).
	 * Both then recover the chain via FindPolyline over LineInfo.PID.
	 *
	 * An OPEN polyline: it builds an open Boundary (first.A != last.B) so IsPolyline()==true -> skipped by
	 * FindBoundaries (its GID is CenterLine) and by the triangle-claim loop; it never fills. Fills Infos in
	 * OnCompleteArrangement by projecting each arrangement vertex onto the line's own 3D vertices (Z + optional
	 * per-vertex height), enough to satisfy the >=1-Infos invariant. Its RoadZone is INVALID on purpose (treated as a
	 * decal), so it does NOT influence surface Z wherever a real lane/loop/simple vertex coexists -- no crease under
	 * the marking. (Magnetize tags EXISTING lane vertices, which already own a real surface Info, so the added decal
	 * Info is inert there.)
	 */
	struct METAROADMESHBUILD_API FProceduralPolygon_FeatureLine : public FProceduralPolygon
	{
		FProceduralPolygon_FeatureLine(const FRoadTriangulationData& Owner, FRoadArrangementBuilder& Builder, int FeatureLineIndex);

		virtual ERoadPolygonType GetType() const override { return ERoadPolygonType::FeatureLine; }
		virtual bool OnCompleteArrangement(FRoadCompletionSink& Sink) override;
		virtual void FillVertexInfo(FRoadVertexInfo& Info, int VID, FVector2d V2d) const override;
		virtual const TInstancedStruct<FRoadZone>& GetRoadZone() const override;

		/** Inlay, ALWAYS, and stated here rather than inferred: a feature line is a curb or a mark centreline
		 *  welded into the arrangement. It owns vertices on the surface but must never lift or lower one, or a
		 *  crease is embossed under every marking. It used to say this by returning an INVALID zone and relying
		 *  on the old height pass reading an unresolvable type as "decal" -- a hack that worked only because of
		 *  the very fallback hole this change removes. */
		virtual ERoadSurfaceMode GetSurfaceMode() const override { return ERoadSurfaceMode::Inlay; }

		virtual FText GetDescription() const override;
		virtual bool SetUVLayers(FDynamicMesh3& Mesh, int TID) const override { return false; } // never fills -> never UV-mapped
		virtual double GetMaterialPriority() const override { return 0.0; }
		virtual int GetObjectIndex() const override;

	private:
		/** Z at a 2D point ON the line: project onto Points2D, lerp bracketing PointsZ. Every inserted/crossing
		 *  vertex is collinear on some segment, so the projection is exact. */
		double EvaluateZAt2D(const FVector2d& V2d) const;

		int FeatureLineIndex;
		bool bClosedLine = false;   // a closed contour (e.g. the MarkProfile border of a box junction / island)
		FLineInfo LineInfo;
		TArray<FVector2D> Points2D; // XY of the line's own vertices (closing duplicate stripped for closed lines)
		TArray<double>    PointsZ;  // Location.Z (+ VertexHeights if present), 1:1 with Points2D

		// Magnetize path only (HugMode == Magnetize): the line inserts nothing; instead its endpoints are pinned and its
		// approximation is matched onto existing edges at ctor time, then tagged in OnCompleteArrangement.
		bool bMagnetize = false;
		int32 VidA = INDEX_NONE;    // pinned endpoint vertices (the matched path's ends)
		int32 VidB = INDEX_NONE;
		TArray<int> MatchedPath;    // VID path matched at ctor; re-validated + tagged on complete (see RevalidateAndTagPath)
	};

	namespace RoadPolygonUtils
	{
		TArray<FRoadPosition> MakePolyline(TConstArrayView<FArrangementVertex3d> Vertexes, const TArray<int>& VerticesIDs, const FProceduralPolygon* PolyFilter);
	}



} // MetaRoad

