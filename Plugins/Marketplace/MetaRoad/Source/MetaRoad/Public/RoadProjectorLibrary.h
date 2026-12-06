/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "RoadProjector.h"

#include "RoadProjectorLibrary.generated.h"

class AMetaRoad;

/**
 * Blueprint handle for MetaRoad::FRoadProjector — "what road is at this point", built once and queried many
 * times.
 *
 * It is a HANDLE rather than a one-shot function on purpose. A `ProjectToRoad(Location)` static would have to
 * index every lane of every road on every call, so the convenient shape would be the slow one and nothing
 * about it would say so. Building the index is the expensive half; making that visible in the API is the only
 * honest way to expose it.
 *
 *     Make Road Projector (Roads) ──> [hold it] ──> Project (Location) ... Project (Location) ...
 *
 * Lives in the RUNTIME module, next to the projector, and does NOT require the PCG plugin: the reverse query
 * is a road-data question, not a PCG one. (It also cannot go in MetaRoadBlueprintLibrary, which is in the
 * editor module and so exists neither in a cooked build nor at runtime.)
 *
 * Rebuild it after the roads are rebuilt — it holds a COPY of the snapshot geometry, which is what makes it
 * safe to query while the editor is doing other things, and equally what makes it go stale.
 */
UCLASS(BlueprintType)
class METAROAD_API UMetaRoadProjector : public UObject
{
	GENERATED_BODY()

public:
	/** Indexes the committed snapshots of the given roads. Roads with no snapshot contribute nothing. */
	UFUNCTION(BlueprintCallable, Category = "MetaRoad|Projection", meta = (DisplayName = "Make Road Projector"))
	static UMetaRoadProjector* MakeRoadProjector(const TArray<AMetaRoad*>& Roads);

	/** Indexes every AMetaRoad in the world. Convenience for a one-off; prefer naming the roads you mean. */
	UFUNCTION(BlueprintCallable, Category = "MetaRoad|Projection", meta = (WorldContext = "WorldContextObject"))
	static UMetaRoadProjector* MakeWorldRoadProjector(const UObject* WorldContextObject);

	/**
	 * Resolves the road under a world location.
	 *
	 * MaxDistance is measured from the lane EDGE, so a wide lane is not favoured over a narrow one by the
	 * cutoff. Check bFound before using the result — an unresolved query returns a zeroed struct, not an error.
	 */
	UFUNCTION(BlueprintCallable, BlueprintPure = false, Category = "MetaRoad|Projection")
	FMetaRoadPointInfo Project(FVector Location, double MaxDistance = 5000.0) const;

	/**
	 * Take the lane from the road's own record of which polygon paved each triangle, rather than from the
	 * nearest lane containing the point.
	 *
	 * The same switch as `Lane From Surface` on the Project To Road node, and off for the same reason: it is a
	 * different answer to a question that already had a defensible one, on about a tenth of a junction's
	 * surface. Set it once on the handle; it applies to every Project afterwards.
	 */
	UFUNCTION(BlueprintCallable, Category = "MetaRoad|Projection")
	void SetLaneFromSurface(bool bEnabled);

	/** How many of the indexed roads had no committed snapshot — report it ONCE, never per query. */
	UFUNCTION(BlueprintPure, Category = "MetaRoad|Projection")
	int32 GetNumRoadsWithoutData() const;

	/**
	 * Contour segments dropped because two scopes share them — i.e. how much of a joint was recognised as
	 * NOT being a road edge. Zero on a network of one scope, and zero when two scopes meet but their caps
	 * were sampled differently, which is the case worth seeing: the joint then still answers as a kerb.
	 */
	UFUNCTION(BlueprintPure, Category = "MetaRoad|Projection")
	int32 GetNumSeamSegmentsDropped() const;

	/** True when no road contributed any lane, so every Project will answer not-found. */
	UFUNCTION(BlueprintPure, Category = "MetaRoad|Projection")
	bool IsEmpty() const;

private:
	MetaRoad::FRoadProjector Projector;
};
