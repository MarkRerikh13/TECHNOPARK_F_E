/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"

namespace MetaRoad { struct FProceduralPolygon_RoadLane; }

namespace MetaRoad::RegionUtils
{
	/**
	 * Which polygons make up a SURFACE region of a given zone subtype -- the selection rule, in ONE place.
	 *
	 * It lived as an inline test inside FDriveSurfaceOp until the edge-profile builder needed the exact same
	 * region: if the two ever disagreed, the profile would lower edges the drive surface does not have.
	 *
	 * Two predicates, both load-bearing:
	 *   - the concrete zone SUBTYPE (resolved once per polygon; the RoadZone lane attribute deliberately
	 *     cannot change it, so this is NOT GetRoadZoneForTri);
	 *   - !IsPolyline(), which drops open feature lines -- they never fill and claim no triangles.
	 * Note the result is NOT restricted to lanes: a loop island or a Simple fill carrying the same zone
	 * subtype is part of the region too.
	 */
	template<typename ZoneType>
	bool IsSurfacePolygon(const FProceduralPolygon& Poly)
	{
		return Poly.GetRoadZone().template GetPtr<ZoneType>() != nullptr && !Poly.IsPolyline();
	}

	/**
	 * Every surface polygon of the given zone subtype, sorted by GetMaterialPriority() DESCENDING -- the order
	 * a first-writer-wins claim has to run in for the highest-priority polygon to own a shared triangle.
	 */
	template<typename ZoneType>
	TArray<const FProceduralPolygon*> GatherSurfacePolygonsSorted(const FRoadTriangulationData& Data)
	{
		TArray<const FProceduralPolygon*> Result;
		for (const TUniquePtr<FProceduralPolygon>& Poly : Data.Polygons)
		{
			if (IsSurfacePolygon<ZoneType>(*Poly))
			{
				Result.Add(Poly.Get());
			}
		}
		Result.Sort([](const FProceduralPolygon& A, const FProceduralPolygon& B)
		{
			return A.GetMaterialPriority() > B.GetMaterialPriority();
		});
		return Result;
	}

	/**
	 * Island triangles that belong to the given zone: the gaps inside a junction that NO polygon claims, but
	 * which are still surface. Seeded from islands with more than one corner touching a polygon of that zone,
	 * then flood-filled across shared edges.
	 *
	 * Without them a junction's region has holes, so its contour would run around every gap and the edge
	 * profile would carve a gutter in the middle of the asphalt.
	 */
	METAROADMESHBUILD_API TArray<int> GetFilledIslandTriangles(const FRoadTriangulationData& Data, const UScriptStruct* RoadZone);

	/**
	 * Write the planar-density UVs of a set of island triangles ALREADY INSERTED into Mesh at their own TIDs,
	 * and hand back which connected section each one landed in.
	 *
	 * SHARED BECAUSE TWO LAYERS EMIT THE SAME TRIANGLES: the drive surface bakes them into the road, and
	 * FDecalsOp lifts a copy of them into the decal mesh. They belong to no polygon, so there is no
	 * FProceduralPolygon::SetUVLayers to ask and the mapping has to be written by hand — which is exactly the
	 * shape of thing that gets written twice and drifts. Both layers would then texture one junction two ways.
	 *
	 * ONE FRAME PER CONNECTED SECTION, not one for the whole set, for the two reasons the polygon mapping is
	 * centred per shape: positions here are WORLD centimetres and UVs are floats, so a shared origin far away
	 * costs precision; and a shared origin would MOVE when an unrelated junction elsewhere in the actor is
	 * edited, sliding the texture on junctions nobody touched.
	 *
	 * The texture transform is the identity: there is no island to author, so there is no Angle/Scale/Shift to
	 * read. ZoneType supplies only the density (via ResolveUVDensity), which is why a caller passes the type
	 * its own layer paints the interior with rather than assuming one.
	 *
	 * @param Mesh        must already hold every triangle of IslandTIDs, inserted at that same TID
	 * @param IslandTIDs  the island set, in the order GetFilledIslandTriangles returned it
	 * @return section index per entry of IslandTIDs — the caller's to reuse (FDriveSurfaceOp numbers its
	 *         island mesh sections from it) rather than recompute
	 */
	TArray<int32> WriteIslandUVs(UE::Geometry::FDynamicMesh3& Mesh, const FRoadTriangulationData& Data,
	                                                const TArray<int>& IslandTIDs, const FRoadZoneType& ZoneType);

	//~ ---------------------------------------------------------------------------------------------------------
	//~ WHAT COUNTS AS AN EDGE OF THE ASPHALT
	//~
	//~ Here for the same reason IsSurfacePolygon is: two passes now ask the question. The edge profile asks it to
	//~ decide where to carve a gutter; the surface density asks it to decide where to spend vertices. If the two
	//~ ever disagreed, the mesh would come out fine where nothing bends and coarse where it does -- the exact
	//~ shape of the bug the region rule above was extracted to prevent.
	//~ ---------------------------------------------------------------------------------------------------------

	/** Order-independent key for an undirected edge, by vertex ids. */
	inline uint64 MakeEdgeKey(int32 A, int32 B)
	{
		const uint64 Lo = uint64(FMath::Min(A, B));
		const uint64 Hi = uint64(FMath::Max(A, B));
		return (Hi << 32) | Lo;
	}

	/** Which spline end a cap edge belongs to. bIsSplineEnd separates a real road end from an internal
	 *  section joint -- only the former can hand over to a road in another actor. */
	struct FCapRef
	{
		int32 SplineIndex = INDEX_NONE;
		bool bAtStart = false;
		bool bIsSplineEnd = false;
		/**
		 * This "cap" is a CLOSED lane's loop seam, not an end of anything.
		 *
		 * A looped lane fills BeginCapVertices with its seam and leaves EndCapVertices empty
		 * (FProceduralPolygon_RoadLane::OnCompleteArrangement, the bIsLoop branch), and GetStartOffset() is 0
		 * there -- so bIsSplineEnd above answers TRUE for it. Harmless for IsLateralContourEdge, which is the
		 * only reader today: a loop seam is interior to the region and never reaches a contour. It is wrong for
		 * anyone asking "does the road STOP here", because a ring road does not, and AlignedUVScale deliberately
		 * makes the UV close across that seam.
		 */
		bool bIsLoopSeam = false;
	};

	/**
	 * Every END-CAP edge of every lane, keyed by MakeEdgeKey.
	 *
	 * Collected from ALL lane polygons: an internal section joint is interior to the region and never reaches a
	 * contour anyway, so the filter stays exact without telling the two apart here.
	 *
	 * REQUIRES the cap chains, which only exist after BuildStages::CompleteArrangement. Called earlier it
	 * returns an EMPTY map, and IsLateralContourEdge then answers "everything is lateral" -- which is exactly
	 * the pre-existing behaviour, so an early caller degrades to the old rule rather than to a wrong one.
	 */
	TMap<uint64, FCapRef> GatherCapEdges(const FRoadTriangulationData& Data);

	/** Is this lane's begin or end "cap" the loop seam of a closed road rather than an end of anything: the SPLINE'S
	 *  own IsClosedLoop, at the spline's own start or end. Lane.IsLoop() is a different question -- the recovered
	 *  boundary chain closing on itself, true only of a lane spanning the whole ring. The one spelling behind
	 *  FCapRef::bIsLoopSeam and the decal layer's cap rings (LaneGeom::CapRing). [D24] */
	bool IsLoopSeamCap(const FProceduralPolygon_RoadLane& Lane, bool bAtStart);

	/**
	 * Is this contour edge a real lateral edge of the asphalt, as opposed to a cap the road continues past?
	 *
	 * A cap at a real SPLINE end is exempt unconditionally: the road continues into the neighbouring actor.
	 * A cap that reaches the contour anywhere else is a lane running out mid-road, which IS an edge by default
	 * (there is no driving surface beside it); bLaneCutsAreEdges is the deliberate-step escape hatch.
	 * A cap where the lane CONTINUES never reaches a contour at all.
	 */
	bool IsLateralContourEdge(const TMap<uint64, FCapRef>& CapEdges, int32 A, int32 B,
	                                             bool bLaneCutsAreEdges);

	/**
	 * The same classification, by POLYLINE ID instead of vertex pair -- the set of cap PIDs that are NOT edges
	 * of the asphalt.
	 *
	 * WHY A SECOND SPELLING EXISTS, when one rule in one place is the whole point of this file: the two forms
	 * answer at different MOMENTS, not differently. GatherCapEdges needs the recovered VID chains and so only
	 * works after BuildStages::CompleteArrangement; a PID is assigned when the cap is inserted and survives
	 * every split, so it is the only handle the boundary conditioner -- which runs BEFORE that recovery -- can
	 * use. Both compute "cap AND (spline end OR lane cuts are not edges)" from the same two inputs.
	 *
	 * The density MUST use this one at both its stages, or the conditioner and the seed disagree about where
	 * the road ends and the conditioner lays a fine band of vertices across every line near a spline end that
	 * the seed then does not match.
	 *
	 * bLaneCutsAreEdges arrives as a PARAMETER, exactly as it does for IsLateralContourEdge above -- the two
	 * spellings of one rule must not read their inputs from two different places. It used to reach in for
	 * Data.Params.bLaneCutsAreEdges itself, which also hid that a property presented as a Cross Section setting
	 * silently steers MESH DENSITY: this is called whenever grading is on, master switch or not.
	 */
	TSet<int32> GatherExemptCapPIDs(const FRoadTriangulationData& Data,
	                                                   bool bLaneCutsAreEdges);

	/** Is this graph edge exempt, by the PID set above? Looks the edge up by its endpoints, so a caller holding
	 *  a contour as vertex pairs needs nothing else. */
	bool IsExemptCapEdge(const FRoadTriangulationData& Data, const TSet<int32>& ExemptPIDs,
	                                        int32 A, int32 B);

	/**
	 * WHICH CAP POLYLINES CARRY A CROSS-SCOPE AGREEMENT, and the length agreed on each.
	 *
	 * The seam channel keys its records by (spline, station) because that is what the AUTHORED graph knows;
	 * the boundary conditioner works in graph EDGES. This is the one translation between them, and it is a
	 * station-space match with no geometry in it at all: a lane publishes the two stations its caps sit at, so
	 * the question is whether |cap station - joint station| is within SeamStationTolerance -- the same
	 * constant the gather bucketed the joints with. It cannot degrade on a curve, on a wide road or on a
	 * skewed junction, which a point-on-segment test would.
	 *
	 * A PID rather than an edge id, because a PID survives the splits this very pass performs: FDynamicGraph
	 * copies it onto both halves. Handing the conditioner edge ids gathered beforehand would name only the
	 * edges that existed before it started.
	 *
	 * A station with no matching cap is NORMAL and returns nothing: at a mid-spline joint -- an exit ramp
	 * feeding a through road's flank -- the through road has no cap there at all. OutMissedAtSplineEnd counts
	 * only the anomalous case, a record that claims to sit at a spline END and still finds no cap.
	 */
	TMap<int32, double> GatherSeamCapPIDs(const FRoadTriangulationData& Data, int32& OutMissedAtSplineEnd);

	/**
	 * WHICH AUTHORED SURFACE A VERTEX BELONGS TO — the second rule in this file that must exist exactly once.
	 *
	 * Two passes ask it, from opposite directions, and they were answering it with two independent
	 * implementations written days apart:
	 *   - `BlendOverlaps` needs "are these two vertices the SAME surface?", to refuse to ramp a road against
	 *     itself. Getting that wrong let a steep road pull its own downhill vertices up by metres.
	 *   - the smoothing needs "do two DIFFERENT splines meet here?", to know where the seams are.
	 * They are the same question with the answer negated, and one of them being quietly widened or narrowed
	 * without the other is a defect nobody would see until a road looked wrong.
	 *
	 * Identity is a ROAD SPLINE, or failing that a polygon. Feature polygons answer `INDEX_NONE` from
	 * `GetSplineIndexOrNone` and so contribute no spline identity — deliberately: a marking stamped ON a lane
	 * shares that lane's vertices, and counting it as a second owner would put a seam around every marking.
	 * The polygon fallback is what still keeps a feature fill from being ramped against its own interior.
	 *
	 * Built ONCE per build and queried in hot loops; the per-vertex spline sets are what make the pair test
	 * cheap enough for the OverlapRadius kernel, which asks it for every vertex against every neighbour.
	 */
	class FSurfaceIdentity
	{
	public:
		explicit FSurfaceIdentity(const FRoadTriangulationData& InData);

		/** Same authored surface: they share a road spline, or they share a polygon. */
		bool AreSameSurface(int32 VID_A, int32 VID_B) const;

		/** Two DIFFERENT road splines meet at this vertex. */
		bool IsSeam(int32 VID) const { return bSeam.IsValidIndex(VID) && bSeam[VID]; }

		/** Every seam vertex, in ascending VID order. */
		const TArray<int32>& GetSeamVertices() const { return SeamVIDs; }

	private:
		const FRoadTriangulationData& Data;
		TArray<TArray<int32, TInlineAllocator<2>>> VertexSplines;
		TBitArray<> bSeam;
		TArray<int32> SeamVIDs;
	};
}
