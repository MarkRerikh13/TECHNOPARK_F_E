/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "CompGeom/Delaunay2.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/RoadBuildSettings.h" // FRoadBuildSettings

class FProgressCancel;

namespace MetaRoad
{
class FRoadArrangementBuilder;

/**
 * BuildStages -- the base-mesh build, one named function per stage.
 *
 * FRoadTriangulationOp::CalculateResult is the ORDER and nothing else; the work lives here. The order is
 * load-bearing in ways that are not obvious from the call site, so each stage documents what it may assume
 * about the ones before it. Read them top to bottom and the pipeline in CLAUDE.md ("Base concepts -- one
 * arrangement, one base mesh, everything hugs it") is the same list.
 *
 * THE RETURN VALUE MEANS "KEEP GOING", NOT "SUCCEEDED". A stage returns false when the build must stop, and
 * Data.ResultInfo already says why: EGeometryResultType::Cancelled if the user cancelled, or a SetFailed
 * message otherwise. Nothing else is signalled through it -- warnings are appended to Data.ResultInfo and the
 * build continues. That is what lets the caller be a flat run of early-outs with no error plumbing.
 *
 * A stage takes (data, settings), never the operator: the operator owns scheduling and the input snapshot,
 * the stages own the geometry. Keeping that out of the signatures is what stops the dependency creeping back.
 *
 * The ARRANGE stages take one thing more -- a FRoadArrangementBuilder, which is the open phase of the build as
 * a lifetime (MetaRoadMeshBuild/RoadArrangementBuilder.h). It is created and destroyed in one lexical scope in
 * CalculateResult, so "everything is inserted before the vertex table is sized" is enforced by the language
 * rather than by the order these are listed in.
 */
namespace BuildStages
{

/** Params -> Bounds -> the working fill list -> the 2D spline copies every polygon ctor samples. It does NOT
 *  create the arrangement any more: FRoadArrangementBuilder does, because its lifetime is the open phase and
 *  a phase that starts before its own type exists is precisely what was being fixed. Data.Bounds must be
 *  final here -- the builder takes it as its bounds hint. */
bool Initialize(FRoadTriangulationData& Data, FProgressCancel* Progress);

//~ ---------------------------------------------------------------------------------------------------------
//~ Arrange -- the OPEN PHASE, and the only stages that hold a builder. ORDER IS LOAD-BEARING: lanes -> loops ->
//~ simple fills -> welded feature lines LAST, so a later insert splits the edges already present and the
//~ crossing becomes a shared vertex. Magnetized lines are matched after every insert precisely because they
//~ insert nothing and must see the final graph.

/** One polygon per (spline, section, lane), including the centre line. Hard-fails the build on a bad lane. */
bool AddLanePolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, const FRoadBuildSettings& Settings, FProgressCancel* Progress);

/** The island inside a closed-loop spline that declares a LoopedRoadZone. */
bool AddLoopPolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress);

/** Surface polygons contributed by IRoadFeatureInterface components (crosswalks, fills), plus the ones lane
 *  constructors derived into Data.SurfacePolygons while AddLanePolygons ran. */
bool AddSimplePolygons(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress);

/** HugMode::Weld feature lines, as real constraint edges. A line that cannot be inserted is a WARNING -- the
 *  sweep op still drapes it -- so this stage returns true unless cancelled. */
bool InsertWeldedFeatureLines(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress);

/** HugMode::Magnetize feature lines: matched onto EXISTING edges and tagged, inserting nothing. Must run
 *  after every weld insert, or a later insert could split an edge this match already committed to. */
bool MatchMagnetizedFeatureLines(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress);

/** Split constrained edges longer than the target spacing (MetaRoad::BoundaryConditioner). THE LAST STAGE
 *  THAT MAY CHANGE AN EDGE, which is why it goes through the builder and not straight to the conditioner: it
 *  has to happen while the phase is still open. The boundary VID chains, Poly2d, Holes and
 *  FeatureLineWeldedPaths are all recovered by CompleteArrangement below, so they pick the new vertices up on
 *  their own. One stage later and every one of them would be silently stale. */
bool ConditionBoundaries(FRoadTriangulationData& Data, FRoadArrangementBuilder& Builder, FProgressCancel* Progress);

//~ ---------------------------------------------------------------------------------------------------------

/** Every polygon recovers its boundary VID chain from the now-final graph and fills its per-vertex Infos.
 *  Nothing here may touch an edge, and nothing may insert: the builder is gone by the time this runs, and its
 *  Close() is what established THE HUG CONTRACT (Vertices3d sized to Graph.MaxVertexID(), so index i is the 3D
 *  lift of graph vertex i). What a polygon may still write arrives as FRoadCompletionSink. */
bool CompleteArrangement(FRoadTriangulationData& Data, FProgressCancel* Progress);

/** Surface refinement across R (TargetEdgeLength) -- MetaRoad::SurfaceRefine. Adds ONLY isolated
 *  vertices; see the pass's own header for why that is the whole of its safety argument. */
bool RefineSurfaces(FRoadTriangulationData& Data, FProgressCancel* Progress);

/** Outer silhouette contours, as directed VID edge lists. Fails the build when none are found. */
bool FindBoundaries(FRoadTriangulationData& Data, FProgressCancel* Progress);

/** One FDelaunay2 over the whole graph, then Data.Triangles = the filled subset, wound for rendering.
 *  OutDelaunay is kept alive for ClaimTriangles, which re-fills per polygon against the same triangulation. */
bool Triangulate(FRoadTriangulationData& Data, UE::Geometry::FDelaunay2& OutDelaunay, FProgressCancel* Progress);

/** Each polygon claims its triangle subset (TrianglesIDs) and, in doing so, gives every vertex it covers a
 *  FRoadVertexInfo -- including the densified ones, which is how they get their metadata. */
bool ClaimTriangles(FRoadTriangulationData& Data, UE::Geometry::FDelaunay2& Delaunay, FProgressCancel* Progress);

/**
 * Apply every registered curb cut (Data.CurbCutSites) to FArrangementVertex3d::HeightScale.
 *
 * AFTER ClaimTriangles because it must see the FINAL vertex set -- the densified vertices included -- and BEFORE
 * ResolveHeight only because that is where the scale starts being read. It owns no geometry and reads no Infos:
 * a ramp is a property of a PLACE, so every vertex within a site's reach takes it, whatever polygon owns it.
 * That is the whole reason this is a stage and not a line in some polygon's FillVertexInfo, where it reached only
 * the author's own vertices and stopped dead at the seam with the neighbouring lane.
 *
 * Distance to the ring is UNSIGNED: the ramp continues into whatever is on the far side. A driving lane is
 * unaffected for free (its lift is 0, and this is a multiplier on it).
 */
bool ApplyCurbCuts(FRoadTriangulationData& Data, FProgressCancel* Progress);

/** Reduce each vertex's per-polygon Infos to one Z. FAILS the build ("Mesh is broken") on a vertex with no
 *  Info at all -- there is no fallback, and that is deliberate: it means a vertex nothing owns reached the
 *  mesh. OutHasSurfaceInfo marks the vertices covered by a polygon that AUTHORS the surface
 *  (ERoadSurfaceMode::Surface); only those may drive Z below. */
bool ResolveHeight(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings,
                   TArray<bool>& OutHasSurfaceInfo, FProgressCancel* Progress);

/** Cross-spline Z blending inside OverlapRadius. In-place and order-dependent by design. Skipped entirely for
 *  SnapToGround, whose per-vertex trace replaces Z anyway. */
bool BlendOverlaps(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings,
                   const TArray<bool>& HasSurfaceInfo, FProgressCancel* Progress);

/** The gutter: lower the driving surface towards its lateral edges. AFTER BlendOverlaps -- see the body. */
bool ApplyEdgeProfile(FRoadTriangulationData& Data, FProgressCancel* Progress);

/**
 * The worn-road roughening: displace every vertex in Z by a noise field sampled at its WORLD XY.
 *
 * THE FIELD IS GLOBAL, AND THAT IS THE WHOLE MECHANISM. Two AMetaRoad actors are two arrangements and two
 * base meshes, so the vertices where they meet are different vertices that merely share a world position.
 * Sampling a pure function of that position gives both sides the same displacement bit for bit -- no
 * handover, no blend radius, no tolerance. Every local frame (actor, scope, spline S/R) breaks it.
 *
 * It touches EVERY vertex rather than only the driving surface, and that is not laziness: a lane and the
 * pavement beside it SHARE their boundary row, so displacing one and not the other would tear the kerb apart
 * along that row. One field over the whole surface has nothing to disagree with.
 *
 * Runs last of the Z passes, after ApplyEdgeProfile: BlendOverlaps is an in-place order-dependent kernel that
 * reads its neighbours' Z, and the profile's own diagnostics read ProfileDrop rather than Z, so neither can
 * see this. Finalize then rebuilds normals and Spatial from the roughened surface, which is what the marks
 * re-drape against.
 */
bool ApplySurfaceNoise(FRoadTriangulationData& Data, FProgressCancel* Progress);

/** Normals, optional cotan smoothing of Z, the spatial AABB, and the optional boundary debug draw. */
bool Finalize(FRoadTriangulationData& Data, const FRoadBuildSettings& Settings, FProgressCancel* Progress);

} // namespace BuildStages
} // namespace MetaRoad

