/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

struct FRoadZoneType;

namespace MetaRoad
{
	class FRoadProjector;

	/**
	 * THE SURFACE a region is laid onto — four questions, which is every question the stamp asks.
	 *
	 * It exists so the primitive is not welded to WHERE the surface came from. The original consumer is a PCG
	 * node reading a committed FRoadSnapshot through FRoadProjector; the second is the mesh build itself,
	 * stamping ERoadSurfaceMode::Overlay fills onto the FRoadTriangulationData it has just finished, where no
	 * snapshot exists yet and will not until the build ends.
	 *
	 * The two sources differ in exactly one thing worth knowing: the KERB LIFT. The projector bakes it into
	 * the triangle corners at ingest, while inside the build Vertices3d is at street level everywhere (the
	 * sidewalk op displaces its OWN layer). So a build-time implementation has to apply that lift itself,
	 * through the same resolver the snapshot capture uses -- never a second spelling of it, or an overlay on a
	 * pavement sinks by exactly one kerb, silently.
	 */
	class IRoadSurfaceSource
	{
	public:
		virtual ~IRoadSurfaceSource() = default;

		/** False when there is no surface to lay anything on; the stamp then produces nothing and says so. */
		virtual bool HasSurface() const = 0;

		/**
		 * Every triangle whose bounds meet Bounds, DEDUPLICATED.
		 *
		 * A superset is expected and correct: the per-triangle clip IS the containment test, and a second one
		 * here would disagree with it exactly at the edges. Duplicates are not tolerated, though -- a triangle
		 * returned twice is stamped twice and lays coincident geometry.
		 */
		virtual void QueryTriangles(const FBox2D& Bounds, TArray<int32>& OutIndices) const = 0;

		/** Corners in WORLD space, kerb lift already applied. */
		virtual void GetTriangle(int32 Index, FVector& A, FVector& B, FVector& C) const = 0;

		/** The zone the build claimed on this triangle -- what ZoneTypeFilter is matched against. */
		virtual const FRoadZoneType& GetZone(int32 Index) const = 0;
	};

	/**
	 * A 2D region to lay onto the road, in WORLD XY.
	 *
	 * Outer counter-clockwise, holes clockwise — the winding the snapshot's own contours already use, so a
	 * consumer that read them out of FRoadSnapshotBoundary can hand them straight back.
	 */
	struct FRoadSurfaceRegion
	{
		TArray<FVector2D> Outer;

		TArray<TArray<FVector2D>> Holes;

		/**
		 * The U direction of the region's own UV frame, unit length; V is its left perpendicular.
		 *
		 * It is a plain default rather than an "unset" sentinel because every caller has an answer: a patch
		 * placed from a point has the point's yaw, and a region with no orientation of its own is as well
		 * served by world X as by anything else. UVs come out 0..1 over the region's extent in this frame.
		 */
		FVector2D UAxis = FVector2D(1.0, 0.0);
	};

	/**
	 * What happens where two regions overlap — and it has to be a decision, not a side effect.
	 *
	 * The boolean this primitive replaces UNIONS its cutters, so two overlapping patches have always been one
	 * patch with one look. A stamp that keeps per-region identity instead lays two COINCIDENT COPLANAR sheets
	 * at the same height, which is z-fighting: view-dependent, flickering, reads as a material fault, and no
	 * automation test would ever see it. So the mode is named and default-safe rather than inherited from
	 * whichever loop ran last.
	 */
	enum class ERoadSurfaceOverlapMode : uint8
	{
		/** The later region wins; the earlier one is cut back and may come out with a hole. Both keep their
		 *  own identity, which is what the boolean could never do. */
		Cut,

		/** Overlapping regions merge into one. The boolean's semantics, for a graph that wants them back;
		 *  identity is then per merged piece, so TriangleRegion indexes the MERGED list, not the input. */
		Union,

		/** Leave them coincident. Only correct when the caller knows they cannot overlap, or wants the
		 *  overlap for something other than an opaque surface. */
		Keep,
	};

	struct FRoadSurfaceStampOptions
	{
		ERoadSurfaceOverlapMode OverlapMode = ERoadSurfaceOverlapMode::Cut;

		/**
		 * Lift above the road [cm], along WORLD Z.
		 *
		 * Along Z and not along the surface normal, deliberately: a rigid translation keeps the patch exactly
		 * parallel to the road, while a per-facet normal offset moves neighbouring fragments apart and creases
		 * the patch at every facet boundary. The price is that the perpendicular clearance is this value times
		 * the cosine of the slope — 0.5% of it at a 10% grade, which is nothing against a millimetre lift.
		 */
		double ZOffsetCm = 0.2;

		/**
		 * Fragments below this area [cm2] are dropped and counted.
		 *
		 * A real threshold with units, not a mode hidden in a number. Slivers arise wherever a region edge
		 * grazes a road triangle edge; keeping them risks FDynamicMesh3::AppendTriangle refusing the triple
		 * further downstream, which loses the area with nothing said.
		 */
		double MinFragmentAreaCm2 = 0.01;

		/**
		 * Restrict candidates to one deck, by height.
		 *
		 * The surface index is keyed on XY alone, so an overpass and the road beneath it are both candidates
		 * for the same region and geometry cannot choose between them — the CALLER knows which one it meant.
		 * With this off, a region under a bridge is stamped onto both decks, which reads as a bug in the
		 * bridge rather than as an unanswered question.
		 */
		bool bUseReferenceZ = true;

		/** The height the region belongs at. Meaningful only under bUseReferenceZ. */
		double ReferenceZ = 0.0;

		/** Half-width of the accepted band around ReferenceZ [cm]. */
		double ReferenceZBandCm = 200.0;

		/**
		 * Zone type names a region may be laid on. EMPTY means every zone.
		 *
		 * A CUT rather than a rejection: candidates are filtered, so a region straddling a kerb keeps its
		 * carriageway part and loses the pavement one. That is what a boolean against a zone-filtered
		 * surface always did, and it is why the filter belongs on the candidate walk rather than on the
		 * region -- rejecting whole regions would leave holes wherever a scatter happened to land near an
		 * edge, which reads as the scatter being wrong.
		 *
		 * An empty set is not a hidden mode: it is an empty set, the same spelling Get Road Surface's own
		 * ZoneTypeFilter uses, so the two read alike.
		 */
		TSet<FName> ZoneTypeFilter;
	};

	/**
	 * The stamped surface: positions, triangles, and the three per-element channels the first consumer reads.
	 *
	 * Plain parallel arrays rather than an FDynamicMesh3 with attribute overlays — not for linkage (MetaRoad
	 * could expose UE::Geometry types; several of its public headers already reach into private dependencies),
	 * but because these channels are named here and would be four anonymous overlays there, each needing its
	 * semantics documented and defended somewhere else. The conversion on the PCG side is a two-line loop.
	 */
	struct FRoadSurfacePatchMesh
	{
		TArray<FVector> Positions;

		TArray<FIntVector> Triangles;

		/**
		 * Which region produced each triangle — THE identity channel, and the reason this primitive exists.
		 *
		 * Indexes the INPUT regions under Cut and Keep, and the MERGED list under Union — the one mode where
		 * the input regions stopped being separate things.
		 *
		 * A boolean against the road surface cannot carry it: the cut merges every patch into one mesh and
		 * the only identity recoverable afterwards is "connected component", which fuses two overlapping
		 * patches into one and splits a patch crossing a kerb into two.
		 */
		TArray<int32> TriangleRegion;

		/** 0..1 across the region, in its own UAxis frame. 1:1 with Positions. */
		TArray<FVector2D> UV0;

		/**
		 * 2D distance from each vertex to its region's boundary [cm], holes included. 1:1 with Positions.
		 *
		 * This is what only a primitive that OWNS the polygon can produce, and what the growth directions
		 * consume: the edge fade, and later the chamfer's ramp.
		 */
		TArray<float> BorderDistanceCm;

		/** Area actually laid onto the road [cm2], against the area the regions asked for. */
		double AreaCm2 = 0.0;
		double RequestedAreaCm2 = 0.0;

		int32 NumDroppedFragments = 0;

		/**
		 * Holes the overlap step could not attach [count].
		 *
		 * A refusal means the polygon is SOLID exactly where the caller drew a void — the one failure the
		 * conversion into the library's polygon type can produce, and the one worth a number rather than a
		 * silent fallback to a filled region.
		 */
		int32 NumRefusedHoles = 0;

		/** Candidates refused by the reference-Z band — the count that says "there was another deck". */
		int32 NumTrianglesOutsideZBand = 0;

		/** Candidates refused by ZoneTypeFilter — how much road the filter kept the patches off. */
		int32 NumTrianglesOutsideZoneFilter = 0;

		/** Height span of the candidates considered, before the Z band. Equal when there is one deck. */
		double MinCandidateZ = 0.0;
		double MaxCandidateZ = 0.0;

		bool IsEmpty() const { return Triangles.IsEmpty(); }
		void Reset();
	};

	/**
	 * Lays 2D regions onto the BUILT road surface.
	 *
	 * Every output triangle lies inside exactly one road triangle, so its height is a barycentric
	 * interpolation of that triangle's own corners: the fit is exact by construction and there is no
	 * tolerance parameter anywhere in this layer. That one property is also what keeps the kerb a step —
	 * the projector bakes the lift into the triangle corners at ingest, so a fragment inherits its own
	 * triangle's answer and never has to interpolate a per-vertex lift across the seam.
	 *
	 * Requires Surface.HasSurface(); a road built without the base-mesh channel contributes nothing and
	 * that is the caller's to report, since the three reasons it can be missing need three different fixes.
	 *
	 * Returns false only when nothing was produced.
	 */
	METAROAD_API bool StampRegionsOnRoadSurface(
		const IRoadSurfaceSource& Surface,
		TConstArrayView<FRoadSurfaceRegion> Regions,
		const FRoadSurfaceStampOptions& Options,
		FRoadSurfacePatchMesh& Out);

	/**
	 * The same, over a built snapshot's index — the original spelling, kept so every existing caller is
	 * untouched by the source abstraction above.
	 *
	 * Not a convenience: it is the ONLY thing that makes "the PCG node did not change" a fact rather than a
	 * claim, and `MetaRoad.PCG.Patches.*` / `MetaRoad.Surface.Stamp*` are what check it.
	 */
	METAROAD_API bool StampRegionsOnRoadSurface(
		const FRoadProjector& Projector,
		TConstArrayView<FRoadSurfaceRegion> Regions,
		const FRoadSurfaceStampOptions& Options,
		FRoadSurfacePatchMesh& Out);
}
