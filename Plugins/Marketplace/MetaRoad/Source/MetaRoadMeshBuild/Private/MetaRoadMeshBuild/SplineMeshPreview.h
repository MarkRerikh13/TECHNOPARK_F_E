/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "PreviewMesh.h"
#include "MetaRoadMeshBuild/SplineMeshSegments.h"
#include "SplineMeshPreview.generated.h"

UCLASS(Transient)
class METAROADMESHBUILD_API USplineMeshPreview : public UObject
{
	GENERATED_BODY()

public:
	USplineMeshPreview();
	virtual ~USplineMeshPreview();

	/**
	 * Create preview mesh in the World with the given transform
	 */
	void CreateInWorld(UWorld* World, const FTransform& WithTransform);

	/**
	 * Remove and destroy preview mesh
	 */
	void Disconnect();

	AActor* GetActor() const { return TemporaryParentActor.Get(); }

	FTransform GetTransform() const;
	void SetTransform(const FTransform& UseTransform);

	//bool IsVisible() const;
	void SetVisible(bool bVisible);

	void ClearPreview();
	void UpdatePreview(TUniquePtr<MetaRoad::FSplineMeshSegments>&& MeshSegments);

	const MetaRoad::FSplineMeshSegments* GetMeshSegments() const { return MeshSegments.Get(); }

	TUniquePtr<MetaRoad::FSplineMeshSegments> ExtractMeshSegments() { return MoveTemp(MeshSegments); }

protected:
	TUniquePtr<MetaRoad::FSplineMeshSegments> MeshSegments;

	/** The temporary actor we create internally to own the preview mesh component.
	 *
	 *  A UPROPERTY, unlike the engine's UPreviewMesh, and that is what keeps Ctrl+Z from crashing the editor:
	 *  spawning inside an open transaction makes UWorld::SpawnActor call ModifyLevel(), so an undo restores
	 *  ULevel::Actors WITHOUT this actor in it. The level list is its only other reference, so a raw pointer
	 *  is left dangling at the next GC while still reading non-null — and Disconnect() then unregisters a
	 *  freed component. A tracked reference keeps the actor alive until we destroy it ourselves (and is
	 *  nulled by GC if anything else ever marks it garbage). */
	UPROPERTY()
	TObjectPtr<APreviewMeshActor> TemporaryParentActor = nullptr;

	// This function is called internally on some changes, to let the path tracer know that this mesha/actor
	// has been modified in a way that will require invalidating the current path tracing result
	void NotifyWorldPathTracedOutputInvalidated();

	void UpdatePreview();
};


