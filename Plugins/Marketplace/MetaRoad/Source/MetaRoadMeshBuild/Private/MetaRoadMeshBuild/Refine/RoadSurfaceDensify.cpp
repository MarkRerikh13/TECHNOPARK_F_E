/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "RoadSurfaceDensify.h"

#include "RoadDensityParams.h"
#include "RoadLaneAlignedRows.h"
#include "RoadSizingField.h"
#include "RoadSurfacePointSink.h"
#include "RoadSurfaceRefine.h"

#include "MetaRoadMeshBuild/RoadTriangulationData.h"

using namespace MetaRoad;

SurfaceDensify::FResult MetaRoad::SurfaceDensify::Run(FRoadTriangulationData& Data,
                                                      const FRoadDensityParams& Params, FProgressCancel* Progress)
{
	FResult Result;
	if (!Params.IsActive() || !Data.HasArrangement())
	{
		return Result;
	}

	// One sink for every producer: one segment index over all arrangement edges, one polygon index, one budget.
	FRoadSurfacePointSink Sink(Data, Params.H, Params.MaxNewVertices);

	// ONE FIELD, BUILT ONCE, SHARED BY BOTH PRODUCERS -- and its coarse end is the USER's TargetEdgeLength,
	// never Params.H. In Aligned the latter is the shrunken row pitch, and deriving anything from it that will
	// be compared against a quality target cancels the very factor that makes the two modes share one refiner
	// (see FRoadSurfaceRefineParams::From). The row producer converts to its own pitch explicitly, through
	// FRoadAlignedRowParams::PitchPerSize, so the factor is applied exactly once and visibly.
	//
	// Built BEFORE the rows now, where it used to sit between them and the refiner: the rows are graded too.
	FRoadSizingField Sizing;
	SizingField::BuildForScope(Sizing, Data, Params, Params.UserTargetEdgeLength);
	Result.bGraded = Sizing.IsGraded();

	// Rows FIRST, refinement second. Not interchangeable: refinement is the finisher that repairs whatever the
	// rows could not reach, and it can only add points, never move the ones already placed.
	if (Params.Mode == ESurfaceDensityMode::Aligned)
	{
		const FRoadAlignedRowParams RowParams = FRoadAlignedRowParams::FromDensity(Params);
		Result.Rows = LaneAlignedRows::Run(Data, Sink, RowParams, Sizing, Progress);
	}

	const FRoadSurfaceRefineParams RefineParams = FRoadSurfaceRefineParams::From(Params);
	Result.Refine = SurfaceRefine::Run(Data, Sink, RefineParams, Sizing, Progress);

	Result.bBudgetExhausted = Sink.IsFull();

	// THE HUG CONTRACT, grown ONCE and only here -- now expressed as ending the sink's phase rather than as a
	// line the orchestrator remembers to write. Vertices3d is indexed 1:1 by arrangement VID, and every producer
	// above appended vertices to the graph without touching it. SetNum reallocates and MOVES the existing
	// entries, which is safe exactly here: nothing holds a reference into Vertices3d across this point (Infos is
	// keyed by FProceduralPolygon*, and the FRoadVertexInfo* in FTriInfo only ever live inside a single FindTri
	// call). Growing it per producer instead is how a short array reaches the claim stage.
	Sink.Close();

	return Result;
}
