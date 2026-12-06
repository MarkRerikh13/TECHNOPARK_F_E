/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"

namespace MetaRoad
{
	struct FArrangement2d;

	/**
	 * Map-matching inside the arrangement: given an APPROXIMATE polyline (a magnetized spline segment, whose shape
	 * comes from a Hermite tangent fit and is therefore only close to the target), find the path of REAL arrangement
	 * edges that best follows it.
	 *
	 * This replaces the older hint-based resolver (FMagneticTargetHint -> road spline / section / lane / side). Being
	 * purely geometric it needs no runtime->editor identity, matches ANY geometry present in the arrangement rather
	 * than just road lanes, and subsumes the "endpoints anchored to different geometry" case -- that is simply a match
	 * whose best path happens to run across an intersection.
	 *
	 * Why not a plain shortest path: between two pinned corners the cheapest-by-LENGTH path happily cuts along the
	 * lane's INNER edge (shorter on a curve) instead of the authored outer one. Weighting each edge by its deviation
	 * from the approximation is what pins the match to the intended edge.
	 */
	namespace ArrangementMatch
	{
		struct FParams
		{
			/** Corridor to try first (cm): only vertices this close to the approximation are considered. The search
			 *  escalates (doubling) up to MaxCorridorRadius until a path is found, and the FIRST success wins -- so the
			 *  tightest corridor that connects is the one used, and no single value has to be guessed up front. A
			 *  Hermite tangent fit can miss a strongly curved edge by metres, which is why one fixed radius fails. */
			double CorridorRadius = 150.0;

			/** Upper bound of the escalation (cm). Past this we declare no match rather than reach for far geometry. */
			double MaxCorridorRadius = 1600.0;

			/** Per-cm penalty on deviation: cost = Length * (1 + DeviationWeight * MeanDeviation). Minimising it
			 *  minimises (total length + weight * area between path and approximation). This -- not the corridor, and
			 *  not excluding geometry from the walk -- is what stops the search cutting along the lane's INNER edge or
			 *  the reference line, which a length-only path would happily prefer. */
			double DeviationWeight = 0.1;

			/** Reject the match when the resulting path's length-weighted mean deviation exceeds this (cm). Guards
			 *  against a wide corridor latching onto unrelated geometry. */
			double MaxMeanDeviation = 400.0;

			/** Allowed backward slip of the projection parameter along the approximation (cm). Transitions that move
			 *  further back than this are dropped, which keeps the path broadly progressing instead of doubling back
			 *  along the target. Generous by default: a strongly curved real edge can project non-monotonically onto
			 *  a smooth approximation, so a strict monotonic rule would reject valid geometry.
			 *
			 *  It does NOT make the search a DAG -- backward steps within the tolerance keep cycles reachable. The
			 *  search does not need one: Dijkstra is correct on any graph with non-negative weights, which these are
			 *  (length * (1 + weight * deviation)). */
			double BacktrackTolerance = 300.0;
		};

		/** Why a match failed, so a caller's warning can name the cause instead of guessing at it. */
		struct FReport
		{
			double RadiusTried = 0.0;         // corridor radius of the last attempt (escalation ends here)
			int32 CorridorVertices = 0;       // candidates the last attempt considered
			bool bPathFound = false;          // a route existed; false => disconnected within the corridor
			double BestMeanDeviation = -1.0;  // >= 0 only when a path WAS found (and possibly then rejected)
		};

		/**
		 * Ordered arrangement VID path VidA -> VidB following ApproxPolyline as closely as the real geometry allows.
		 *
		 * @param Arrangement    the planar arrangement to search (road geometry must already be inserted)
		 * @param ApproxPolyline the magnetized segment's own sampled points; its ends are expected to sit on VidA/VidB
		 * @param VidA, VidB     the pinned endpoint vertices (obtain via FindPinnedVertex -- never Insert(), which
		 *                       returns -1 for an already-existing vertex)
		 * @param OutVIDs        on success, the ordered path INCLUDING both endpoints
		 * @param OutReport      optional; filled on both success and failure
		 * @return false when no path exists inside the corridor, or the best one deviates past MaxMeanDeviation
		 */
		METAROADMESHBUILD_API bool MatchPolyline(const FArrangement2d& Arrangement, TArrayView<const FVector2d> ApproxPolyline,
			int32 VidA, int32 VidB, const FParams& Params, TArray<int>& OutVIDs, FReport* OutReport = nullptr);

		/**
		 * The arrangement vertex a magnetized endpoint is pinned to, or -1.
		 *
		 * NEVER use FArrangement2d::Insert(Pt) for this: insert_point() returns -1 exactly when the vertex already
		 * exists (Arrangement2d.h:214-220) -- i.e. in every pinned case, which is the only case that matters. That
		 * inversion silently defeated this whole feature until 2026-07.
		 *
		 * @param SearchRadius fallback radius (cm) for float round-trip drift past VertexSnapTol. Keep it small:
		 *                     curb-cut / crossing vertices can sit close together and a wide radius snaps to a neighbour.
		 */
		METAROADMESHBUILD_API int32 FindPinnedVertex(const FArrangement2d& Arrangement, const FVector2d& Pt, double SearchRadius = 1.0);

		/**
		 * Closest point on Poly to Pt, as a segment index + parameter within it. Lets a caller read whatever it needs
		 * (orientation, height, ...) off the producer's own samples at a matched arrangement vertex -- the matcher
		 * returns VIDs, which carry no such payload.
		 */
		METAROADMESHBUILD_API void ProjectOnPolyline(TArrayView<const FVector2d> Poly, const FVector2d& Pt, int32& OutSeg, double& OutT);

		/**
		 * Re-validate a previously matched VID path against the CURRENT graph, then TAG every edge along it with PID --
		 * the completion-time half of the "tag existing edges" hug: MatchPolyline (called earlier) identifies the real
		 * edge chain under an approximate polyline, and this stamps that chain so FindPolyline can recover it, WITHOUT
		 * inserting anything (AppendEdgePolylinesID adds no vertices/splits, so an arrangement's Vertices3d sizing stays
		 * valid). Shared by FProceduralPolygon_Simple (magnetic spans) and FProceduralPolygon_FeatureLine (magnetized
		 * marks/curbs).
		 *
		 * A path matched at construction time can go stale: a later insert may split one of its edges, leaving two
		 * consecutive VIDs no longer adjacent. Each pair is checked with FindEdge and, if any is broken, MatchPolyline is
		 * re-run against Approx (the path can only have GAINED vertices since -- nothing removes geometry). InOutPath's
		 * own endpoints (InOutPath[0]/.Last()) are the pinned VidA/VidB for that re-match.
		 *
		 * @param InOutPath  the stored VID path (>= 2, endpoints included); replaced in place if a re-match was needed
		 * @param PID        the polyline ID to stamp the path's edges with (allocate via Graph.AllocateEdgePolylines())
		 * @return false iff the re-match failed (InOutPath is then cleared by MatchPolyline, nothing tagged) -- the
		 *         caller should warn and treat the line as unresolved.
		 */
		METAROADMESHBUILD_API bool RevalidateAndTagPath(FArrangement2d& Arrangement, TArrayView<const FVector2d> Approx,
			const FParams& Params, TArray<int>& InOutPath, int32 PID);
	}
}
