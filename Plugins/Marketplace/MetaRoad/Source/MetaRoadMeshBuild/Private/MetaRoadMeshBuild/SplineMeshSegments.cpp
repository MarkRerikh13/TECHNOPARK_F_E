/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadMeshBuild/SplineMeshSegments.h"
#include "Attributes/RoadLaneAttributeGenerate.h"
#include "MetaRoadModule.h"
#include "GameFramework/Actor.h"
#include "Components/ActorComponent.h"

using namespace MetaRoad;

namespace
{
	// Open generation pass (see MetaRoad::FGeneratedAssetPassScope). Game thread only, never nested, so a
	// plain file-static is enough — same shape as AssetUtils' GInAssetGenerationBatch.
	AActor* GPassActor = nullptr;
	bool GPassIsPreview = false;
	TSet<const URoadLaneAttributeGenerateDescriptor*> GPassBegunProfiles;
}

FGeneratedAssetPassScope::FGeneratedAssetPassScope(AActor* InTargetActor, bool bInIsPreview)
{
	if (!InTargetActor)
	{
		return;
	}
	if (GPassActor)
	{
		// Nested scopes would make it ambiguous which one owns the pending EndGenerateAsset() calls.
		UE_LOG(LogMetaRoad, Warning, TEXT("FGeneratedAssetPassScope: a pass is already open for '%s' — ignoring the nested scope for '%s'."), *GPassActor->GetName(), *InTargetActor->GetName());
		return;
	}

	GPassActor = InTargetActor;
	GPassIsPreview = bInIsPreview;
	GPassBegunProfiles.Reset();
	bOwnsPass = true;
}

FGeneratedAssetPassScope::~FGeneratedAssetPassScope()
{
	if (!bOwnsPass)
	{
		return;
	}

	// Balance every BeginGenerateAsset() that BuildComponents() deferred to this scope. If the target actor
	// died mid-pass there is nothing left to finalize — drop the pending calls rather than pass a stale pointer.
	if (IsValid(GPassActor))
	{
		for (const URoadLaneAttributeGenerateDescriptor* Profile : GPassBegunProfiles)
		{
			Profile->EndGenerateAsset(GPassActor, GPassIsPreview);
		}
	}

	GPassActor = nullptr;
	GPassIsPreview = false;
	GPassBegunProfiles.Reset();
}

void FSplineMeshSegments::ApplyTransform(const FTransform& Transform)
{
	for (auto& Segment : Segments)
	{
		Segment.SplineMeshParams.StartPos = Transform.TransformPosition(Segment.SplineMeshParams.StartPos);
		Segment.SplineMeshParams.EndPos = Transform.TransformPosition(Segment.SplineMeshParams.EndPos);
		Segment.SplineMeshParams.StartTangent = Transform.TransformVector(Segment.SplineMeshParams.StartTangent);
		Segment.SplineMeshParams.EndTangent = Transform.TransformVector(Segment.SplineMeshParams.EndTangent);
	}
}

void FSplineMeshSegments::ApplyTransformInverse(const FTransform& Transform)
{
	for (auto& Segment : Segments)
	{
		Segment.SplineMeshParams.StartPos = Transform.InverseTransformPosition(Segment.SplineMeshParams.StartPos);
		Segment.SplineMeshParams.EndPos = Transform.InverseTransformPosition(Segment.SplineMeshParams.EndPos);
		Segment.SplineMeshParams.StartTangent = Transform.InverseTransformVector(Segment.SplineMeshParams.StartTangent);
		Segment.SplineMeshParams.EndTangent = Transform.InverseTransformVector(Segment.SplineMeshParams.EndTangent);
	}
}

void FSplineMeshSegments::BuildComponents(AActor* TargetActor, bool bIsPreview) const
{
	// Distinct descriptors that actually contribute segments, in order of first appearance.
	// Collected once and reused for both the Begin and the End pass so the two always agree.
	TArray<const URoadLaneAttributeGenerateDescriptor*> UniqueProfiles;
	{
		TSet<const URoadLaneAttributeGenerateDescriptor*> Seen;
		for (auto& Segment : Segments)
		{
			if (Segment.Profile && !Seen.Contains(Segment.Profile))
			{
				Seen.Add(Segment.Profile);
				UniqueProfiles.Add(Segment.Profile);
			}
		}
	}

	// Inside an FGeneratedAssetPassScope opened for THIS actor, Begin/End are owned by the scope: Begin
	// fires only for descriptors it has not announced yet, End is deferred to the scope's destructor.
	// Any other case (no scope, or a scope opened for a different actor) keeps the standalone behaviour.
	const bool bInPass = (GPassActor != nullptr && GPassActor == TargetActor);

	for (auto* Profile : UniqueProfiles)
	{
		if (bInPass)
		{
			bool bAlreadyBegun = false;
			GPassBegunProfiles.Add(Profile, &bAlreadyBegun);
			if (bAlreadyBegun)
			{
				continue;
			}
		}
		Profile->BeginGenerateAsset(TargetActor, bIsPreview);
	}

	for (auto& Segment : Segments)
	{
		FReferenceSplineMeshParams Params(Segment.SplineMeshParams);
		Params.bAlignWorldUpVector = Segment.bAlignWorldUpVector;
		Params.StartLeftWidth      = Segment.StartLeftWidth;
		Params.StartRightWidth     = Segment.StartRightWidth;
		Params.EndLeftWidth        = Segment.EndLeftWidth;
		Params.EndRightWidth       = Segment.EndRightWidth;
		Params.bIsRunStart         = Segment.bIsRunStart;
		Params.bIsRunEnd           = Segment.bIsRunEnd;

		if (Segment.Profile)
		{
			Segment.Profile->GenerateAsset(Params, TargetActor, bIsPreview);
		}
	}

	if (!bInPass)
	{
		for (auto* Profile : UniqueProfiles)
		{
			Profile->EndGenerateAsset(TargetActor, bIsPreview);
		}
	}
}