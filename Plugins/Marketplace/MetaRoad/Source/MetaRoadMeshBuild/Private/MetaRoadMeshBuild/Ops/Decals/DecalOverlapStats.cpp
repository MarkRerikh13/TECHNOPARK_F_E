/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "DecalOverlapStats.h"

namespace MetaRoad
{

int32 FDecalOverlapStats::ClaimsOverCap(int32 Cap) const
{
	int32 Dropped = 0;
	for (int32 Index = FMath::Max(Cap, 0); Index < Buckets.Num(); ++Index)
	{
		const int32 Cover = Index + 1;
		Dropped += (Cover - Cap) * Buckets[Index];
	}
	return Dropped;
}

int32 FDecalOverlapStats::TrianglesOverCap(int32 Cap) const
{
	int32 Over = 0;
	for (int32 Index = FMath::Max(0, Cap); Index < Buckets.Num(); ++Index)
	{
		Over += Buckets[Index]; // Buckets[Index] holds the triangles covered Index + 1 times
	}
	return Over;
}

FDecalOverlapStats MeasureDecalOverlap(TConstArrayView<uint8> TriCoverCount)
{
	FDecalOverlapStats Stats;

	// Two passes rather than growing the bucket array as covers arrive: the first one fixes WorstCover, so the
	// second allocates exactly once and Buckets.Num() is the worst cover by construction rather than by luck.
	for (const uint8 Cover : TriCoverCount)
	{
		Stats.WorstCover = FMath::Max(Stats.WorstCover, static_cast<int32>(Cover));
	}

	Stats.Buckets.Init(0, Stats.WorstCover);

	for (int32 TID = 0; TID < TriCoverCount.Num(); ++TID)
	{
		const int32 Cover = TriCoverCount[TID];
		if (Cover <= 0)
		{
			continue; // no decal here: not a triangle this layer emits, so it is not in the denominator either
		}
		++Stats.Triangles;
		Stats.Claims += Cover;
		++Stats.Buckets[Cover - 1];

		if (Cover == Stats.WorstCover && Stats.WorstTID == INDEX_NONE)
		{
			Stats.WorstTID = TID; // first, i.e. lowest -- the same triangle on every build of the same road
		}
	}

	return Stats;
}

FString DescribeDecalOverlap(const FDecalOverlapStats& Stats, const FVector& WorstAt)
{
	if (Stats.Triangles == 0)
	{
		// Said out loud rather than skipped. "This road emits no decals" and "the measurement did not run" are
		// the same silence otherwise, and they call for opposite next steps.
		return TEXT("MetaRoad build: decal overlap -- no decal triangles in this scope");
	}

	FString Histogram;
	for (int32 Index = 0; Index < Stats.Buckets.Num(); ++Index)
	{
		Histogram += FString::Printf(TEXT("%s%d x%d"), (Index > 0 ? TEXT(", ") : TEXT("")),
			Stats.Buckets[Index], Index + 1);
	}

	// The saving, spelled out for caps 2 and 3. A cap of 1 has its own rules -- tails, whole width -- and drops
	// far more than the histogram alone would say, so its number here would only mislead; the cut's own report
	// prints what a cap of 1 actually did.
	auto Cap = [&Stats](int32 N)
	{
		const int32 Dropped = Stats.ClaimsOverCap(N);
		return FString::Printf(TEXT("cap %d would drop %d claim(s) (%.1f%%)"), N, Dropped,
			Stats.Claims > 0 ? 100.0 * Dropped / Stats.Claims : 0.0);
	};

	return FString::Printf(
		TEXT("MetaRoad build: decal overlap -- %d triangle(s) carry %d decal claim(s): %s; worst %d at %.0f %.0f %.0f; %s, %s"),
		Stats.Triangles, Stats.Claims, *Histogram,
		Stats.WorstCover, WorstAt.X, WorstAt.Y, WorstAt.Z,
		*Cap(2), *Cap(3));
}

} // namespace MetaRoad
