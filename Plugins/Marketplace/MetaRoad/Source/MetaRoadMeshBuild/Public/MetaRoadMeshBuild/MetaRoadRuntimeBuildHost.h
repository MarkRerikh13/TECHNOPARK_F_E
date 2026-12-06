/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "MetaRoadMeshBuild/IRoadMeshBuildHost.h"
#include "MetaRoadRuntimeBuildHost.generated.h"

class AMetaRoad;
class UWorld;
class UMaterialInterface;

/** What a finished mesh layer BECOMES in a runtime build — the top of the output-artifact ladder, chosen by
 *  a setting instead of by C++. Anything finer (a custom component, no component at all, a mesh handed
 *  straight to gameplay) is the LayerMeshWriter hook below, which sees the same FRoadLayerMeshResult. */
UENUM(BlueprintType)
enum class ERoadRuntimeMeshOutput : uint8
{
	/** A UDynamicMeshComponent per layer piece: no asset of any kind, collision straight from the mesh,
	 *  and cheap to rebuild in place. The default, and what a road that changes during play wants. */
	DynamicMeshComponent,

	/** A transient UStaticMesh (in memory only) per layer piece, drawn by a UStaticMeshComponent: the
	 *  cheaper draw path when many roads are generated once and never change. Collision is best-effort —
	 *  complex-as-simple over a runtime-built mesh relies on runtime physics cooking. */
	TransientStaticMesh,

	/** Build the data, materialize nothing. For a road whose snapshot is the point (projection, ZoneGraph,
	 *  PCG) and whose surface is drawn by something else entirely. */
	None
};

/**
 * UMetaRoadRuntimeBuildHost
 *
 * The RUNTIME IRoadMeshBuildHost: builds a road's meshes in a running game — no editor, no content assets,
 * no level mutation beyond the components it attaches to the road actor itself.
 *
 * It is deliberately thin, because stage A3 left almost nothing for it to do: the build core is a runtime
 * module, the authoring settings serialize into cooked builds, and the interface's own defaults already
 * translate them into the params bundle. What remains is genuinely host policy — WHERE the world comes
 * from, WHAT the meshes become, and WHICH roads may have their snapshot written.
 *
 * SCOPE, stated so it is not discovered by surprise: this is for roads CREATED AT RUNTIME. Rebuilding an
 * editor-authored road in a packaged game is not supported and is refused at the commit gate — see
 * AMetaRoad::bRuntimeAuthored.
 */
UCLASS(BlueprintType)
class METAROADMESHBUILD_API UMetaRoadRuntimeBuildHost : public UObject, public IRoadMeshBuildHost
{
	GENERATED_BODY()

public:
	/** Spawn an AMetaRoad already declared runtime-authored — the supported way to create a road in a
	 *  running game, so the commit gate below lets its snapshot through. Fill its splines
	 *  (URoadSplineComponent + FRoadLayout, or URoadProfile::AssignToRoadSpline) and then call BuildRoad. */
	UFUNCTION(BlueprintCallable, Category = "MetaRoad|Runtime", meta = (WorldContext = "WorldContextObject"))
	static AMetaRoad* SpawnRuntimeRoad(UObject* WorldContextObject, const FTransform& Transform);

	/** Build one road SYNCHRONOUSLY and materialize its layers per MeshOutput onto TargetActor (the road
	 *  itself when null). Commits the snapshot if the road allows it. Returns false when the road is null or
	 *  worldless, or when a layer FAILED to write — not when a layer had nothing to write, which is ordinary.
	 *
	 *  Synchronous by design: a caller that spawned a road and wants to drive on it needs the surface NOW,
	 *  and the async path exists to keep an editor viewport responsive. Cost scales with the road, so build
	 *  a network in pieces rather than in one call if a frame budget matters. */
	UFUNCTION(BlueprintCallable, Category = "MetaRoad|Runtime")
	bool BuildRoad(AMetaRoad* Road, AActor* TargetActor = nullptr);

	/** What each finished layer becomes. See ERoadRuntimeMeshOutput. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MetaRoad|Runtime")
	ERoadRuntimeMeshOutput MeshOutput = ERoadRuntimeMeshOutput::DynamicMeshComponent;

	/** Refuse to commit a snapshot onto a road that is not AMetaRoad::bRuntimeAuthored — the producer
	 *  precedence rule. Clearing it is a deliberate act with a real cost: an editor-authored road's stored
	 *  surface gets replaced by what a runtime build can reconstruct, which is less than the editor built. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MetaRoad|Runtime")
	bool bRequireRuntimeAuthored = true;

	/** FULL CONTROL, the bottom rung of the ladder: called instead of MeshOutput for every finished layer
	 *  piece, with the unpacked FRoadLayerMeshResult (mesh already in TargetActor space, materials
	 *  resolved). Consume the mesh, or forward to one of the MetaRoad::CreateLayer* writers. Native only —
	 *  an FDynamicMesh3 is not a Blueprint type. */
	TFunction<bool(MetaRoad::FRoadLayerMeshResult&&, AActor* /*TargetActor*/)> LayerMeshWriter;

	//~ IRoadMeshBuildHost
	virtual UWorld* GetTargetWorld() const override { return World.Get(); }
	virtual void NotifyMeshUpdated() override {}
	virtual UMaterialInterface* GetWorkingMaterial() override { return nullptr; }
	virtual bool WriteLayerMesh(MetaRoad::FRoadLayerMeshResult&& Result, AActor* TargetActor) override;
	virtual bool CanCommitSnapshotForActor(AMetaRoad* Actor) const override;

private:
	TWeakObjectPtr<UWorld> World;
};
