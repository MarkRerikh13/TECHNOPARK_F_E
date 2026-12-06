/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "DynamicMeshBuilder.h"       // FDynamicMeshVertex
#include "ConstrainedDelaunay2.h"     // FConstrainedDelaunay2d
#include "Polygon2.h"                 // FPolygon2d
#include "IndexTypes.h"               // FIndex3i
#include "RoadFeature.h"              // FRoadPolygonRing (the world-space holes overload)
#include "MetaRoadMeshBuild/Utils/GeomUtils.h"          // GeomUtils::RemoveCloseRingVerticesXY (de-dup ring vertices)

namespace MetaRoad
{
	/**
	 * Triangulates a CLOSED LOCAL-space boundary ring, minus any inner contours, into a filled mesh for a scene
	 * proxy: output vertices are in LOCAL space (UV0 = (0,0), black vertex color), triangulated with
	 * FConstrainedDelaunay2d in the local XY plane (drops Z — flat-plane assumption). Returns false (with empty
	 * outputs) when the ring is degenerate or the triangulation fails. This is the shared core; callers holding a
	 * WORLD-space ring use the overloads below. Shared by the road looped fill (FLaneProxy) and the magnetic
	 * leaves' closed-loop fills (Mark island + polygon-profile stamps, Sidewalk surface).
	 *
	 * A hole's WINDING is irrelevant: TConstrainedDelaunay2::Add(..., bIsHole = true) routes its edges into
	 * HoleEdges, and the inside/outside flood REFUSES to cross a hole edge whichever way it winds — the FillRule
	 * only ever applies to the boundary edges. So nothing here normalises a hole. A hole that does not survive
	 * de-duplication is skipped, and OutVerts stays in lockstep with the triangulation because the vertex list is
	 * appended in the SAME order the Add() calls are made.
	 */
	inline bool BuildLoopFillMeshLocal(const TArray<FVector>& LocalOutline, TConstArrayView<TArray<FVector>> LocalHoles,
		TArray<FDynamicMeshVertex>& OutVerts, TArray<uint32>& OutIndices)
	{
		OutVerts.Reset();
		OutIndices.Reset();
		if (LocalOutline.Num() < 3)
		{
			return false;
		}

		// De-duplicate near-coincident ring vertices (and collapse the closing wrap where last ≈ first) BEFORE
		// triangulating: FConstrainedDelaunay2d works in XY, and coincident XY points create zero-length edges that
		// make Triangulate() report false (and can drop the whole fill). A closed loop from ConvertSplineToPolyLine
		// routinely carries such duplicates. Returns false when nothing valid remains (< 3 vertices).
		TArray<FVector> Ring = LocalOutline;
		if (!GeomUtils::RemoveCloseRingVerticesXY(Ring))
		{
			return false;
		}

		// Triangulate in the local XY plane (FPolygon2d takes X,Y and ignores Z).
		UE::Geometry::FPolygon2d Polygon(Ring);
		UE::Geometry::FConstrainedDelaunay2d Triangulation;
		Triangulation.FillRule = Polygon.IsClockwise()
			? UE::Geometry::FConstrainedDelaunay2d::EFillRule::Negative
			: UE::Geometry::FConstrainedDelaunay2d::EFillRule::Positive;
		Triangulation.Add(Polygon);

		// The emitted vertices must match Triangulation.Vertices exactly, so both are built in one pass.
		TArray<FVector> Emitted = Ring;
		for (const TArray<FVector>& SourceHole : LocalHoles)
		{
			if (SourceHole.Num() < 3)
			{
				continue;
			}
			TArray<FVector> Hole = SourceHole;
			if (!GeomUtils::RemoveCloseRingVerticesXY(Hole))
			{
				continue;
			}
			Triangulation.Add(UE::Geometry::FPolygon2d(Hole), /*bIsHole*/ true);
			Emitted.Append(Hole);
		}

		// Judge success by the OUTPUT, not Triangulate()'s bool: even after de-duplication a tiny self-intersection
		// can make Triangulate() report false while still producing a valid, usable triangle set. Matches the
		// original FLaneProxy loop-fill behaviour.
		Triangulation.Triangulate();
		if (Triangulation.Triangles.Num() == 0)
		{
			return false;
		}

		// Same-order local verts; the triangle indices reference the (de-duplicated) boundary-then-hole vertices.
		OutVerts.Reserve(Emitted.Num());
		for (const FVector& P : Emitted)
		{
			OutVerts.Add(FDynamicMeshVertex(FVector3f(P), FVector2f(0.f, 0.f), FColor::Black));
		}
		OutIndices.Reserve(3 * Triangulation.Triangles.Num());
		for (const UE::Geometry::FIndex3i& Tri : Triangulation.Triangles)
		{
			OutIndices.Append({ (uint32)Tri.A, (uint32)Tri.B, (uint32)Tri.C });
		}
		return true;
	}

	/** Solid (hole-less) overload — the shape every caller but the polygon-profile stamps needs. */
	inline bool BuildLoopFillMeshLocal(const TArray<FVector>& LocalOutline,
		TArray<FDynamicMeshVertex>& OutVerts, TArray<uint32>& OutIndices)
	{
		return BuildLoopFillMeshLocal(LocalOutline, TConstArrayView<TArray<FVector>>(), OutVerts, OutIndices);
	}

	/**
	 * WORLD-space overload: transforms the ring into CompXf's local space, then delegates to BuildLoopFillMeshLocal.
	 * Used by the magnetic leaves' scene proxies, which carry the fill outline in world space.
	 */
	inline bool BuildLoopFillMesh(const TArray<FVector>& WorldOutline, const FTransform& CompXf,
		TArray<FDynamicMeshVertex>& OutVerts, TArray<uint32>& OutIndices)
	{
		TArray<FVector> LocalPts;
		LocalPts.Reserve(WorldOutline.Num());
		for (const FVector& W : WorldOutline)
		{
			LocalPts.Add(CompXf.InverseTransformPosition(W));
		}
		return BuildLoopFillMeshLocal(LocalPts, OutVerts, OutIndices);
	}

	/** WORLD-space overload carrying inner contours (the FRoadPolygonData shape a stamped profile produces). */
	inline bool BuildLoopFillMesh(const TArray<FVector>& WorldOutline, const TArray<FRoadPolygonRing>& WorldHoles,
		const FTransform& CompXf, TArray<FDynamicMeshVertex>& OutVerts, TArray<uint32>& OutIndices)
	{
		TArray<FVector> LocalPts;
		LocalPts.Reserve(WorldOutline.Num());
		for (const FVector& W : WorldOutline)
		{
			LocalPts.Add(CompXf.InverseTransformPosition(W));
		}

		TArray<TArray<FVector>> LocalHoles;
		LocalHoles.Reserve(WorldHoles.Num());
		for (const FRoadPolygonRing& Hole : WorldHoles)
		{
			TArray<FVector>& Local = LocalHoles.AddDefaulted_GetRef();
			Local.Reserve(Hole.Vertices.Num());
			for (const FVector& W : Hole.Vertices)
			{
				Local.Add(CompXf.InverseTransformPosition(W));
			}
		}

		return BuildLoopFillMeshLocal(LocalPts, LocalHoles, OutVerts, OutIndices);
	}
}
