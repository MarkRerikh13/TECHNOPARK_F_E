/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributeZone.h"
#include "Components/RoadSplineComponent.h"

#define LOCTEXT_NAMESPACE "RoadLaneAttributeZone"

namespace
{
	/** Two keys closer than this along S collapse into one (the later wins). Mirrors
	 *  GeomUtils::DefSnapDistance, which is what the boundary polylines are normalized with -- a pair of
	 *  keys the polyline cannot resolve must not produce a span the polyline cannot bound either. */
	constexpr double ZoneKeySnapDistance = 0.1; // cm

	using FZoneSample = TPair<double, const FRoadLaneAttributeValueZone*>;

	/**
	 * (absolute S, override) for every RoadZone key of the lane that lands inside [LaneS0, LaneS1), sorted
	 * and collapsed. THE single source of the boundary positions -- both the spans and the vertices that
	 * bound them come from here, so they cannot drift apart.
	 */
	void CollectZoneSamples(const FRoadLane& Lane, double LaneS0, double LaneS1, TArray<FZoneSample>& Out)
	{
		Out.Reset();

		// No base zone -> nothing to override onto. Bailing here keeps every consumer on its existing
		// whole-lane path, which already tolerates an invalid zone.
		if (!Lane.RoadZone.IsValid() || LaneS1 - LaneS0 <= ZoneKeySnapDistance)
		{
			return;
		}

		// Collected across attributes rather than from one: the descriptor CLASS is the map key, so a project
		// may legitimately carry several RoadZone descriptors (e.g. a Blueprint subclass next to the native
		// one). Merged into a single ordered stripe where a later key simply wins.
		for (const auto& [Descriptor, Attribute] : Lane.Attributes)
		{
			if (!Attribute.IsChildOf<FRoadLaneAttributeValueZone>())
			{
				continue;
			}

			for (const FRoadLaneAttributeKey& Key : Attribute.Keys)
			{
				const auto* Value = Key.GetValuePtr<FRoadLaneAttributeValueZone>();
				if (!Value)
				{
					continue;
				}

				// Keys are lane-relative; one at or before the lane start clamps to it, one past the end is dropped.
				const double AbsS = FMath::Max(LaneS0, LaneS0 + Key.SOffset);
				if (AbsS >= LaneS1 - ZoneKeySnapDistance)
				{
					continue;
				}

				Out.Emplace(AbsS, Value);
			}
		}

		if (Out.IsEmpty())
		{
			return;
		}

		Out.StableSort([](const FZoneSample& A, const FZoneSample& B) { return A.Key < B.Key; });

		// Collapse keys the boundary polyline could not tell apart anyway; the later one wins.
		int32 Kept = 0;
		for (int32 i = 1; i < Out.Num(); ++i)
		{
			if (Out[i].Key - Out[Kept].Key < ZoneKeySnapDistance)
			{
				Out[Kept] = Out[i];
			}
			else
			{
				Out[++Kept] = Out[i];
			}
		}
		Out.SetNum(Kept + 1);
	}
}


void MetaRoad::ApplyRoadZoneOverride(TInstancedStruct<FRoadZone>& Dst, const FRoadZone& Override)
{
	FRoadZone* Zone = Dst.GetMutablePtr<FRoadZone>();
	if (!Zone)
	{
		return;
	}

	// An unset ZoneType means "keep the lane's own type": the name is the only field with no explicit
	// override toggle of its own. Tested on the NAME (not FRoadZoneType::IsValid) so that a type which is
	// merely missing from Project Settings still reads as "set" and keeps behaving like every other
	// unregistered type -- an empty material slot -- instead of silently falling back to the lane.
	if (!Override.ZoneType.GetName().IsNone())
	{
		Zone->ZoneType = Override.ZoneType;
	}

	Zone->bOverrideMaterial  = Override.bOverrideMaterial;
	Zone->bOverrideDecal     = Override.bOverrideDecal;
	Zone->bOverridePriority  = Override.bOverridePriority;
	Zone->bOverrideUVDensity = Override.bOverrideUVDensity;

	Zone->OverrideMaterial  = Override.OverrideMaterial;
	Zone->OverrideDecal     = Override.OverrideDecal;
	Zone->OverridePriority  = Override.OverridePriority;
	Zone->OverrideUVDensity = Override.OverrideUVDensity;

	// THE CURB BLOCK IS DELIBERATELY NOT COPIED, even though it now lives on the base struct too. This function
	// is "ZoneType + the four override pairs", not "everything FRoadZone declares" -- and the curb is the reason
	// the distinction had to be spelled out rather than left implied by the class boundary.
	//
	// The curb sweep runs per POLYGON (FCurbsOp walks Data.Polygons and reads one profile + one set of flags per
	// lane), while this attribute resolves per S-SPAN. There is nothing for a mid-lane profile change to build:
	// it would either be ignored or silently apply to the whole lane depending on which span happened to be
	// evaluated. Making it real means splitting the curb line at every span boundary, which is a geometry change,
	// not a field copy. See MetaRoad.Attribute.ZoneOverrideKeepsSubtype.
}


void MetaRoad::BuildRoadLaneZoneSpans(const FRoadLane& Lane, double LaneS0, double LaneS1, TArray<FRoadLaneZoneSpan>& Out)
{
	Out.Reset();

	TArray<FZoneSample> Samples;
	CollectZoneSamples(Lane, LaneS0, LaneS1, Samples);

	Out.Reserve(Samples.Num());

	for (const auto& [AbsS, Value] : Samples)
	{
		FRoadLaneZoneSpan& Span = Out.AddDefaulted_GetRef();
		Span.S0 = AbsS;
		Span.Zone = Lane.RoadZone;              // keeps the concrete subtype and its own fields
		ApplyRoadZoneOverride(Span.Zone, Value->RoadZone);
	}

	// Spans are contiguous: each runs up to the next key, the last one up to the lane end.
	for (int32 i = 0; i < Out.Num(); ++i)
	{
		Out[i].S1 = (i + 1 < Out.Num()) ? Out[i + 1].S0 : LaneS1;
	}
}


void MetaRoad::GetRoadLaneZoneBoundaryOffsets(const FRoadLane& Lane, double LaneS0, double LaneS1, TArray<double>& Out)
{
	Out.Reset();

	TArray<FZoneSample> Samples;
	CollectZoneSamples(Lane, LaneS0, LaneS1, Samples);

	Out.Reserve(Samples.Num());
	for (const FZoneSample& Sample : Samples)
	{
		Out.Add(Sample.Key);
	}
}


int32 MetaRoad::FindRoadLaneZoneSpan(const TArray<FRoadLaneZoneSpan>& Spans, double SOffset)
{
	int32 Lo = 0;
	int32 Hi = Spans.Num() - 1;
	int32 Found = INDEX_NONE;

	while (Lo <= Hi)
	{
		const int32 Mid = (Lo + Hi) / 2;
		if (Spans[Mid].S0 <= SOffset)
		{
			Found = Mid;
			Lo = Mid + 1;
		}
		else
		{
			Hi = Mid - 1;
		}
	}

	if (Found == INDEX_NONE)
	{
		return INDEX_NONE;
	}

	// The last span owns its own end so that a vertex sitting exactly on the lane end still resolves.
	return (SOffset < Spans[Found].S1 || Found == Spans.Num() - 1) ? Found : INDEX_NONE;
}


#if WITH_EDITOR

bool URoadLaneAttributeZoneDescriptor::CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const
{
	// The centre line has no lane zone to override (and no surface polygon of its own).
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return false;
	}

	return Super::CanBeAddedTo(Spline, SectionIndex, LaneIndex);
}

#endif

#undef LOCTEXT_NAMESPACE
