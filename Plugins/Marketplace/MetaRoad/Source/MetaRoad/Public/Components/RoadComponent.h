/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "RoadComponent.generated.h"

UINTERFACE(MinimalAPI, Blueprintable)
class URoadComponent : public UInterface
{
	GENERATED_BODY()
};

/**
 * IRoadComponent
 *
 * A component that participates in procedural road-mesh generation on its owning AMetaRoad. It is the common
 * contract of every generation participant — the road splines themselves (URoadSplineComponent) and the
 * surface/line features on top of them (IRoadFeatureInterface, which derives from this).
 *
 * Implementers are gathered by IRoadMeshBuildHost::SetSplineActors via
 * Actor->GetComponentsByInterface(URoadComponent::StaticClass()) and partitioned into one
 * FRoadComputePipeline per distinct SubGroup, so a single query covers every participant — a new component
 * type only has to implement this interface to enter the pipeline.
 *
 * The interface carries no data: a UPROPERTY cannot live on an I-class (it would neither serialize nor show
 * in Details), so each component owns its own SubGroup property and overrides the getter.
 *
 * CONVENTION: that property must be named exactly `SubGroup` and sit in category `Road`. The shared
 * Details editor (FRoadComponentDetails — an editable field plus a dropdown of the names already used on
 * the actor) auto-registers on every implementation and resolves the property BY NAME, so a differently
 * named one silently gets no editor. Declare it as:
 *
 *     UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Road)
 *     FName SubGroup;
 *     virtual FName GetSubGroup() const override { return SubGroup; }
 */
class METAROAD_API IRoadComponent
{
	GENERATED_BODY()

public:

	/** Triangulation sub-group within the owning actor. Components sharing a SubGroup triangulate together,
	 *  independently of the other sub-groups; all sub-groups still share one _Gen output actor.
	 *
	 *  NAME_None is the DEFAULT sub-group — an ordinary group name, not a wildcard: a component left at None
	 *  on an actor that also has named sub-groups belongs to the None group only, and does NOT contribute to
	 *  the named ones. */
	virtual FName GetSubGroup() const { return NAME_None; }
};
