/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/RoadComputePipeline.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadMeshBuild/GenericDataBackgroundCompute.h"
#include "MetaRoadMeshBuild/RoadSnapshotBackgroundCompute.h"
#include "MetaRoadMeshBuild/Ops/RoadLayerOps.h"
#include "MetaRoadMeshBuild/RoadComputeFactoryRegistry.h"
#include "MetaRoadModule.h"
#include "MetaRoadActor.h" // AMetaRoad (TargetActor weak ptr complete type)
#include "Engine/World.h"          // UWorld::LineTraceSingleByChannel (Snap to Ground)
#include "CollisionQueryParams.h"  // FCollisionQueryParams / SCENE_QUERY_STAT

using namespace UE::Geometry;
using namespace MetaRoad;

namespace
{
	UE::Geometry::EBackgroundComputeTaskStatus GetLastComputeStatus(TGenericDataBackgroundCompute<MetaRoad::FRoadTriangulationData>& Compute)
	{
		class FAccessor : public TGenericDataBackgroundCompute<MetaRoad::FRoadTriangulationData>
		{
		public:
			UE::Geometry::EBackgroundComputeTaskStatus GetLastComputeStatus() const { return this->BackgroundCompute->CheckStatus().TaskStatus; }
		};

		return static_cast<FAccessor*>(&Compute)->GetLastComputeStatus();
	}
}

// -----------------------------------------------------------------------------------------------------
// FRoadComputePipeline
// -----------------------------------------------------------------------------------------------------

FRoadComputePipeline::FRoadComputePipeline(TWeakObjectPtr<AMetaRoad> InTargetActor, FName InSubGroup,
                                               TArray<TWeakObjectPtr<UActorComponent>> InGroupComponents)
	: TargetActor(InTargetActor)
	, SubGroup(InSubGroup)
	, GroupComponents(MoveTemp(InGroupComponents))
{
}

void FRoadComputePipeline::Initialize(IRoadMeshBuildHost& Host)
{
	OwningHost = &Host;

	// Lambda factory for the base (Delaunay) operator. Captures a weak self only.
	//
	// RUNS ON THE GAME THREAD, not on a worker: TBackgroundModelingComputeSource::StartNewCompute() calls
	// MakeNewOperator() and only THEN StartBackgroundTask(), and StartNewCompute is reachable only from
	// Tick / NotifyActiveComputeInvalidated / ExtractResult -- all driven from FRoadComputePipeline::Tick.
	// Only CalculateResult is off-thread.
	//
	// This comment used to claim the opposite, which mattered twice over: it hid that the whole input gather
	// (SetActorWithRoads -- pool Acquire, NewObject, CloneFrom, GeneratePolygons) is game-thread work on
	// every single rebuild, and it told anyone reading that a legitimate NewObject here was a race.
	TriangulationOpFactory = MakeUnique<TLambdaGenericDataFactory<FRoadTriangulationData>>(
		[WeakSelf = AsWeak()]() -> TUniquePtr<TGenericDataOperator<FRoadTriangulationData>>
		{
			TUniquePtr<FRoadTriangulationOp> Op = MakeUnique<FRoadTriangulationOp>();
			auto Scope = WeakSelf.Pin();
			// Build values come from the HOST through the params bundle (the params cut) — the factory never
			// reads a property set. Asked fresh per creation, so edits are picked up at the same cadence the
			// old direct reads had; no scope -> the bundle's C++ defaults, which mirror the authoring CDOs.
			if (Scope)
			{
				const FRoadLayerParams LayerParams = Scope->GetFreshBuildParams();
				Op->Build = LayerParams.Build;
				Op->Params = LayerParams.Tri;
			}
			// Scope/actor may be gone by the time this runs on a worker thread — SetActorWithRoads is null-safe.
			static const TArray<TWeakObjectPtr<UActorComponent>> EmptyFilter;
			Op->SetActorWithRoads(Scope ? Scope->GetTargetActor() : nullptr,
			                      Scope ? Scope->GetGroupComponents() : EmptyFilter);
			return Op;
		});

	TriangulationCompute = MakeUnique<TGenericDataBackgroundCompute<MetaRoad::FRoadTriangulationData>>();
	TriangulationCompute->Setup(TriangulationOpFactory.Get());
	TriangulationCompute->OnResultUpdated.AddLambda(
		[this](const TUniquePtr<MetaRoad::FRoadTriangulationData>& Data)
		{
			// The delegate is owned by TriangulationCompute, itself owned by this scope, which is
			// owned by the host, so OwningHost is always valid when the callback fires.
			if (OwningHost)
			{
				OwningHost->NotifyMeshUpdated();
			}
			if (TriangulationCompute->HaveValidResult())
			{
				TriangulationResult = TSharedPtr<MetaRoad::FRoadTriangulationData>(TriangulationCompute->Shutdown().Release());
				GenerationResultInfo = TriangulationResult->ResultInfo;
				// Game-thread Snap to Ground pass — must run before the layers consume the result.
				if (TriangulationResult && !TriangulationResult->ResultInfo.HasFailed())
				{
					ApplyGroundSnap(*TriangulationResult);
				}
			}
			else
			{
				TriangulationResult.Reset();
				GenerationResultInfo = { EGeometryResultType::Failure };
			}
			for (auto& Layer : LayerComputes)
			{
				Layer->InvalidateResult();
			}
		}
	);

	auto& RoadComputeFactories = FRoadComputeFactoryRegistry::Get().GetFactories();
	LayerComputes.Reserve(RoadComputeFactories.Num());
	for (auto& [FactoryName, Factory] : RoadComputeFactories)
	{
		IRoadOpCompute* RoadCompute = Factory.Execute(&Host, AsWeak());
		check(RoadCompute);
		check(RoadCompute->AsObject()); // every IRoadOpCompute is a UObject
		TStrongScriptInterface<IRoadOpCompute> Interface;
		Interface.SetObject(RoadCompute->AsObject());
		Interface.SetInterface(RoadCompute);
		LayerComputes.Add(Interface);
	}
}

bool FRoadComputePipeline::Tick(float DeltaTime)
{
	if (bIsDirty)
	{
		bRebuildAllPending = true;
		bIsDirty = false;
	}

	TriangulationCompute->Tick(DeltaTime);

	bool bStartedRebuild = false;

	if (bRebuildAllPending)
	{
		DoRebuildAll();
		bRebuildAllPending = false;
		PendingRebuildOps.Reset();
		bStartedRebuild = true;
	}

	for (IRoadOpCompute* Op : PendingRebuildOps)
	{
		DoRebuildOne(*Op);
		bStartedRebuild = true;
	}
	PendingRebuildOps.Reset();

	for (auto& Layer : LayerComputes)
	{
		Layer->Tick(DeltaTime);
	}

	return bStartedRebuild;
}

void FRoadComputePipeline::BuildSynchronous()
{
	// A synchronous build satisfies any queued rebuild by definition — clear the deferred flags so
	// HasPendingWork() answers honestly afterwards (they start true and nothing else clears them here).
	bIsDirty = false;
	bRebuildAllPending = false;
	PendingRebuildOps.Reset();

	// Triangulation, synchronously — mirrors the OnResultUpdated path (line ~86) without Shutdown()/threads.
	TriangulationResult.Reset();
	if (TriangulationOpFactory)
	{
		TUniquePtr<TGenericDataOperator<FRoadTriangulationData>> Op = TriangulationOpFactory->MakeNewOperator();
		if (Op)
		{
			Op->CalculateResult(nullptr);
			TriangulationResult = TSharedPtr<FRoadTriangulationData>(Op->ExtractResult().Release());
		}
	}

	if (!TriangulationResult)
	{
		GenerationResultInfo = { EGeometryResultType::Failure };
		return;
	}
	GenerationResultInfo = TriangulationResult->ResultInfo;
	if (TriangulationResult->ResultInfo.HasFailed())
	{
		return;
	}

	// Game-thread Snap to Ground pass — must run before the layers consume the result.
	ApplyGroundSnap(*TriangulationResult);

	// Each layer, synchronously (reads TriangulationResult through its MakeOp closure).
	for (auto& Layer : LayerComputes)
	{
		Layer->ComputeSynchronous();
	}
}

void FRoadComputePipeline::ApplyGroundSnap(FRoadTriangulationData& Data)
{
	// Build values come from the host through the params bundle (the params cut) — same source and same
	// freshness as the op factory in Initialize.
	const FRoadBuildSettings Build = GetFreshBuildParams().Build;

	if (Build.OverlapStrategy != ERoadOverlapStrategy::SnapToGround)
	{
		return;
	}

	UWorld* World = OwningHost ? OwningHost->GetTargetWorld() : nullptr;
	if (!World)
	{
		return; // e.g. the road-profile preview/thumbnail world — keep the op's fallback Z
	}

	// Ignore the road's own geometry so the downward trace can't snap the road onto itself.
	FCollisionQueryParams Query(SCENE_QUERY_STAT(MetaRoadSnapToGround), Build.bSnapTraceComplex);
	if (AMetaRoad* Actor = GetTargetActor())
	{
		Query.AddIgnoredActor(Actor);
#if WITH_EDITORONLY_DATA
		// The baked actor only exists where a bake can run, and its pointer is editor-only so that World
		// Partition does not read it as a runtime actor reference (see AMetaRoad::LastGeneratedActor).
		if (AActor* Gen = Actor->LastGeneratedActor)
		{
			Query.AddIgnoredActor(Gen);
		}
#endif
	}

	const double HeightAbove = Build.SnapTraceHeightAbove;
	const double DepthBelow = Build.SnapTraceDepthBelow;
	const double GroundOffset = Build.SnapGroundOffset;
	const ECollisionChannel Channel = Build.SnapTraceChannel.GetValue();

	// ONE LINE TRACE PER VERTEX, ON THE GAME THREAD, SYNCHRONOUSLY. That is the whole cost model, and it is
	// linear in a vertex count the user now controls directly: surface refinement at a small
	// TargetEdgeLength multiplies it. This fires from OnResultUpdated, i.e. on every rebuild, so the cost
	// lands as an editor stall each time a spline is dragged, once per actor.
	//
	// It is NOT parallelised: scene queries from worker threads have no precedent in the engine's own code, and
	// guessing at their thread-safety is not worth an editor crash. The real fix is to slice the loop across
	// ticks behind a progress notification, the way UMetaRoadFbxExportHost already does -- a change to the
	// pipeline's state machine, not to this loop. Until then the cost is at least announced.
	constexpr int32 SnapWarnVertexCount = 20000;
	if (Data.Vertices3d.Num() >= SnapWarnVertexCount)
	{
		UE_LOG(LogMetaRoad, Warning,
			TEXT("Snap to Ground: %d synchronous line traces on the game thread -- expect a stall. ")
			TEXT("Raise Triangle Size, or switch Overlap Strategy off Snap to Ground, to reduce it."),
			Data.Vertices3d.Num());
	}

	// Stash the pre-snap heights (parallel to Vertices3d, allocated only when the snap actually runs).
	// Consumed by the landscape-mesh capture: fitting the landscape to the SNAPPED surface while the snap
	// follows the landscape would sink the road by ~HeightOffset per rebuild round; fitting to the
	// pre-snap (authored) surface converges in one round — the same fixed point the analytic Splines fit
	// has always had.
	Data.PreSnapZ.SetNumUninitialized(Data.Vertices3d.Num());

	// Vertices are in world space — trace start/end build directly, no transform needed.
	for (int32 VID = 0; VID < Data.Vertices3d.Num(); ++VID)
	{
		FArrangementVertex3d& V = Data.Vertices3d[VID];
		Data.PreSnapZ[VID] = V.Vertex.Z;

		// The cross-section profile is already baked into V.Vertex.Z by the op, so the trace window is built
		// from the UN-profiled height: a deep gutter would otherwise walk the window down and out of
		// SnapTraceHeightAbove. The drop is then re-applied on top of the terrain, so the profile survives a
		// pass that otherwise replaces Z outright. ProfileDrop is 0 whenever the feature is off.
		//
		// The surface noise is removed and re-applied the same way and for both halves of that reason: it is
		// part of what the op authored rather than part of where the ground is, so the trace must not start
		// from a peak, and the bumps must survive a pass that overwrites Z. Without this a road with Snap to
		// Ground on comes back exactly as flat as the terrain under it -- the noise switched on, the log
		// reporting it applied, and nothing on screen.
		const double BaseZ = V.Vertex.Z + V.ProfileDrop - V.NoiseOffset;
		const FVector Start(V.Vertex.X, V.Vertex.Y, BaseZ + HeightAbove);
		const FVector End(V.Vertex.X, V.Vertex.Y, BaseZ - DepthBelow);

		FHitResult Hit;
		if (World->LineTraceSingleByChannel(Hit, Start, End, Channel, Query))
		{
			V.Vertex.Z = Hit.ImpactPoint.Z + GroundOffset - V.ProfileDrop + V.NoiseOffset;
		}
		// miss -> keep the op-computed fallback Z (which already includes the profile)
	}

	// Z changed -> recompute normals (+ optional smoothing) and rebuild the AABB tree on the game thread.
	Data.FinalizeVertexGeometry(Build.bSmoothAfterSnap, Build.SmoothSpeed, Build.Smoothness, Build.SeamSmoothing,
	                            /*bRebuildSpatial*/ true, nullptr);
}

void FRoadComputePipeline::ForEachDebugLineBatch(
	TFunctionRef<void(const TArray<TPair<FVector, FVector>>&, const FColor&, float)> Func) const
{
	// Empty unless an op's own debug toggle is on (FSplineMeshOp's bDrawRefSplines, say), so this is a no-op
	// on an ordinary build rather than something a caller has to guard.
	if (TriangulationResult.IsValid())
	{
		TriangulationResult->DebugDraw.ForEach([&Func](const auto& Batch)
		{
			Func(Batch.Lines, Batch.Color, Batch.Thickness);
		});
	}
}

FRoadLayerParams FRoadComputePipeline::GetFreshBuildParams() const
{
	FRoadLayerParams Params;
	if (OwningHost)
	{
		OwningHost->FillBuildParams(GetTargetActor(), Params);
	}
	return Params;
}

void FRoadComputePipeline::DoRebuildAll()
{
	TriangulationCompute->Cancel();

	for (auto& Layer : LayerComputes)
	{
		Layer->CancelCompute();
	}

	GenerationResultInfo = EGeometryResultType::InProgress;
	TriangulationResult.Reset();
	bNeedGenerateReport = true;
	TriangulationCompute->InvalidateResult();
}

void FRoadComputePipeline::DoRebuildOne(IRoadOpCompute& LayerCompute)
{
	bNeedGenerateReport = true;

	// Re-seed the pipeline-wide accumulator from the base mesh's own result instead of blanking it. Blanking
	// dropped the triangulation's errors and warnings out of the status button and the report while the mesh
	// still had them -- and since the base is NOT rebuilt here, nothing would ever put them back.
	//
	// The other LAYERS' entries are still lost, and that is not fixable from here: this is one accumulator
	// with no per-layer breakdown to rebuild from. What it does fix is the loss that was both silent and
	// permanent.
	GenerationResultInfo = TriangulationResult ? TriangulationResult->ResultInfo
	                                           : FGeometryResult{ EGeometryResultType::InProgress };

	LayerCompute.CancelCompute();
	LayerCompute.InvalidateResult();
}

void FRoadComputePipeline::HandlePropertyModified(const FProperty& Property)
{
#if !WITH_METADATA
	// The rebuild tags are PROPERTY METADATA, which a cooked build does not carry — and neither does it
	// carry the Details-panel editing that fires this. Any runtime caller gets the safe answer.
	RequestRebuildAll();
#else
	static const FName RebuildAll = "RebuildAll";

	if (Property.HasMetaData(RebuildAll))
	{
		RequestRebuildAll();
		return;
	}

	if (bRebuildAllPending)
	{
		return; // a full rebuild is already queued
	}

	// And the same holds once that full rebuild has STARTED. DoRebuildAll clears bRebuildAllPending and drops
	// TriangulationResult in the same breath, so from then until the new result lands there is no base mesh
	// for a layer to build against -- a window of seconds on a large road. Queueing a layer anyway reached
	// the factory lambdas, which dereference GetTriangulationResult() unguarded to copy a triangulation
	// param: editing a Drive Surface / Decals / Sidewalks / Lofting / Spline-Meshes property mid-rebuild
	// crashed the editor.
	//
	// Skipping loses nothing. When the base lands, OnResultUpdated invalidates EVERY layer, so the edited
	// property is picked up there -- one rebuild later, and with a mesh to build on.
	if (!TriangulationResult)
	{
		return;
	}

	for (auto& Layer : LayerComputes)
	{
		for (const FName& Tag : Layer->GetRebuildTags())
		{
			if (Property.HasMetaData(Tag))
			{
				PendingRebuildOps.Add(Layer.GetInterface());
				break;
			}
		}
	}
#endif // WITH_METADATA
}

void FRoadComputePipeline::SetWireframe(bool bEnable)
{
	for (auto& Layer : LayerComputes)
	{
		Layer->EnableWireframe(bEnable);
	}
}

void FRoadComputePipeline::CancelAll()
{
	if (TriangulationCompute)
	{
		TriangulationCompute->Cancel();
	}
	for (auto& Layer : LayerComputes)
	{
		Layer->Cancel();
	}
}

void FRoadComputePipeline::CancelActiveComputes()
{
	// TriangulationCompute is a data compute (no preview mesh) — Cancel() just aborts the task.
	if (TriangulationCompute)
	{
		TriangulationCompute->Cancel();
	}
	// Layers MUST use CancelCompute() (aborts the background task, keeps PreviewMesh) rather than
	// Cancel() (which nulls PreviewMesh — the next Tick() would then dereference null and crash).
	for (auto& Layer : LayerComputes)
	{
		Layer->CancelCompute();
	}

	// Drop any queued rebuild + pending report so the next Tick() idles and no stale report is flushed.
	bIsDirty = false;
	bRebuildAllPending = false;
	PendingRebuildOps.Reset();
	bNeedGenerateReport = false;
}

bool FRoadComputePipeline::GenerateAssets(AActor* OutputActor, const FTransform3d& ActorToWorld)
{
	bool bAllWritesOk = true;
	for (auto& Layer : LayerComputes)
	{
		bAllWritesOk &= Layer->ShutdownAndGenerateAssets(OutputActor, ActorToWorld);
	}
	return bAllWritesOk;
}

URoadSnapshotBackgroundCompute* FRoadComputePipeline::GetSnapshotCompute() const
{
	for (const TStrongScriptInterface<IRoadOpCompute>& Layer : LayerComputes)
	{
		if (auto* Snapshot = Cast<URoadSnapshotBackgroundCompute>(Layer.GetObject()))
		{
			return Snapshot;
		}
	}
	return nullptr;
}

int FRoadComputePipeline::CountActiveTasks() const
{
	auto IsActive = [](EBackgroundComputeTaskStatus Status)
	{
		return Status != EBackgroundComputeTaskStatus::NotComputing;
	};

	int Count = 0;
	if (TriangulationCompute && IsActive(GetLastComputeStatus(*TriangulationCompute)))
	{
		++Count;
	}
	for (auto& Layer : LayerComputes)
	{
		if (IsActive(Layer->GetLastComputeStatus()))
		{
			++Count;
		}
	}
	return Count;
}

bool FRoadComputePipeline::TryFlushReport()
{
	if (bNeedGenerateReport && CountActiveTasks() == 0)
	{
		ShowReport();
		bNeedGenerateReport = false;
		return true;
	}
	return false;
}

void FRoadComputePipeline::AppendResultInfo(const FGeometryResult& InResult)
{
	GenerationResultInfo.Errors.Append(InResult.Errors);
	GenerationResultInfo.Warnings.Append(InResult.Warnings);
	GenerationResultInfo.Result = FMath::Max(GenerationResultInfo.Result, InResult.Result);
}

void FRoadComputePipeline::ShowReport() const
{
	if (!TargetActor.IsValid()) return;

	int StatNumTriangles = 0;
	int StatNewVertices = 0;
	auto AddStat = [&StatNumTriangles, &StatNewVertices](const IRoadOpCompute& RoadOpCompute)
	{
		if (RoadOpCompute.HaveValidNonEmptyResult())
		{
			StatNewVertices += RoadOpCompute.GetNumVertices();
			StatNumTriangles += RoadOpCompute.GetNumTriangles();
		}
	};

	for (auto& It : LayerComputes)
	{
		AddStat(*It);
	}

	UE_LOG(LogMetaRoad, Log, TEXT("----------------- Generation Report: %s ----------------"), *TargetActor->GetActorNameOrLabel());
	UE_LOG(LogMetaRoad, Log, TEXT("\t\t Num triangles: %i"), StatNumTriangles);
	UE_LOG(LogMetaRoad, Log, TEXT("\t\t Num vertices: %i"), StatNewVertices);
	if (GenerationResultInfo.Errors.Num())
	{
		UE_LOG(LogMetaRoad, Log,  TEXT("\t\t Error messages: "));
		for (auto& It : GenerationResultInfo.Errors)
		{
			UE_LOG(LogMetaRoad, Log, TEXT("\t\t\t %s"), *It.Message.ToString());
		}
	}
	if (GenerationResultInfo.Warnings.Num())
	{
		UE_LOG(LogMetaRoad, Log, TEXT("\t\t Warning messages: "));
		for (auto& It : GenerationResultInfo.Warnings)
		{
			UE_LOG(LogMetaRoad, Log, TEXT("\t\t\t %s"), *It.Message.ToString());
		}
	}
}

