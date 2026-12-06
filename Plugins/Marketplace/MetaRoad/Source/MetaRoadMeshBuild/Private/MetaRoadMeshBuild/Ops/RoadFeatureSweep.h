/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "IndexTypes.h"           // UE::Geometry::FIndex2i (on-mesh run ranges)

namespace MetaRoad
{
	struct FRoadTriangulationData;

	/**
	 * Clip helper for the feature sweep ops (curbs, marks).
	 *
	 * A feature line's centerline is hugged to the mesh by the arrangement itself now -- a welded line inserts its
	 * chain, a magnetized one tags the existing edges it matched, and both publish an exact VID chain into
	 * FRoadTriangulationData::FeatureLineWeldedPaths that the ops walk (see FProceduralPolygon_FeatureLine). What is
	 * left here is only the clip: split a swept polyline into the runs that lie ON the generated mesh, so a marking /
	 * curb that overhangs the surface is not drawn.
	 */
	namespace FeatureSweep
	{
		/** Default clip tolerance [cm]: a station whose nearest mesh triangle is within this counts as on-mesh. */
		static constexpr double OnMeshToleranceCm = 1.0;

		/**
		 * Split a swept feature polyline into the maximal runs whose stations lie ON the generated mesh, so the sweep
		 * can be clipped to the road (a marking / curb that overhangs the surface is simply not drawn).
		 *
		 * @param Points2D  the sweep stations' XY (draped positions).
		 * @param OutRuns   [start, end) index ranges, each with >= 2 stations, in order. Empty => the whole line is
		 *                  off-mesh. A single run [0, N) => fully on-mesh (caller keeps its unclipped fast path).
		 */
		void ComputeOnMeshRuns(const FRoadTriangulationData& Data, const TArray<FVector2D>& Points2D, double TolCm,
			TArray<UE::Geometry::FIndex2i>& OutRuns);

		/**
		 * The exact arrangement VID chain a mesh-hugging feature line published, or EMPTY.
		 *
		 * Mode-blind on purpose: a Weld line inserts its chain and a Magnetize line tags the edges it matched, and
		 * both publish the same thing -- so an op asks "is there a chain?", never "which mode was this?". Empty
		 * means Drape, or a weld/magnetize that failed to resolve; the caller then sweeps the producer's own
		 * vertices instead.
		 *
		 * Exists so the "IsValidIndex && Num() >= 2" test stops being open-coded against a raw array in two ops --
		 * it was the one lookup on FRoadTriangulationData that never became a query.
		 */
		TConstArrayView<int32> GetPublishedChain(const FRoadTriangulationData& Data, int32 LineIndex);

		/**
		 * Clip a swept polyline to the mesh and hand each surviving run to Emit.
		 *
		 * Emit is called as Emit(TArray<TStation>& Run, bool bWholeLine). bWholeLine is true exactly when nothing
		 * was clipped, and it matters: a CLOSED ring that survives whole is still closed, whereas any clipped
		 * remainder is an open arc -- FCurbsOp routes those two to different places (a standalone sweep vs the
		 * shared stitching arrangement), so the distinction cannot be recovered from the run alone.
		 *
		 * Templated on the station type rather than expressed as a virtual hierarchy, matching the idiom this code
		 * already uses: TRoadLanePolyline<TPos, TSelf> is CRTP over exactly the same axis, and both ops derive from
		 * it. FCurbRoadPosition carries a curb height that FMarkRoadPosition has no use for, so the types genuinely
		 * differ and there is nothing to unify but the loop.
		 */
		template<typename TStation, typename FEmitFn>
		void ForEachOnMeshRun(const FRoadTriangulationData& Data, TArray<TStation>& Stations, FEmitFn&& Emit)
		{
			TArray<FVector2D> Points2D;
			Points2D.Reserve(Stations.Num());
			for (const TStation& V : Stations)
			{
				Points2D.Add(FVector2D(V.Location));
			}

			TArray<UE::Geometry::FIndex2i> Runs;
			ComputeOnMeshRuns(Data, Points2D, OnMeshToleranceCm, Runs);

			if (Runs.Num() == 1 && Runs[0].A == 0 && Runs[0].B == Stations.Num())
			{
				Emit(Stations, /*bWholeLine*/ true);
				return;
			}

			for (const UE::Geometry::FIndex2i& Run : Runs)
			{
				TArray<TStation> Sub(Stations.GetData() + Run.A, Run.B - Run.A);
				Emit(Sub, /*bWholeLine*/ false);
			}
		}
	}
}
