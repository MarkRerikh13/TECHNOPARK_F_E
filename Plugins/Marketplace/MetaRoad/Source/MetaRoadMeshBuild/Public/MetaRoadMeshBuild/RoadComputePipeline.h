/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "ModelingOperators.h"
#include "MeshOpPreviewHelpers.h"
#include "MetaRoadMeshBuild/Utils/StrongScriptInterface.h"
#include "MetaRoadMeshBuild/IRoadOpCompute.h"
#include "MetaRoadMeshBuild/RoadTriangulationData.h"
#include "MetaRoadMeshBuild/RoadLayerParams.h"

class IRoadMeshBuildHost;
class AMetaRoad;
class URoadSnapshotBackgroundCompute;
/** Global scope, like the class itself — it is a friend of the pipeline below (it creates the layer ops and
 *  hands each one the build's working set), and a friend declaration cannot introduce the name. */
class FRoadComputeFactoryRegistry;

namespace MetaRoad
{
	class FRoadComputePipeline;
	struct FRoadBuildTestAccess;

	// ---------------------------------------------------------------------------

	/**
	 * FRoadComputePipeline
	 *
	 * Per-actor (or per-SubGroup) container that owns AND drives the full compute stack for one road
	 * actor: the base triangulation (FRoadTriangulationOp via TriangulationCompute) plus the layer
	 * operators (LayerComputes) that consume the shared FRoadTriangulationData in parallel.
	 *
	 * Owns its lifecycle: Initialize() builds the stack, Tick() drives rebuilds + background computes.
	 * Rebuild requests from tool events are deferred (MarkDirty / RequestRebuildAll /
	 * HandlePropertyModified) and flushed on the next Tick(). Held via TSharedPtr; derives
	 * TSharedFromThis so it can hand a weak self-reference to the op factory and result callback.
	 *
	 * One scope per distinct SubGroup across ALL of the actor's IRoadComponent members (road splines and
	 * features alike). An actor with a single distinct sub-group collapses to one scope with SubGroup =
	 * NAME_None and an EMPTY GroupComponents — the legacy path, where "empty filter" means "take everything".
	 */
	class METAROADMESHBUILD_API FRoadComputePipeline : public TSharedFromThis<FRoadComputePipeline>
	{
	public:
		FRoadComputePipeline(TWeakObjectPtr<AMetaRoad> InTargetActor, FName InSubGroup,
		                       TArray<TWeakObjectPtr<UActorComponent>> InGroupComponents);

		/** Build the compute stack (triangulation factory/compute + layer operators) and wire callbacks. */
		void Initialize(IRoadMeshBuildHost& Host);

		/** Drive one frame: flush dirty/pending rebuilds, tick the background computes. Returns true if a rebuild was started this frame. */
		bool Tick(float DeltaTime);

		/** Build the whole stack synchronously on the calling thread (triangulation + every layer), without
		 *  background threading. Requires Initialize() to have been called. Used by synchronous hosts (thumbnails). */
		void BuildSynchronous();

		// Rebuild scheduling — called from tool event handlers, executed on the next Tick().
		void MarkDirty() { bIsDirty = true; }
		void RequestRebuildAll() { bRebuildAllPending = true; }
		void HandlePropertyModified(const FProperty& Property);
		void SetWireframe(bool bEnable);

		// Finalization / queries.
		void CancelAll();
		/** Cancel any in-flight background compute (triangulation + layers) WITHOUT destroying the preview
		 *  meshes. Unlike CancelAll() — which calls Cancel() on each layer, nulling its PreviewMesh and thus
		 *  requiring an immediate ResetPipelines() — this uses CancelCompute(), so the last-displayed meshes
		 *  survive and the pipeline stays tickable. Pending rebuild requests are dropped so the next Tick()
		 *  idles instead of restarting the build. */
		void CancelActiveComputes();
		/** Write every layer's asset(s)/component(s) onto OutputActor. @return false if any layer's write failed. */
		bool GenerateAssets(AActor* OutputActor, const FTransform3d& ActorToWorld);
		int  CountActiveTasks() const;
		bool TryFlushReport();

		/** Aggregate a layer operator's result info into this scope's status (called on op completion). */
		void AppendResultInfo(const UE::Geometry::FGeometryResult& Result);

		/** True while any rebuild is queued or the triangulation result is missing (mid-rebuild). Used as
		 *  the road-snapshot commit gate: it deliberately does NOT count running MESH layer computes —
		 *  snapshot freshness depends only on the triangulation and the snapshot layer itself. */
		bool HasPendingWork() const { return bIsDirty || bRebuildAllPending || PendingRebuildOps.Num() > 0 || !TriangulationResult; }

		/** The road-snapshot layer's compute wrapper, or null when the registry did not produce one. */
		URoadSnapshotBackgroundCompute* GetSnapshotCompute() const;

		/** The build-params bundle, asked of the host RIGHT NOW — never cached, so a factory closure reading
		 *  it at operator-creation time sees the same freshness the property sets used to provide. Falls back
		 *  to the bundle's C++ defaults when the pipeline has no host (defensive; Initialize sets one). */
		FRoadLayerParams GetFreshBuildParams() const;

		AMetaRoad* GetTargetActor() const { return TargetActor.Get(); }
		FName   GetSubGroup() const { return SubGroup; }
		/** This sub-group's members (road splines AND feature components). EMPTY = no filtering: the scope
		 *  covers every road component on the actor (single-sub-group actors take this path). */
		const TArray<TWeakObjectPtr<UActorComponent>>& GetGroupComponents() const { return GroupComponents; }
		const UE::Geometry::FGeometryResult& GetResultInfo() const { return GenerationResultInfo; }

		/**
		 * The ops' own debug lines, drained for drawing — the ONE thing a viewport needs out of a finished
		 * build that the snapshot does not carry, because it is diagnosis rather than data.
		 *
		 * It exists so the drawer does not have to hold the build result to reach one member of it. Anything
		 * else a consumer wants about a built road — its surface, its contours, its lanes, the zone of a
		 * triangle — is in AMetaRoad::RoadSnapshot, which is the contract; this is the exception that proves
		 * it, and it is deliberately shaped so nothing can be reached THROUGH it.
		 */
		void ForEachDebugLineBatch(TFunctionRef<void(const TArray<TPair<FVector, FVector>>& /*Lines*/,
		                                             const FColor& /*Color*/, float /*Thickness*/)> Func) const;

	private:
		/**
		 * THE BUILD'S WORKING SET, and it is private on purpose: everything downstream of a build reads the
		 * SNAPSHOT (AMetaRoad::RoadSnapshot), which is serialized, versioned and available at runtime, while
		 * this is a live, unserializable graph whose contents are meaningless the moment the next build starts.
		 *
		 * The friends below are the PRODUCERS — the registry hands it to the layer ops it creates, and the
		 * pipeline itself fills it — plus one door for the suite. A consumer that finds itself wanting this is
		 * asking for something the snapshot should carry; add the channel there instead.
		 */
		const TSharedPtr<MetaRoad::FRoadTriangulationData>& GetTriangulationResult() const { return TriangulationResult; }

		//~ Creates the layer ops and hands each one the working set. Its factory lambdas live inside a member
		//~ function of this class, so they inherit this friendship.
		friend class ::FRoadComputeFactoryRegistry;
		//~ The suite reaches in; the rule does not reach out. See FRoadBuildTestAccess.
		friend struct MetaRoad::FRoadBuildTestAccess;

		void DoRebuildAll();
		void DoRebuildOne(IRoadOpCompute& LayerCompute);
		void ShowReport() const;

		/**
		 * Game-thread "Snap to Ground" pass: when the actor's OverlapStrategy is SnapToGround, line-trace
		 * straight down under every triangulation vertex and pull its Z onto the hit point, then re-finalize
		 * normals + AABB. No-op for other strategies or when no target world is available. Must run after the
		 * triangulation result is set and BEFORE layer ops consume it.
		 */
		void ApplyGroundSnap(MetaRoad::FRoadTriangulationData& Data);

		// Raw (not weak) on purpose: this pipeline is owned by the host, so OwningHost always outlives it.
		IRoadMeshBuildHost* OwningHost = nullptr;
		TWeakObjectPtr<AMetaRoad> TargetActor;
		FName SubGroup = NAME_None;
		TArray<TWeakObjectPtr<UActorComponent>> GroupComponents;

		/** Shared triangulation result produced by TriangulationCompute and consumed by all LayerComputes. */
		TSharedPtr<MetaRoad::FRoadTriangulationData> TriangulationResult;

		/** Owned lambda factory for the base operator. Must outlive TriangulationCompute. */
		TUniquePtr<UE::Geometry::IGenericDataOperatorFactory<MetaRoad::FRoadTriangulationData>> TriangulationOpFactory;

		/** Background compute that drives FRoadTriangulationOp. Notified when TriangulationResult changes. */
		TUniquePtr<TGenericDataBackgroundCompute<MetaRoad::FRoadTriangulationData>> TriangulationCompute;

		/** Mesh and attribute compute wrappers — one per registered operator. */
		TArray<TStrongScriptInterface<IRoadOpCompute>> LayerComputes;

		UE::Geometry::FGeometryResult GenerationResultInfo = {};
		bool bNeedGenerateReport = false;
		bool bIsDirty = true; // start dirty so the first Tick builds

		bool bRebuildAllPending = false;
		TSet<IRoadOpCompute*> PendingRebuildOps;
	};

	/**
	 * THE SUITE'S DOOR to a finished build's working set, and the only one.
	 *
	 * The tests assert about what the build PRODUCES — claimed triangles, recovered chains, the decal cut —
	 * and none of that is in the snapshot, nor should be: the snapshot carries what consumers read, while
	 * these are the internals whose invariants the suite exists to pin. So the test module reaches in.
	 *
	 * THE DIRECTION STAYS INWARD. This is a question the suite asks, not an answer another module may depend
	 * on: a shipping consumer that wants a built road's geometry reads AMetaRoad::RoadSnapshot. Named rather
	 * than left as a public accessor so that the next person wanting the data has to type something that says
	 * what they are doing.
	 */
	struct METAROADMESHBUILD_API FRoadBuildTestAccess
	{
		static const TSharedPtr<FRoadTriangulationData>& GetTriangulationResult(const FRoadComputePipeline& Pipeline)
		{
			return Pipeline.GetTriangulationResult();
		}
	};
}
