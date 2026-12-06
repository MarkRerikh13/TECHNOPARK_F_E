/*
* Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
* Email: ivzhuk7@gmail.com
*/

#include "MetaRoadActor.h"
#include "Components/RoadSplineComponent.h"
#include "MetaRoadTypes.h" // MetaRoad::MarkRoadDirty
#include "MetaRoadCustomVersion.h"
#include "MetaRoadModule.h" // LogMetaRoad — the cook-time staleness warning

#if WITH_EDITOR
#include "ScopedTransaction.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(MetaRoadActor)

#define LOCTEXT_NAMESPACE "MetaRoadActor"

//////////////////////////////////////////////////////////////////////////
// AMetaRoad

AMetaRoad::AMetaRoad(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

#if WITH_EDITORONLY_DATA
	// A brand-new actor has written nothing into any edit layer, so its EMPTY imprint is already accurate.
	// Leaving it "unknown" would make the first edit of every new road rebuild the whole layer. The
	// struct's own default stays false, so a package saved before imprints existed — which carries no
	// value to deserialize — still lands on "unknown" and is caught by the PostLoad guard.
	LandscapeImprint.bValid = true;
#endif
}

void AMetaRoad::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

#if WITH_EDITORONLY_DATA
	// A copy has written nothing yet, but it inherited the original's imprint — which would make it claim
	// a region it never touched, so an edit of the copy would clear the ORIGINAL's terrain.
	LandscapeImprint.SourceBounds.Reset();
	LandscapeImprint.Landscape.Reset();
	LandscapeImprint.bValid = true;
#endif
}

void AMetaRoad::Serialize(FArchive& Ar)
{
	// Stamp the plugin version so PostLoad can tell "saved before the imprint existed" from "saved with an
	// empty imprint" — an unstamped package is indistinguishable from a very old one, which would defeat
	// the next migration that needs the guard.
	Ar.UsingCustomVersion(FMetaRoadCustomVersion::GUID);

#if WITH_EDITOR
	if (Ar.IsSaving() && Ar.IsCooking())
	{
		// THE COOK IS THE LAST PLACE THIS CAN BE SAID. The snapshot ships (PCG and the projector read it at
		// runtime) but nothing in a packaged game can rebuild THIS road — a runtime build reconstructs only
		// what a game has (UMetaRoadRuntimeBuildHost refuses an editor-authored road for that reason), so a
		// stale snapshot goes out stale and stays wrong for the life of the build — silently, because every
		// consumer's residency test passes on it.
		if (RoadSnapshot.IsOutOfDate() && SnapshotCookMode != ERoadSnapshotCookMode::None)
		{
			UE_LOG(LogMetaRoad, Warning,
				TEXT("Cooking '%s' with an out-of-date road snapshot. It cannot be rebuilt in a packaged build, ")
				TEXT("so runtime consumers will read stale road data. Rebuild the road before cooking, or set ")
				TEXT("its Snapshot Cook Mode to None."),
				*GetActorNameOrLabel());
		}

		// THE OTHER HALF, and the one the gate above deliberately skips: None is the setting that ships
		// NOTHING, so a road that declares a runtime consumer and is cooked with None is a contradiction the
		// package cannot express. The two properties sit in the same Details category and read as unrelated,
		// nothing else ever compares them, and the failure surfaces only in the packaged build — as a node
		// reporting an empty road, i.e. pointing at the graph rather than at the setting. Like the warning
		// above, the cook is the last place this can be said.
		if (SnapshotCookMode == ERoadSnapshotCookMode::None && (bUseWithPCG || bUseWithZoneGraph))
		{
			UE_LOG(LogMetaRoad, Warning,
				TEXT("Cooking '%s' with Snapshot Cook Mode = None while it declares a runtime consumer ")
				TEXT("(%s%s%s). No road data will ship, and PCG nodes reading this road will produce nothing ")
				TEXT("in the packaged build. Set Snapshot Cook Mode to Full, or switch the consumer off."),
				*GetActorNameOrLabel(),
				bUseWithPCG ? TEXT("Use With PCG") : TEXT(""),
				(bUseWithPCG && bUseWithZoneGraph) ? TEXT(" + ") : TEXT(""),
				bUseWithZoneGraph ? TEXT("Use With ZoneGraph") : TEXT(""));
		}

		// Strip on a COPY: the archive gets the reduced snapshot, the live actor keeps everything. Doing it
		// in place would quietly empty the editor's own data the first time anyone cooked.
		if (SnapshotCookMode != ERoadSnapshotCookMode::Full)
		{
			FRoadSnapshot Preserved = RoadSnapshot;
			RoadSnapshot.StripForCook(SnapshotCookMode);
			Super::Serialize(Ar);
			RoadSnapshot = MoveTemp(Preserved);
			return;
		}
	}

	// TRANSIENT SURFACE — an EDITOR save, not a cook. Same copy-and-restore shape and for the same reason:
	// the file loses the mesh, the session keeps it, so switching this on does not blank the road you are
	// currently working on.
	//
	// Deliberately NOT applied when cooking: a cook can only ship what is loaded, so a mesh withheld here
	// would be withheld from the package too, and "transient in the editor, persistent in the build" is not
	// a thing this can express.
	// GetEffectiveSurfaceStorage(), not the raw property: a road that fits a landscape from its generated mesh
	// keeps its surface whatever the setting says, or the fit is lost on load and the landscape subsystem
	// erases the terrain this actor had already flattened. See the accessor for why excluding only the fit
	// from the strip cannot work.
	if (Ar.IsSaving() && !Ar.IsCooking() && !Ar.IsTransacting()
		&& GetEffectiveSurfaceStorage() == ERoadSurfaceStorage::TransientRebuildOnDemand)
	{
		FRoadSnapshot Preserved = RoadSnapshot;
		RoadSnapshot.StripSurface(ERoadSurfaceResidency::NotLoaded);
		Super::Serialize(Ar);
		RoadSnapshot = MoveTemp(Preserved);
		return;
	}
#endif

	Super::Serialize(Ar);
}

void AMetaRoad::PostLoad()
{
	Super::PostLoad();

#if WITH_EDITORONLY_DATA
	if (GetLinkerCustomVersion(FMetaRoadCustomVersion::GUID) < FMetaRoadCustomVersion::LandscapeImprint)
	{
		// No record of where this actor's imprint is: the next update of its landscape must rebuild the
		// whole layer once, which stamps a valid imprint on every actor and makes it partial from then on.
		LandscapeImprint.bValid = false;
		LandscapeImprint.SourceBounds.Reset();
	}

	if (GetLinkerCustomVersion(FMetaRoadCustomVersion::GUID) < FMetaRoadCustomVersion::SnapshotLocalPositions
		&& RoadSnapshot.HasData())
	{
		// Snapshot positions are now scope-local FVector3f relative to FRoadSnapshotScope::Origin. The old
		// FVector values CONVERT (SerializeFromMismatchedTag), and Origin — a new property — loads as zero,
		// so the data is structurally intact and read as absolute world floats. Intact but IMPRECISE:
		// float32 resolves about a centimetre at World Partition distances, which shows on a kerb.
		//
		// So this is a re-stale, not a conversion: the road is marked out of date and the user rebuilds it
		// once, which re-anchors every scope. EDITOR ONLY by construction (WITH_EDITORONLY_DATA) — staling a
		// cooked snapshot would be strictly worse than imprecision, since a packaged game has no pipeline to
		// rebuild with and every consumer would simply refuse the data forever.
		RoadSnapshot.bStale = true;
	}

	if (GetLinkerCustomVersion(FMetaRoadCustomVersion::GUID) < FMetaRoadCustomVersion::SnapshotIndexedContours)
	{
		// Contours and lane borders are index chains into the base mesh now. An older snapshot stored
		// POSITIONS in those arrays, so this is not an imprecise read like SnapshotLocalPositions was — the
		// types differ and nothing converts, and the arrays arrive EMPTY.
		//
		// Staling is not enough on its own, which cost a crash to learn: ZoneGraph, the landscape fit and PCG
		// all read a stale snapshot on purpose, so they met a boundary that existed and had no points.
		// DROP the un-interpretable channels as well, so every consumer sees a state it already handles.
		if (RoadSnapshot.HasData())
		{
			RoadSnapshot.DropIndexedGeometry();
			RoadSnapshot.bStale = true;
		}

		// AND THE BASE MESH, whose element TYPE changed in the same window: FIntVector triangles became
		// FRoadSnapshotTri16. That is the same class of break as the contours and it hides better, because
		// nothing about it is empty. The tagged-property loader creates the OLD COUNT of default-constructed
		// elements before attempting the conversion, and a refused conversion rolls none of them back
		// (FArrayProperty::ConvertFromType -> EmptyAndAddValues, then CannotConvert) — so the array arrives
		// full of (0,0,0), every parallel length still agrees, and IsPresent() and the length half of
		// IsConsistent() both pass. The landscape fit then flattens a ring of falloff around an interior of
		// zero-area triangles, and the projector reports HasSurface() while resolving nothing.
		//
		// The rule this follows is the one the contour drop above established: if the old bits mean NOTHING in
		// the new type, drop the channel — an empty channel is a state every consumer handles, a
		// half-converted one is not. Residency says why, so the road asks to be rebuilt instead of pretending.
		for (FRoadSnapshotScope& Scope : RoadSnapshot.Scopes)
		{
			if (Scope.BaseMesh.HasAnyGeometry())
			{
				Scope.BaseMesh.Reset();
				Scope.BaseMesh.Residency = ERoadSurfaceResidency::NotLoaded;
				RoadSnapshot.bStale = true;
			}
		}

		// "Lanes and contours, no mesh" cannot be expressed any more: the contours would ship as indices into
		// an array the cook had just emptied. Full is the honest replacement — it is what the author asked
		// for (ship road data) at the only size that still works.
		if (SnapshotCookMode == ERoadSnapshotCookMode::LanesAndContours_DEPRECATED)
		{
			SnapshotCookMode = ERoadSnapshotCookMode::Full;
		}
	}

	// A transient surface was never saved, so a loaded scope that expected one is NotLoaded rather than
	// Absent — "rebuild this road" rather than "declare a consumer". Stated at load, once, so no consumer
	// has to infer it from an empty array.
	if (SurfaceStorage == ERoadSurfaceStorage::TransientRebuildOnDemand)
	{
		for (FRoadSnapshotScope& Scope : RoadSnapshot.Scopes)
		{
			if (!Scope.BaseMesh.IsPresent())
			{
				Scope.BaseMesh.Residency = ERoadSurfaceResidency::NotLoaded;
			}
		}
	}
#endif
}

#if WITH_EDITOR
void AMetaRoad::CenterSplineOrigins()
{
	TArray<URoadSplineComponent*> Splines;
	GetComponents<URoadSplineComponent>(Splines);
	if (Splines.IsEmpty())
	{
		return;
	}

	FBox CombinedBox(EForceInit::ForceInitToZero);
	for (URoadSplineComponent* Spline : Splines)
	{
		CombinedBox += Spline->CalcBounds(Spline->GetComponentTransform()).GetBox();
	}
	const FVector Center = CombinedBox.GetCenter();

	FScopedTransaction Transaction(LOCTEXT("CenterSplineOrigins", "Center Spline Origins"));
	for (URoadSplineComponent* Spline : Splines)
	{
		Spline->Modify();

		const FTransform OldTransform = Spline->GetComponentTransform();
		const FVector OffsetLocal = OldTransform.InverseTransformVector(
			Spline->GetComponentLocation() - Center);

		for (FInterpCurvePoint<FVector>& Point : Spline->SplineCurves.Position.Points)
		{
			Point.OutVal += OffsetLocal;
		}

		Spline->SetWorldLocation(Center, false, nullptr, ETeleportType::TeleportPhysics);
		Spline->UpdateSpline();
		Spline->MarkRenderStateDirty();
	}
	// No MarkRoadDirty() here: UpdateSpline() already invalidates on behalf of each spline.
}

void AMetaRoad::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	MetaRoad::MarkRoadDirty(this);

	// A Landscape-category edit (every field there starts with "Landscape"; the pointer itself is
	// "Landscape") repaints the landscape immediately, in BOTH fit modes. One actor-level request is
	// enough: it names THIS actor, and the incremental update rebuilds its whole region — previous
	// imprint plus current bounds — while the gather re-resolves the (changed) actor defaults per source.
	// That also ERASES the old imprint when sources stop contributing (switching Splines -> GeneratedMesh
	// detaches every component source at once). No per-component fan-out needed.
	if (PropertyChangedEvent.GetPropertyName().ToString().StartsWith(TEXT("Landscape")))
	{
		FMetaRoadDelegates::RequestActorLandscapeUpdateDelegate.ExecuteIfBound(this);
	}
}
#endif

#undef LOCTEXT_NAMESPACE


