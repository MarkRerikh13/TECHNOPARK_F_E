/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "SceneView.h"
#include "MetaRoadEditorSettings.h"
#include "Utils/ViewMatricesCompat.h"

// ---------------------------------------------------------------------------------------------------------
// Distance / screen-size LOD for the schematic scene proxies.
//
// The schematic render is dominated by PDI->DrawLine at SDPG_Foreground -- one call per polyline segment, every
// frame, for every view. Nothing gated that on distance, so a level-wide road network paid full price however
// far the camera was.
//
// Engine distance culling (CachedMaxDrawDistance) was rejected: EngineShowFlags.DistanceCulledPrimitives is ON
// in editor viewports and disables it for everything except IsDetailMesh() proxies, it is scaled by
// r.ViewDistanceScale and FOV behind our back, and it is meaningless in orthographic views -- zooming an ortho
// viewport changes OrthoWidth, not the camera position, so View.CullingOrigin never moves. We test by hand
// instead, from GetViewRelevance (which short-circuits GetDynamicMeshElements entirely) and, for the softer
// levels, per-view inside GetDynamicMeshElements.
// ---------------------------------------------------------------------------------------------------------

namespace MetaRoad::ViewLOD
{
	enum class ELevel : uint8
	{
		/** Everything draws: fill, boundary lines, handles. */
		Full,
		/** Fill only -- the per-segment DrawLine loops are skipped. */
		Simplified,
		/** Nothing draws. The primitive also stops producing hit proxies, so it is not clickable. */
		Culled,
	};

	struct FMetrics
	{
		/** Distance to the nearest point of the bounds sphere [cm]. Always 0 in ortho, where it means nothing. */
		double DistanceToBounds = 0.0;
		/** World centimetres per screen pixel at the bounds origin. Meaningful in BOTH projections. */
		double WorldPerPixel = 0.0;
		bool bIsOrtho = false;
	};

	/** One formula for both projections. The trick is ProjMatrix.M[2][3]: 1 for perspective, 0 for orthographic
	 *  -- the same factor the engine's ComputeBoundsScreenRadiusSquared uses (SceneManagement.cpp). It collapses
	 *  the distance term away in ortho, leaving 2 * HalfOrthoWidth / ViewportWidth, which is exactly "how much
	 *  world one pixel covers" there. No bIsOrthographic branch, and the result is resolution-aware. */
	inline FMetrics ComputeMetrics(const FSceneView* View, const FBoxSphereBounds& Bounds)
	{
		FMetrics Metrics;
		if (!View)
		{
			return Metrics;
		}

		const FMatrix& Proj = MetaRoad::ViewCompat::GetViewToClip(View->ViewMatrices);
		Metrics.bIsOrtho = !View->ViewMatrices.IsPerspectiveProjection();

		const double CentreDist = FVector::Dist(Bounds.Origin, View->ViewMatrices.GetViewOrigin());
		// Measure to the EDGE of the bounds sphere, not its centre: a 2 km road whose centre is far away can still
		// have its near end right under the camera, and culling it would be very visible.
		const double EdgeDist = FMath::Max(0.0, CentreDist - Bounds.SphereRadius);

		const double Scale = FMath::Max(1.0, CentreDist * Proj.M[2][3]);
		// UnscaledViewRect (not UnconstrainedViewRect) so DPI / screen-percentage do not shift the thresholds.
		const double PixelsAcross = FMath::Max(1, View->UnscaledViewRect.Width());

		// Perspective: ~1/tan(HalfFOV), order 1. Orthographic: literally 1/OrthoHalfWidth (see
		// FReversedZOrthoMatrix and FEditorViewportClient's OrthoWidth = Zoom * ViewportSize.X/2), so it is
		// legitimately 1e-5 or smaller for any ortho view wider than ~200 m.
		//
		// Do NOT floor this at KINDA_SMALL_NUMBER (1e-4) "to be safe": that clamp froze WorldPerPixel at ~10 cm/px
		// as soon as an ortho view zoomed past ~10 cm/px, just under the simplify threshold, so the whole system
		// did nothing at all in ortho while working fine in perspective. Only guard the genuinely degenerate case.
		const double XScale = Proj.M[0][0];
		if (!(XScale > 0.0))
		{
			return Metrics; // degenerate projection -- leave WorldPerPixel at 0 so nothing is culled
		}

		Metrics.DistanceToBounds = Metrics.bIsOrtho ? 0.0 : EdgeDist;
		// In ortho this reduces to exactly FEditorViewportClient::GetOrthoUnitsPerPixel().
		Metrics.WorldPerPixel = 2.0 * Scale / (PixelsAcross * XScale);
		return Metrics;
	}

	/** The level this view should draw Bounds at.
	 *
	 *  bIsEditableLevelWorld gates the whole system off in preview / thumbnail / PIE worlds: those render through
	 *  small FSceneViews with unusual rects, and there is nothing to gain by risking a blank URoadProfile
	 *  thumbnail to save frame time in a 128x128 render. Pass the proxy's own flag. */
	inline ELevel ComputeLevel(const FSceneView* View, const FBoxSphereBounds& Bounds, bool bIsEditableLevelWorld)
	{
		if (!View || !bIsEditableLevelWorld)
		{
			return ELevel::Full;
		}

		const UMetaRoadEditorSettings* Settings = GetDefault<UMetaRoadEditorSettings>();
		if (!Settings || !Settings->bEnableViewLOD)
		{
			return ELevel::Full;
		}

		const FMetrics Metrics = ComputeMetrics(View, Bounds);

		// ONE metric per projection, deliberately not both.
		//
		// In perspective WorldPerPixel is 2*Dist/(Pixels*M[0][0]) -- a restatement of the distance, not independent
		// information. Testing both with OR meant the stricter one silently won, so raising VisualizationSimplify-
		// Distance appeared to do nothing while lowering it worked: the cm/px test was already firing first.
		// Distance is the knob users think in for perspective; cm/px is the only thing that means anything in ortho,
		// where zooming changes OrthoWidth and never moves the camera. Same split as RoadUtils::CaptureConnections.
		const double CullThreshold = Metrics.bIsOrtho
			? Settings->VisualizationCullWorldPerPixel : Settings->VisualizationCullDistance;
		const double SimplifyThreshold = Metrics.bIsOrtho
			? Settings->VisualizationSimplifyWorldPerPixel : Settings->VisualizationSimplifyDistance;
		const double Measured = Metrics.bIsOrtho ? Metrics.WorldPerPixel : Metrics.DistanceToBounds;

		if (Measured > CullThreshold)
		{
			return ELevel::Culled;
		}
		if (Measured > SimplifyThreshold)
		{
			return ELevel::Simplified;
		}

		return ELevel::Full;
	}

	/** Convenience for GetViewRelevance, which only ever asks "is this culled". */
	inline bool IsCulled(const FSceneView* View, const FBoxSphereBounds& Bounds, bool bIsEditableLevelWorld)
	{
		return ComputeLevel(View, Bounds, bIsEditableLevelWorld) == ELevel::Culled;
	}
}
