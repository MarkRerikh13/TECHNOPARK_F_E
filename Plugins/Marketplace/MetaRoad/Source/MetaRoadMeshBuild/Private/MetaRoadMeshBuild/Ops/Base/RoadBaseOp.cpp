/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h"
#include "MetaRoadMeshBuild/RoadBuildCancel.h"
#include "RoadBuildStages.h"
#include "MetaRoadMeshBuild/RoadArrangementBuilder.h"
#include "MetaRoadModule.h"
#include "MetaRoadActor.h" // AMetaRoad (SetActorWithRoads param)
#include "MetaRoadMeshBuild/RoadSplineEditorComponent.h"
#include "MetaRoadMeshBuild/RoadBuildFingerprint.h"
#include "MetaRoadMeshBuild/RoadJointWalk.h" // GatherCrossScopeInputs, SeamStationTolerance
#include "Attributes/RoadLaneAttributeCrossSection.h" // external-end profile snapshot (game thread)
#include "MetaRoadMeshBuild/MetaRoadBuildSettings.h" // a connected road's own settings (game thread)
#include "MetaRoadMeshBuild/ToolPropertySets.h"      // UTriangulateRoadToolProperties::GetEffectiveSurfaceNoiseField



#define LOCTEXT_NAMESPACE "RoadBaseOperator"

using namespace MetaRoad;



FRoadTriangulationOp::~FRoadTriangulationOp()
{
}

void FRoadTriangulationOp::SetActorWithRoads(const AMetaRoad* Actor,
                                          const TArray<TWeakObjectPtr<UActorComponent>>& ComponentFilter)
{
	Result = MakeUnique<FRoadTriangulationData>();

	// The target actor may have been destroyed between scheduling and this background run — fail gracefully.
	if (!Actor)
	{
		Result->ResultInfo = { UE::Geometry::EGeometryResultType::Failure };
		return;
	}

	Result->Inputs.ActorTransform = Actor->GetTransform();

	// Sub-group membership. EMPTY filter = this scope covers the whole actor (single-sub-group actors), so
	// everything passes. Applied to BOTH participant kinds below — road splines and feature components —
	// which is what keeps a feature out of the sub-groups it does not belong to.
	auto IsInGroup = [&ComponentFilter](const UActorComponent* C)
	{
		return ComponentFilter.IsEmpty()
			|| ComponentFilter.ContainsByPredicate([C](const TWeakObjectPtr<UActorComponent>& W) { return W.Get() == C; });
	};

	TArray<const URoadSplineComponent*> Splines;
	Actor->GetComponents(Splines);
	Splines = Splines.FilterByPredicate(IsInGroup);

	Result->Inputs.Splines.Reserve(Splines.Num());
	for (auto& Spline : Splines)
		Result->Inputs.Splines.Emplace(FRoadSplineEditorComponentPool::Get().Acquire(Spline));

	// ===== Everything about the roads this scope is CONNECTED to =====
	// One call, on the game thread, reading only the authored model -- see RoadJointWalk.h for why those two
	// facts are the whole design. It fills five channels of Inputs and raises one latch.
	{
		FRoadCrossScopeNoise Noise;
		Noise.bEnabled = Params.bSurfaceNoise;
		Noise.Field = Params.SurfaceNoiseField;

		bool bNeighbourNotLoaded = false;
		GatherCrossScopeInputs(*Actor, Splines, Noise, Result->Inputs, bNeighbourNotLoaded);
		if (bNeighbourNotLoaded)
		{
			UE_LOG(LogMetaRoad, Warning,
				TEXT("MetaRoad build: at least one joint on '%s' has a connected road that is named but not ")
				TEXT("reachable -- an unloaded package, or a component not registered yet. The seam normal and ")
				TEXT("the texture origin were SKIPPED there rather than guessed, so those joints build as they ")
				TEXT("did before; load the neighbouring cell and rebuild to close them."),
				*Actor->GetActorNameOrLabel());
		}
	}

	TArray<UActorComponent*> RoadPolygons = Actor->GetComponentsByInterface(URoadFeatureInterface::StaticClass());
	for (auto& It : RoadPolygons)
	{
		if (!IsInGroup(It))
		{
			continue;
		}
		if (const auto* Polygon = Cast<IRoadFeatureInterface>(It))
		{
			// Root the producer BEFORE reading it: what it hands us below are UObject pointers inside plain structs,
			// invisible to GC (see FRoadTriangulationData::FeatureComponents). The component owns them all, so this
			// one ref keeps the whole contribution alive until the sweep ops have consumed it.
			Result->Inputs.FeatureComponents.Emplace(It);

			TArray<FRoadPolygonData> Polygons;
			Polygon->GeneratePolygons(Polygons);
			Result->Inputs.SimplePolygons.Append(MoveTemp(Polygons));

			// Profile-follows-spline feature lines (curbs/marks). Runs on this worker thread, so the component
			// copies soft profile refs only; the consuming ops resolve them in their constructors, on the game thread.
			TArray<FRoadFeatureLine> Lines;
			Polygon->GenerateFeatureLines(Lines);
			Result->Inputs.FeatureLines.Append(MoveTemp(Lines));
		}
	}

}

void FRoadTriangulationOp::CalculateResult(FProgressCancel* Progress)
{
	//SCOPE_LOG_TIME_IN_SECONDS(TEXT("    Full time"), nullptr);

	// THIS FUNCTION IS THE ORDER. Every stage body lives in MetaRoad::BuildStages (RoadBuildStages.h), which
	// documents what each one may assume about the ones before it -- the order is load-bearing in ways that are
	// not visible from here. A stage returns false when the build must stop; Data.ResultInfo already carries
	// whether that was a cancel or a failure, so there is nothing to plumb.
	using namespace MetaRoad::BuildStages;

	Result->ResultInfo.Result = EGeometryResultType::InProgress;
	Result->Params = Params;

	if (!Initialize(*Result, Progress)) { return; }

	// Arrange -- THE OPEN PHASE, and this brace is what it is. Inserting requires a FRoadArrangementBuilder, the
	// builder exists only in here, and Close() (which sizes the vertex table and so establishes the hug contract)
	// is the last thing it does. Order inside is load-bearing: a later insert splits the edges already present.
	{
		FRoadArrangementBuilder Builder(*Result, Build.VertexSnapTol);

		if (!AddLanePolygons(*Result, Builder, Build, Progress)) { return; }
		if (!AddLoopPolygons(*Result, Builder, Progress)) { return; }
		if (!AddSimplePolygons(*Result, Builder, Progress)) { return; }
		if (!InsertWeldedFeatureLines(*Result, Builder, Progress)) { return; }
		if (!MatchMagnetizedFeatureLines(*Result, Builder, Progress)) { return; }
		if (!ConditionBoundaries(*Result, Builder, Progress)) { return; }

		Builder.Close();
	}

	// Lift + recover. After this the graph's edges are final and everything derived from them is valid.
	if (!CompleteArrangement(*Result, Progress)) { return; }
	if (!RefineSurfaces(*Result, Progress)) { return; }

	// Triangulate + claim. The Delaunay is kept alive across both: the claim re-fills per polygon against it.
	if (!FindBoundaries(*Result, Progress)) { return; }

	FDelaunay2 Delaunay;
	if (!Triangulate(*Result, Delaunay, Progress)) { return; }
	if (!ClaimTriangles(*Result, Delaunay, Progress)) { return; }

	// Resolve the one 3D surface. bHasSurfaceInfo is threaded rather than stored: it is a fact about THIS
	// height pass (which vertices may drive Z), not about the mesh, and nothing downstream has any use for it.
	// Curb cuts, once the vertex set is final: a ramp belongs to a PLACE, so it is applied to every vertex in
	// reach rather than by whichever polygon authored it (which stopped at the seam with its neighbour).
	if (!ApplyCurbCuts(*Result, Progress)) { return; }

	TArray<bool> bHasSurfaceInfo;
	if (!ResolveHeight(*Result, Build, bHasSurfaceInfo, Progress)) { return; }
	if (!BlendOverlaps(*Result, Build, bHasSurfaceInfo, Progress)) { return; }
	if (!ApplyEdgeProfile(*Result, Progress)) { return; }
	if (!ApplySurfaceNoise(*Result, Progress)) { return; }
	if (!Finalize(*Result, Build, Progress)) { return; }

	// Last, and only on a build that got this far: a hash of what came out, so a refactor can be A/B'd
	// against the build before it instead of against a screenshot. Off unless meta.road.BuildFingerprint.
	BuildFingerprint::LogBaseMesh(*Result);

	Result->ResultInfo.SetSuccess();
}

#undef LOCTEXT_NAMESPACE
