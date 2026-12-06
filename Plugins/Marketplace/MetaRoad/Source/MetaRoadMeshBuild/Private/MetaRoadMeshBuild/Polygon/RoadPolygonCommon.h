/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "MetaRoadMeshBuild/ProceduralPolygon.h"

namespace MetaRoad
{

/**
 * The handful of things MORE THAN ONE polygon kind needs.
 *
 * ProceduralPolygon.cpp used to be one 2500-line translation unit, so "shared between two subtypes" and "private
 * to one" looked identical -- both were file-static helpers, and their placement said nothing. FDensityUVFrame is
 * the case that shows why that mattered: it was declared in the middle of FProceduralPolygon_RoadLoop's methods
 * and is used by FProceduralPolygon_Simple too.
 *
 * Only genuinely shared code belongs here. The five helpers that only the LANE polygon uses
 * (RemovePointsFromBegin/End, FindPointOnLine2D, GetSOffset, GetPolyline2D) stay file-static in
 * RoadLanePolygon.cpp, where their being private is now expressed rather than assumed.
 */

//~ The three below are METAROADMESHBUILD_API only so MetaRoadTests can call them: each resolves a per-zone rule
//~ that has NO other reader outside the build, so a wrong answer surfaces as a mesh that looks a bit off
//~ rather than as anything reportable. Same direction (and same reason) as FRoadDensityParams::FromSettings
//~ and MetaRoad::BuildLandscapeInterior — the test reaches in; the rule does not move out.

/** Which edge Group-ID a filled zone contributes. Sidewalks collapse to SidewalksSoft here; the LANE polygon
 *  splits soft/hard itself, because only it knows bIsSoftBorder. */
METAROADMESHBUILD_API int SelectSurfaceGID(const TInstancedStruct<FRoadZone>& RoadZone);

/** The coarse band of the material-priority sort: the zone's own profile priority, before any per-object
 *  tie-break. Callers add their tie-break on top and must keep it inside their band -- see
 *  FProceduralPolygon_Simple::GetMaterialPriority for what happens when one is not bounded. */
METAROADMESHBUILD_API int ComputeZoneProfilePriority(const TInstancedStruct<FRoadZone>& RoadZone);

/** UV per cm for a zone, falling back to the build's DefaultUVDensity when the zone does not override it. */
METAROADMESHBUILD_API double ResolveUVDensity(const TInstancedStruct<FRoadZone>& RoadZone, double DefaultDensity);

/** The same rule with only its second level, for a caller that has a zone TYPE and no FRoadZone instance to
 *  override it -- the junction ISLAND fill, whose triangles belong to no polygon. Splitting the levels rather
 *  than letting that caller read FRoadZoneTypeDetails::UVDensity itself is what keeps "who wins" in one place. */
METAROADMESHBUILD_API double ResolveUVDensity(const FRoadZoneType& ZoneType, double DefaultDensity);

/**
 * `Scale` snapped so that `SplineLength * result` is a whole number of tiles — what makes V close on a
 * CLOSED spline's seam, where GetSOffset returns exactly SplineLength and so must give an integer V.
 *
 * Two guards, both load-bearing and both invisible when wrong:
 *  - the tile count is clamped to >= 1. `RoundToInt` is 0 for any spline shorter than `0.5 / Scale` (under
 *    200 cm at the UV0 scale, 500 cm at UV1 — routine for a junction connector), and a zero scale collapses
 *    the whole V axis, taking `Alpha1Mul` with it, so the lane samples a single texel.
 *  - a degenerate length returns `Scale` untouched rather than dividing by it.
 *
 * Extracted from FProceduralPolygon_RoadLane::SetUVLayers so the rule can be asked in isolation
 * (MetaRoad.UV.TileCountIsWholeAndAtLeastOne); the call site is a verbatim use of it.
 */
METAROADMESHBUILD_API double AlignedUVScale(double SplineLength, double Scale);

/**
 * The length AlignedUVScale must snap against -- and it is NOT the same number on a ring as on an open road.
 *
 * `SplineBounds` is grown from `FRoadVertexInfo::Pos.SOffset`, and THAT S IS NOT THE S THE POINT WAS SAMPLED
 * AT: `URoadSplineEditorComponent::UpRayIntersection` re-derives it with `FindNearest` on the 2D curve. At a
 * closed spline's seam the two branches (0 and the arc length) describe the SAME XY, so which one the solve
 * returns is decided by floating-point noise -- and the bounds' upper edge therefore lands anywhere between
 * the last vertex before the seam and the arc length itself.
 *
 * Snapping the tile count against that is the defect. `GetSOffset` unwraps a seam to exactly
 * `SplineCurves.GetSplineLength()`, so V at the seam comes out
 *
 *     V_seam = L_true * round(L_bounds * Scale) / L_bounds
 *
 * -- a whole number only when the two lengths agree, and they agree only by luck. Off by a fraction of a tile
 * the pattern simply fails to register across the seam: one hard line down the road with the texture stepped
 * across it, on a ring that looks perfectly ordinary everywhere else. That is also why it is rare and why it
 * moves between roads -- it is one coin flip inside FindNearest per spline, not a rule that is wrong.
 *
 * So a CLOSED spline aligns against its ARC LENGTH: the same number the seam resolves to, hence an integer
 * count by construction rather than by coincidence. An OPEN one keeps the bounds extent -- its lanes may
 * legitimately cover less than the whole spline (trimmed sections, a cap curve), it has no seam for V to
 * close on, and changing it would move the tiling of every road that already exists.
 */
METAROADMESHBUILD_API double UVAlignmentLength(const URoadSplineEditorComponent& Spline, const UE::Geometry::FAxisAlignedBox2d& SplineBounds);

/**
 * Pick the branch of a RING's periodic S that lands in `[S0, S1]` -- the arithmetic behind
 * `FProceduralPolygon_RoadLane::ResolveFrameSOffset`, extracted so the rule can be asked in isolation
 * (MetaRoad.UV.RingSOffsetResolvesIntoItsOwnWindow).
 *
 * Callers apply it ONLY to a closed spline; there is no "is it a ring" argument, because a length that also
 * meant "open" would be a mode hidden in a number.
 *
 * Nearest-miss rather than first-hit: a section touching S = 0 has both branches inside its window at the seam,
 * and first-hit would then depend on the order the candidates happen to be listed in.
 */
METAROADMESHBUILD_API double UnwrapSOffsetIntoWindow(double RawS, double S0, double S1, double ArcLength);

/**
 * The S offsets every CLOSED-RING customization key on the spline's CENTRE LINE wants sampled (today: curb
 * cuts), as one MONOTONIC RUN per key, absolute and inside [0, RingLength].
 *
 * SHARED BECAUSE THE REFERENCE LINE IS SAMPLED TWICE, and both samplings have to agree. The looped zone builds
 * its ring from it (FProceduralPolygon_RoadLoop), and lane +-1's INNER boundary appends its own copy of it
 * (FProceduralPolygon_RoadLane::GetPolyline for ZeroLaneIndex). Feed the extra offsets to one and not the other
 * and one curve arrives in the arrangement as two chains of different density: they no longer weld, and the
 * curb -- swept from the ring's chain -- comes out with more cross-sections than the surface edge beside it,
 * which is the "hug" contract broken in the most visible way there is.
 *
 * RUNS, not one flat list, because a window straddling the seam wraps: its offsets come back as a
 * non-monotonic sequence, and InsertCentreLineRingCuts below replaces the stretch between a run's first and
 * last S -- which for a wrapped sequence is very nearly the whole ring. Such a key is returned as two runs.
 */
void GatherCentreLineRingOffsets(const URoadSplineEditorComponent& Spline, double RingLength, TArray<TArray<double>>& OutRuns);

/**
 * Insert those runs into an already-sampled centre-line polyline, replacing the stretch each one covers.
 *
 * THE SAME SHAPE THE LANE ATTRIBUTE PATH USES, and that is the point: passing the offsets to
 * ConvertSplineToPolyline instead makes each one a SEGMENT BOUNDARY, and it then subdivides every interval
 * between them (NumLines = 2, plus adaptive refinement on top). Same MeshDensity, roughly twice the
 * cross-sections -- which is what made a curb cut on a looped zone come out denser than the identical cut on a
 * lane. One offset, one vertex.
 *
 * Runs are clipped to [S0, S1], so a caller sampling one section can pass the whole spline's list.
 */
void InsertCentreLineRingCuts(const URoadSplineEditorComponent& Spline, int SectionIndex, double S0, double S1,
	const TArray<TArray<double>>& Runs, TArray<FRoadPosition>& InOutPoints);

/**
 * Planar UV of world DENSITY, centred on the shape itself -- the shared mapping of FProceduralPolygon_RoadLoop and
 * _Simple, built once per triangle batch from the producer's FRoadTextureTransform.
 *
 * Both fills used to normalize by the shape's bounding box (UV = 1/bbox.GetMax() * Scale), i.e. exactly one texture
 * tile per shape whatever its size -- so a 5 m island and a 20 m fill carried the texture at different scales, and
 * neither matched the road surface. Worse, the bbox is taken along WORLD axes, so the same crosswalk textured
 * differently depending on its heading. The scale is now DefaultUVDensity (UV per cm) with Tex.Scale as a
 * dimensionless multiplier on top; the origin stays per-shape, so each fill keeps its own tiling phase.
 *
 * Tex.Shift displaces that origin in WORLD centimetres BEFORE the density scaling, so the texture slides by exactly
 * that many cm on the ground and does not move when the density or the multiplier change.
 */
struct FDensityUVFrame
{
	FDensityUVFrame(const FRoadTextureTransform& Tex, double Density, const FVector2d& ShapeCenter)
		: Rot(FMatrix2f::RotationDeg(Tex.Angle))
		, Scale(Density * Tex.Scale)
		, Origin(ShapeCenter + Tex.Shift)
	{}

	FVector2f operator()(const FVector& World) const
	{
		return Rot * (FVector2f(World.X - Origin.X, World.Y - Origin.Y) * Scale);
	}

	FMatrix2f Rot;
	double    Scale;
	FVector2d Origin;
};

/**
 * Write one triangle's planar-density UV into EVERY UV layer the mesh has, from three explicit positions.
 *
 * The body of FProceduralPolygon::SetPlanarDensityUVLayers, lifted out because the one surface that has to use
 * the same mapping has no polygon to ask: the junction ISLANDS in FDriveSurfaceOp are the triangles NO polygon
 * claimed, so FindTri() has nothing to return and the op wrote no UVs at all -- every island vertex came out at
 * (0,0), i.e. one texel of the asphalt stretched over the whole gap.
 *
 * Positions are in the arrangement's own domain (FArrangementVertex3d::Vertex, equivalently
 * FRoadVertexInfo::Pos::Location); only X/Y are read.
 */
void WritePlanarDensityUVLayers(UE::Geometry::FDynamicMesh3& Mesh, int TID, const FDensityUVFrame& UV,
                                                   const FVector& A, const FVector& B, const FVector& C);

} // namespace MetaRoad
