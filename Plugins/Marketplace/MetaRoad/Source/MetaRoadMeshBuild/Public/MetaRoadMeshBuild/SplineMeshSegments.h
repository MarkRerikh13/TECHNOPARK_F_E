/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "Components/SplineMeshComponent.h"

class URoadLaneAttributeDescriptor;
class URoadLaneAttributeGenerateDescriptor;

namespace MetaRoad
{
	/**
	 * Groups several FSplineMeshSegments::BuildComponents() calls that target the SAME actor into ONE
	 * generation pass: URoadLaneAttributeGenerateDescriptor::BeginGenerateAsset() fires once per
	 * (descriptor, TargetActor) on first use, and EndGenerateAsset() once when the scope closes.
	 * Without an open scope every BuildComponents() emits its own Begin/End pair.
	 *
	 * Needed because all SubGroup pipelines of one AMetaRoad write into a single _Gen actor
	 * (UMetaRoadBakeHost::GenerateOutputs), so a descriptor would otherwise be told to prepare the same
	 * actor N times and create N copies of whatever BeginGenerateAsset() makes. The Preview path needs no
	 * scope — there each pipeline owns its own preview actor.
	 *
	 * Game thread only (BuildComponents already is); scopes must not nest. State is file-static, mirroring
	 * AssetUtils::Begin/EndAssetGenerationBatch which the same bake uses for asset-folder batching.
	 */
	struct METAROADMESHBUILD_API FGeneratedAssetPassScope
	{
		FGeneratedAssetPassScope(AActor* InTargetActor, bool bInIsPreview);
		~FGeneratedAssetPassScope();

		FGeneratedAssetPassScope(const FGeneratedAssetPassScope&) = delete;
		FGeneratedAssetPassScope& operator=(const FGeneratedAssetPassScope&) = delete;

	private:
		/** False when the ctor refused to open (nested scope / null actor) — the dtor then does nothing. */
		bool bOwnsPass = false;
	};

	struct METAROADMESHBUILD_API FSplineMeshSegments
	{
		FSplineMeshSegments() = default;
		FSplineMeshSegments(const FSplineMeshSegments& Other) = default;
		FSplineMeshSegments(FSplineMeshSegments&& Other) = default;
		
		const FSplineMeshSegments& operator=(const FSplineMeshSegments& Other)
		{
			Segments = Other.Segments;
			return *this;
		}

		const FSplineMeshSegments& operator=(FSplineMeshSegments&& Other)
		{
			Segments = MoveTemp(Other.Segments);
			return *this;
		}
		
		void ApplyTransform(const FTransform& Transform);
		void ApplyTransformInverse(const FTransform& Transform);
		void BuildComponents(AActor* TargetActor, bool bIsPreview) const;
		
		struct FSegment
		{
			bool bAlignWorldUpVector;
			FSplineMeshParams SplineMeshParams;
			const URoadLaneAttributeGenerateDescriptor* Profile;
			float StartLeftWidth  = 0.f;
			float StartRightWidth = 0.f;
			float EndLeftWidth    = 0.f;
			float EndRightWidth   = 0.f;

			/** True for the FIRST / LAST segment of the continuous run this segment belongs to, and ONLY when a
			 *  cap window was actually reserved for that end (see FSplineMeshSegmentParams::Start/EndCapLength).
			 *  They mean "a cap belongs here", not merely "this is the first piece" — a descriptor with no cap
			 *  mesh never sees either of them set. Both true only for a run that came out one segment long. */
			bool bIsRunStart = false;
			bool bIsRunEnd   = false;
		};
		
		TArray<FSegment> Segments;
	};
}