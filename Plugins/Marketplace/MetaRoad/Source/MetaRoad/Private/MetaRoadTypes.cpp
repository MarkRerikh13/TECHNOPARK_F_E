/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaRoadTypes.h"
#include "MetaRoadModule.h"
#include "MetaRoadActor.h"
#include "Components/RoadSplineComponent.h"
#include "MetaRoadSettings.h"
#include "Assets/RoadCurbProfile.h"
#include "Utils/ObjectUtils.h"         // MetaRoad::GetArchetypeSubobjectFlags
#include "Serialization/ObjectWriter.h"
#include "Serialization/ObjectReader.h"
#include "HAL/IConsoleManager.h"    // meta.road.LogStaleSource
#include "Misc/AssertionMacros.h"     // FDebug::DumpStackTraceToLog
#include "Materials/MaterialInstanceDynamic.h"
#include "MetaRoadSubsystem.h"
#include "UObject/Package.h"
#include "Engine/World.h"
#include "CoreGlobals.h"

FMetaRoadDelegates::FOnRegisterRoadSplineChanged FMetaRoadDelegates::OnRoadSplineRegistredDelegate{};
FMetaRoadDelegates::FOnRegisterRoadSplineChanged FMetaRoadDelegates::OnRoadSplineUnregistredDelegate{};
FMetaRoadDelegates::FOnMetaRoadDirty FMetaRoadDelegates::OnMetaRoadDirtyDelegate{};
FMetaRoadDelegates::FGatherSeamDependents FMetaRoadDelegates::GatherSeamDependentsDelegate{};
FMetaRoadDelegates::FOnRoadSnapshotCommitted FMetaRoadDelegates::OnRoadSnapshotCommittedDelegate{};
FMetaRoadDelegates::FRequestLandscapeUpdate FMetaRoadDelegates::RequestLandscapeUpdateDelegate{};
FMetaRoadDelegates::FRequestActorLandscapeUpdate FMetaRoadDelegates::RequestActorLandscapeUpdateDelegate{};
FMetaRoadDelegates::FCreateRoadSplineSceneProxy FMetaRoadDelegates::CreateRoadSplineSceneProxyDelegate{};
FMetaRoadDelegates::FGetRoadSplineUsedMaterials FMetaRoadDelegates::GetRoadSplineUsedMaterialsDelegate{};
FMetaRoadDelegates::FCreateMarkSplineSceneProxy FMetaRoadDelegates::CreateMarkSplineSceneProxyDelegate{};
FMetaRoadDelegates::FGetMarkSplineUsedMaterials FMetaRoadDelegates::GetMarkSplineUsedMaterialsDelegate{};
FMetaRoadDelegates::FCreateSidewalkSplineSceneProxy FMetaRoadDelegates::CreateSidewalkSplineSceneProxyDelegate{};
FMetaRoadDelegates::FGetSidewalkSplineUsedMaterials FMetaRoadDelegates::GetSidewalkSplineUsedMaterialsDelegate{};
FMetaRoadDelegates::FOpenLoftingDescriptorEditor FMetaRoadDelegates::OpenLoftingDescriptorEditorDelegate{};
FMetaRoadDelegates::FCreateCrosswalkSceneProxy FMetaRoadDelegates::CreateCrosswalkSceneProxyDelegate{};
FMetaRoadDelegates::FGetCrosswalkUsedMaterials FMetaRoadDelegates::GetCrosswalkUsedMaterialsDelegate{};

#if !UE_BUILD_SHIPPING
namespace
{
	/**
	 * `meta.road.LogStaleSource RoadActor58` (or `1` for every road) logs a CALL STACK each time a road is
	 * marked out of date, naming the actor and the component that did it.
	 *
	 * A road that reads "Out of date" the moment a level loads has three possible causes -- bStale,
	 * no snapshot data, and an unloaded surface -- and only the FIRST is somebody dirtying the actor. This
	 * covers that one, so it is worth checking which cause is in play before switching it on. It beats a
	 * conditional breakpoint here because the condition wants an actor LABEL, which debuggers evaluate
	 * badly, and because the interesting callers arrive from a Slate tick or a delegate broadcast where
	 * breaking stops the editor mid-frame.
	 */
	TAutoConsoleVariable<FString> CVarLogStaleSource(
		TEXT("meta.road.LogStaleSource"),
		TEXT(""),
		TEXT("Log a stack trace whenever a road is marked out of date. Empty = off, 1 = every road, or an "
		     "actor label substring to follow one road."),
		ECVF_Default);

	void LogStaleSourceIfRequested(const AMetaRoad* Road, const UActorComponent* Source)
	{
		const FString Filter = CVarLogStaleSource.GetValueOnAnyThread();
		if (Filter.IsEmpty() || !Road)
		{
			return;
		}

		// GetActorLabel is editor-only; GetName is the stable fallback and is what a cooked build can match.
#if WITH_EDITOR
		const FString Name = Road->GetActorLabel();
#else
		const FString Name = Road->GetName();
#endif
		if (Filter != TEXT("1") && !Name.Contains(Filter, ESearchCase::IgnoreCase))
		{
			return;
		}

		UE_LOG(LogMetaRoad, Warning, TEXT("MarkRoadDirty: '%s' staled by '%s'"),
			*Name, Source ? *Source->GetName() : TEXT("<no component -- actor-level>"));
		FDebug::DumpStackTraceToLog(ELogVerbosity::Warning);
	}
}
#endif

void MetaRoad::MarkRoadDirty(UActorComponent* Source)
{
	if (!Source)
	{
		return;
	}
	MarkRoadDirty(Cast<AMetaRoad>(Source->GetOwner()), Source);
}

void MetaRoad::MarkRoadDirty(AMetaRoad* Road, UActorComponent* Source)
{
	if (!Road)
	{
		return;
	}
	// Plain write, no Modify/MarkPackageDirty: this fires per input frame during drags, and merely
	// previewing must not flag the level for save (same contract as UMetaRoadBuildSettings::GetForActor).
	Road->RoadSnapshot.bStale = true;
	++Road->AuthoringRevision;
#if !UE_BUILD_SHIPPING
	LogStaleSourceIfRequested(Road, Source);
#endif
	FMetaRoadDelegates::OnMetaRoadDirtyDelegate.Broadcast(FMetaRoadDirtyEvent{ Road, Source });

#if WITH_EDITOR
	// Consumers OUTSIDE this delegate — PCG above all — cannot subscribe to it: MetaRoadPCG is a runtime
	// module that must not depend on the editor, and PCG regenerates through its own actor-tracking map
	// rather than through a plugin delegate. The subsystem re-emits this edit on the channel PCG does
	// listen to, deferred so a whole drag becomes one notification. See RequestPCGInvalidation.
	if (UWorld* World = Road->GetWorld())
	{
		if (UMetaRoadSubsystem* Subsystem = World->GetSubsystem<UMetaRoadSubsystem>())
		{
			Subsystem->RequestPCGInvalidation(Road);

			// And the roads JOINED to this one, which this call cannot reach: it is actor-scoped, and each
			// side of a joint builds its half from the other side's authored data. Deferred and coalesced for
			// the same reason as the line above -- this fires once per input frame during a drag.
			Subsystem->RequestSeamInvalidation(Road);
		}
	}
#endif
}

FQuat MetaRoad::InvertRotation(const FQuat& Quat)
{
	const FVector Direction = Quat.GetForwardVector();
	const FVector UpVector = Quat.GetUpVector();
	return (FRotationMatrix::MakeFromXZ(-Direction, UpVector)).ToQuat();
}

void MetaRoad::TrimCurveInRang(FRichCurve & Curve, double Time0, double Time1, bool bFitBorders)
{
	float Value0 = Curve.Eval(Time0);
	float Value1 = Curve.Eval(Time1);

	int32 StartKey = INDEX_NONE;
	int32 EndKey = INDEX_NONE;
	for (int32 KeyIndex = 0; KeyIndex < Curve.Keys.Num(); ++KeyIndex)
	{
		const float CurrentKeyTime = Curve.Keys[KeyIndex].Time;
		if (CurrentKeyTime <= Time0)
		{
			StartKey = KeyIndex;
		}
		if (CurrentKeyTime >= Time1)
		{
			EndKey = KeyIndex;
			break;
		}
	}

	if (EndKey != INDEX_NONE && (Curve.GetNumKeys() - 1 != EndKey))
	{
		Curve.Keys.SetNum(EndKey + 1);
	}

	if (StartKey != INDEX_NONE && StartKey != 0)
	{
		Curve.Keys.RemoveAt(0, StartKey);
	}

	if (Curve.GetNumKeys())
	{
		if (Curve.Keys[Curve.GetNumKeys() - 1].Time > Time1 ) // || bFitBorders
		{
			Curve.Keys[Curve.GetNumKeys() - 1].Time = Time1;
		}

		if (Curve.Keys[0].Time < Time0 ) // || bFitBorders
		{
			Curve.Keys[0].Time = Time0;
		}
	}
		
	if (bFitBorders)
	{
		if (Curve.GetNumKeys() == 0 || !FMath::IsNearlyEqual(Curve.Eval(Time0), Value0))
		{
			FKeyHandle KeyHandle = Curve.UpdateOrAddKey(Time0, Value0);
			Curve.GetKey(KeyHandle).InterpMode = ERichCurveInterpMode::RCIM_Cubic;
			Curve.GetKey(KeyHandle).TangentMode = ERichCurveTangentMode::RCTM_Auto;
		}

		if (!FMath::IsNearlyEqual(Curve.Eval(Time1), Value1))
		{
			FKeyHandle KeyHandle = Curve.UpdateOrAddKey(Time1, Value1);
			Curve.GetKey(KeyHandle).InterpMode = ERichCurveInterpMode::RCIM_Cubic;
			Curve.GetKey(KeyHandle).TangentMode = ERichCurveTangentMode::RCTM_Auto;
		}
	}

	Curve.AutoSetTangents();
};

static bool IsCurveZero(const FRichCurve & Curve, float ErrorTolerance = 2.0)
{
	if (Curve.GetNumKeys() == 0)
	{
		return true;
	}

	const float FirstKeyTime = Curve.Keys[0].Time;
	const float LastKeyTime = Curve.Keys[Curve.Keys.Num() - 1].Time;
	const float TestPoints = 10;
	const float SampleRate = (LastKeyTime - FirstKeyTime) / TestPoints;

	for (int i = 0 ; i <= 10; ++i)
	{
		const float Value = Curve.Eval(FirstKeyTime + i * SampleRate);
		if (!FMath::IsNearlyZero(Value, ErrorTolerance))
		{
			return false;
		}

	}

	return true;
}

//----------------------------------------------------------------------------------------

FRoadZoneTypeDetails::FRoadZoneTypeDetails()
#if WITH_EDITOR
	: EditorMaterial(FSoftObjectPath(TEXT("/MetaRoad/MetaRoad/EditorAssets/Materials/M_DirectLane.M_DirectLane")))
#endif
{
}

#if WITH_EDITOR
UMaterialInterface* FRoadZoneTypeDetails::GetEditorMaterial(bool bUpdateColor) const
{
	check(IsInGameThread());

	auto* EditorMaterialPtr = EditorMaterial.LoadSynchronous();

	if (IsValid(EditorMaterialDynamic))
	{
		if (EditorMaterialDynamic->Parent == EditorMaterialPtr || EditorMaterialPtr == nullptr)
		{
			if (bUpdateColor)
			{
				UpdateEditorColor();
			}
			return EditorMaterialDynamic;
		}
	}
	
	if (!EditorMaterialPtr)
	{
		EditorMaterialPtr = TSoftObjectPtr<UMaterialInterface>(FSoftObjectPath(TEXT("/MetaRoad/MetaRoad/EditorAssets/Materials/M_DirectLaneTransparent.M_DirectLaneTransparent"))).LoadSynchronous();
	}

	check(EditorMaterialPtr);

	EditorMaterialDynamic = UMaterialInstanceDynamic::Create(EditorMaterialPtr, GetTransientPackage());
	if (bUpdateColor)
	{
		UpdateEditorColor();
	}
	return EditorMaterialDynamic;
}

void FRoadZoneTypeDetails::UpdateEditorColor() const
{
	if (IsValid(EditorMaterialDynamic))
	{
		EditorMaterialDynamic->SetVectorParameterValue(TEXT("BaseColor"), EditorColor);
	}
}

void FRoadZoneTypeDetails::ResetEditorMaterial()
{
	EditorMaterialDynamic = nullptr;
}

#endif
//----------------------------------------------------------------------------------------
const FRoadZoneTypeDetails* FRoadZoneType::GetDetails() const
{
	return GetDefault<UMetaRoadSettings>()->RoadZoneTypes.Find(TypeName);
}

//----------------------------------------------------------------------------------------

const FRoadZoneType ERoadZoneTypes::Driving = "Driving";
const FRoadZoneType ERoadZoneTypes::Sidewalk = "Sidewalk";
const FRoadZoneType ERoadZoneTypes::Shoulder = "Shoulder";
const FRoadZoneType ERoadZoneTypes::Border = "Border";
const FRoadZoneType ERoadZoneTypes::Stop = "Stop";
const FRoadZoneType ERoadZoneTypes::Biking = "Biking";
const FRoadZoneType ERoadZoneTypes::Restricted = "Restricted";
const FRoadZoneType ERoadZoneTypes::Parking = "Parking";
const FRoadZoneType ERoadZoneTypes::Median = "Median";
const FRoadZoneType ERoadZoneTypes::Undirected = "Undirected";
const FRoadZoneType ERoadZoneTypes::Marking = "Marking";
const FRoadZoneType ERoadZoneTypes::Tram = "Tram";
const FRoadZoneType ERoadZoneTypes::Rail = "Rail";
const FRoadZoneType ERoadZoneTypes::Bus = "Bus";

//----------------------------------------------------------------------------------------

FRoadLaneSection::FRoadLaneSection()
{
}

FRoadLaneSection::~FRoadLaneSection()
{
}

FRoadLaneSection::FRoadLaneSection(FRoadLaneSection&& Other) noexcept
{
	Side = Other.Side;
	Left = MoveTemp(Other.Left);
	Right = MoveTemp(Other.Right);
	SOffset = Other.SOffset;
	SOffsetEnd_Cached = Other.SOffsetEnd_Cached;
	Label = MoveTemp(Other.Label);
	Attributes = MoveTemp(Other.Attributes);
}

FRoadLaneSection& FRoadLaneSection::operator = (FRoadLaneSection&& Other) noexcept
{
	Side = Other.Side;
	Left = MoveTemp(Other.Left);
	Right = MoveTemp(Other.Right);
	SOffset = Other.SOffset;
	SOffsetEnd_Cached = Other.SOffsetEnd_Cached;
	Label = MoveTemp(Other.Label);
	Attributes = MoveTemp(Other.Attributes);
	OwnedRoadLayout = nullptr;
	SectionIndex = INDEX_NONE;
	return *this;
}

FRoadLaneSection::FRoadLaneSection(const FRoadLaneSection& Other) noexcept 
{
	Side = Other.Side;
	Left = Other.Left;
	Right = Other.Right;
	SOffset = Other.SOffset;
	SOffsetEnd_Cached = Other.SOffsetEnd_Cached;
	Attributes = Other.Attributes;

	for (auto& Lane : Left)
	{
		Lane.PredecessorConnection = nullptr;
		Lane.SuccessorConnection = nullptr;
	}

	for (auto& Lane : Right)
	{
		Lane.PredecessorConnection = nullptr;
		Lane.SuccessorConnection = nullptr;
	}
}

FRoadLaneSection& FRoadLaneSection::operator= (const FRoadLaneSection& Other) noexcept
{
	Side = Other.Side;
	Left = Other.Left;
	Right = Other.Right;
	SOffset = Other.SOffset;
	SOffsetEnd_Cached = Other.SOffsetEnd_Cached;
	Attributes = Other.Attributes;
	OwnedRoadLayout = nullptr;
	SectionIndex = INDEX_NONE;

	for (auto& Lane : Left)
	{
		Lane.PredecessorConnection = nullptr;
		Lane.SuccessorConnection = nullptr;
	}

	for (auto& Lane : Right)
	{
		Lane.PredecessorConnection = nullptr;
		Lane.SuccessorConnection = nullptr;
	}

	return *this;
}

bool FRoadLaneSection::CheckLaneIndex(int LaneIndex) const
{
	if (LaneIndex == 0)
	{
		return false;
	}
	else if (LaneIndex > 0 && (Side == ERoadLaneSectionSide::Both || Side == ERoadLaneSectionSide::Right) )
	{
		return (LaneIndex - 1) < Right.Num();
	}
	else if (LaneIndex < 0 && (Side == ERoadLaneSectionSide::Both || Side == ERoadLaneSectionSide::Left))
	{
		return (-LaneIndex - 1) < Left.Num();
	}
	else
	{
		return false;
	}
}

const FRoadLane& FRoadLaneSection::GetLaneByIndex(int LaneIndex) const
{
	check(LaneIndex != MetaRoad::ZeroLaneIndex);
	if (LaneIndex > 0)
	{
		return Right[LaneIndex - 1];
	}
	else
	{
		return Left[-LaneIndex - 1];
	}
}

FRoadLane& FRoadLaneSection::GetLaneByIndex(int LaneIndex)
{
	check(LaneIndex != MetaRoad::ZeroLaneIndex);
	if (LaneIndex > 0)
	{
		return Right[LaneIndex - 1];
	}
	else
	{
		return Left[-LaneIndex - 1];
	}
}

const FRoadLaneAttribute* FRoadLaneSection::FindAttribute(int LaneIndex, const TSubclassOf<URoadLaneAttributeDescriptor>& InAttribute) const
{
	if (!IsValid(InAttribute.Get()))
	{
		return nullptr;
	}
	const auto& SrcAttributes = LaneIndex == MetaRoad::ZeroLaneIndex ? Attributes : GetLaneByIndex(LaneIndex).Attributes;
	for (auto& It : SrcAttributes)
	{
		if (It.Key.ToSoftObjectPath().GetAssetPath() == InAttribute.Get()->GetClassPathName())
		{
			return &It.Value;
		}
	}
	return nullptr;
}

FRoadLaneAttribute* FRoadLaneSection::FindAttribute(int LaneIndex, const TSubclassOf<URoadLaneAttributeDescriptor>& InAttribute)
{
	if (!IsValid(InAttribute.Get()))
	{
		return nullptr;
	}

	auto& SrcAttributes = LaneIndex == MetaRoad::ZeroLaneIndex ? Attributes : GetLaneByIndex(LaneIndex).Attributes;
	for (auto& It : SrcAttributes)
	{
		if (It.Key.ToSoftObjectPath().GetAssetPath() == InAttribute.Get()->GetClassPathName())
		{
			return &It.Value;
		}
	}
	return nullptr;
}


bool FRoadLaneSection::IsSectionValid() const
{
	if (OwnedRoadLayout.IsValid())
	{
		auto& Sections = (*OwnedRoadLayout.Pin())->Sections;
		if (Sections.IsValidIndex(SectionIndex))
		{
			return &Sections[SectionIndex] == this;
		}
	}
	return false;
}

void FRoadLaneSection::Trim(bool bFitWidth)
{
	for (auto & Lane : Left)
	{
		Lane.Trim(bFitWidth);
	}
	for (auto& Lane : Right)
	{
		Lane.Trim(bFitWidth);
	}
	for (auto& [Key, Value] : Attributes)
	{
		Value.Trim(0.0, SOffsetEnd_Cached - SOffset);
	}
}

double FRoadLaneSection::EvalLaneROffset(int LaneIndex, double InSOffset, double Alpha) const
{
	const TArray<FRoadLane>* LanesInfo = nullptr;
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return 0;
	}
	else if (LaneIndex > 0)
	{
		LanesInfo = &Right;
	}
	else
	{
		LanesInfo = &Left;
	}

	// ABS, because a left lane's index is NEGATIVE: `LaneIndex <= Num()` is trivially true for every one of
	// them, so the guard only ever covered the right side while the loop below walks |LaneIndex| entries of
	// whichever array. An out-of-range LEFT index therefore read past the end with nothing to stop it.
	// Latent today (callers gate on CheckLaneIndex), and one asymmetric layout away from not being.
	check(FMath::Abs(LaneIndex) <= LanesInfo->Num());

	double BorderOffset = 0.;
	double PreBorderOffset = 0.;
	for (int i = 0; i < FMath::Abs(LaneIndex); ++i)
	{
		PreBorderOffset = BorderOffset;
		BorderOffset += (*LanesInfo)[i].Width.Eval(InSOffset - SOffset);
	}

	return FMath::Lerp(PreBorderOffset, BorderOffset, Alpha) * (LaneIndex >= 0 ? 1 : -1);
}

TPair<double, double> FRoadLaneSection::GetCenterLaneEdgeROffsets(double InSOffset) const
{
	const double LeftR  = Left.Num()  > 0 ? EvalLaneROffset(-Left.Num(),  InSOffset) : 0.0;
	const double RightR = Right.Num() > 0 ? EvalLaneROffset( Right.Num(), InSOffset) : 0.0;
	return { LeftR, RightR };
}

//----------------------------------------------------------------------------------------
FRoadLayout::FRoadLayout()
{
	ThisShared = MakeShared<FRoadLayout*>(this);
}

FRoadLayout::FRoadLayout(FRoadLayout&& Other) noexcept
{
	ThisShared = MakeShared<FRoadLayout*>(this);
	Sections = MoveTemp(Other.Sections);
	ROffset = MoveTemp(Other.ROffset);
	Direction = Other.Direction;
	LoopedRoadZone = MoveTemp(Other.LoopedRoadZone);
	LoopedTexture = Other.LoopedTexture;
	UpdateLayout(nullptr);
}

FRoadLayout& FRoadLayout::operator = (FRoadLayout&& Other) noexcept
{
	Sections = MoveTemp(Other.Sections);
	ROffset = MoveTemp(Other.ROffset);
	Direction = Other.Direction;
	LoopedRoadZone = Other.LoopedRoadZone;
	LoopedTexture = Other.LoopedTexture;
	UpdateLayout(nullptr);
	return *this;
}

FRoadLayout::FRoadLayout(const FRoadLayout& Other) noexcept
{
	ThisShared = MakeShared<FRoadLayout*>(this);
	Sections = Other.Sections;
	ROffset = Other.ROffset;
	Direction = Other.Direction;
	LoopedRoadZone = Other.LoopedRoadZone;
	LoopedTexture = Other.LoopedTexture;
	UpdateLayout(nullptr);
}

FRoadLayout& FRoadLayout::operator = (const FRoadLayout& Other) noexcept
{
	Sections = Other.Sections;
	ROffset = Other.ROffset;
	Direction = Other.Direction;
	LoopedRoadZone = Other.LoopedRoadZone;
	LoopedTexture = Other.LoopedTexture;
	UpdateLayout(nullptr);
	return *this;
}

void FRoadLayout::UpdateLayout(URoadSplineComponent* OwnedRoadSpline)
{
	// Remove lanes with width == 0
	for (auto& Section: Sections)
	{
		for (auto It = Section.Left.CreateIterator(); It; ++It)
		{
			if (IsCurveZero(It->Width))
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = Section.Right.CreateIterator(); It; ++It)
		{
			if (IsCurveZero(It->Width))
			{
				It.RemoveCurrent();
			}
		}
	}

	// A lane connection of an ARCHETYPE spline (a Blueprint component template, a CDO) is an archetype itself and
	// must be public, or placing the Blueprint makes the level unsaveable ("Illegal reference to private object
	// ... RoadSpline_GEN_VARIABLE.LaneConnection_N") -- see MetaRoad::GetArchetypeSubobjectFlags.
	// Connections that already exist get the flags too: templates saved before this carry private ones, and this
	// is what their PostLoad runs. Only the spline's OWN subobjects -- making someone else's object public would
	// legalise the very cross-package reference the save check exists to catch.
	const EObjectFlags ArchetypeFlags = MetaRoad::GetArchetypeSubobjectFlags(OwnedRoadSpline);

	// Update temp properties (OwnedRoadSpline, OwnedRoadLayout, SectionIndex, LaneIndex...)
	auto UpdateConnection = [this, OwnedRoadSpline, ArchetypeFlags](TObjectPtr< ULaneConnection>& Connection, const FRoadLane& RoadLane)
	{
		if(OwnedRoadSpline && !bDontCreateLaneConnections)
		{
			if (!IsValid(Connection))
			{
				Connection = NewObject<ULaneConnection>(OwnedRoadSpline, NAME_None, RF_Transactional | ArchetypeFlags);
			}
			else if (Connection->GetOuter() == OwnedRoadSpline)
			{
				MetaRoad::ApplyArchetypeSubobjectFlags(Connection);
			}
			Connection->OwnedRoadSpline = OwnedRoadSpline;
			Connection->SectionIndex = RoadLane.StartSectionIndex;
			Connection->LaneIndex = RoadLane.LaneIndex;
		}
		else
		{
			Connection = nullptr;
		}
	};

	int FinishedLeftSectionIndex = -1;
	int FinishedRighSectionIndex = -1;

	for (int SectionIndex = 0; SectionIndex < Sections.Num(); ++SectionIndex)
	{
		auto& Section = Sections[SectionIndex];
		Section.OwnedRoadLayout = ThisShared;
		Section.SectionIndex = SectionIndex;

		if (Section.Side == ERoadLaneSectionSide::Left)
		{
			Section.Right.Empty();
		}
		else if (Section.Side == ERoadLaneSectionSide::Right)
		{
			Section.Left.Empty();
		}

		if (Section.Side == ERoadLaneSectionSide::Both || Section.Side == ERoadLaneSectionSide::Left)
		{
			for (int i = 0; i < Section.Left.Num(); ++i)
			{
				auto& Lane = Section.Left[i];
				Lane.LaneIndex = -i - 1;
				Lane.StartSectionIndex = SectionIndex;
				Lane.EndSectionIndex = SectionIndex;
				Lane.OwnedRoadLayout = ThisShared;
				UpdateConnection(Lane.PredecessorConnection, Lane);
				UpdateConnection(Lane.SuccessorConnection, Lane);
			}
			FinishedLeftSectionIndex = SectionIndex;
		}
		else if (FinishedLeftSectionIndex >= 0)
		{
			for (int i = 0; i < Sections[FinishedLeftSectionIndex].Left.Num(); ++i)
			{
				auto& Lane = Sections[FinishedLeftSectionIndex].Left[i];
				Lane.EndSectionIndex = SectionIndex;
			}
		}

		if (Section.Side == ERoadLaneSectionSide::Both || Section.Side == ERoadLaneSectionSide::Right)
		{
			for (int i = 0; i < Section.Right.Num(); ++i)
			{
				auto& Lane = Section.Right[i];
				Lane.LaneIndex = i + 1;
				Lane.StartSectionIndex = SectionIndex;
				Lane.EndSectionIndex = SectionIndex;
				Lane.OwnedRoadLayout = ThisShared;
				UpdateConnection(Lane.PredecessorConnection, Lane);
				UpdateConnection(Lane.SuccessorConnection, Lane);
			}
			FinishedRighSectionIndex = SectionIndex;
		}
		else if (FinishedRighSectionIndex >= 0)
		{
			for (int i = 0; i < Sections[FinishedRighSectionIndex].Right.Num(); ++i)
			{
				auto& Lane = Sections[FinishedRighSectionIndex].Right[i];
				Lane.EndSectionIndex = SectionIndex;
			}
		}
	}

	// Check closed loop spline
	if (OwnedRoadSpline && OwnedRoadSpline->IsClosedLoop())
	{
		if (IsValid(OwnedRoadSpline->GetPredecessorConnection()))
		{
			OwnedRoadSpline->GetPredecessorConnection()->Disconnect();
		}
		if (IsValid(OwnedRoadSpline->GetSuccessorConnection()))
		{
			OwnedRoadSpline->GetSuccessorConnection()->Disconnect();
		}
	}
}

void FRoadLayout::UpdateBounds(double SplineLength)
{
	if (Sections.Num())
	{
		Sections[0].SOffset = 0;
		Sections.Last().SOffsetEnd_Cached = SplineLength;
	}

	for (int i = 0; i < Sections.Num() - 1; ++i)
	{
		Sections[i].SOffsetEnd_Cached = Sections[i + 1].SOffset;
	}

	int FinishedLeftSectionIndex = -1;
	int FinishedRighSectionIndex = -1;

	for (int SectionIndex = 0; SectionIndex < Sections.Num(); ++SectionIndex)
	{
		auto& Section = Sections[SectionIndex];

		if (Section.Side == ERoadLaneSectionSide::Both || Section.Side == ERoadLaneSectionSide::Left)
		{
			for (int i = 0; i < Section.Left.Num(); ++i)
			{
				auto& Lane = Section.Left[i];
				Lane.SOffsetEnd_Cached = Section.SOffsetEnd_Cached;
			}
			FinishedLeftSectionIndex = SectionIndex;
		}
		else if (FinishedLeftSectionIndex >= 0)
		{
			for (int i = 0; i < Sections[FinishedLeftSectionIndex].Left.Num(); ++i)
			{
				auto& Lane = Sections[FinishedLeftSectionIndex].Left[i];
				Lane.SOffsetEnd_Cached = Section.SOffsetEnd_Cached;
			}
		}

		if (Section.Side == ERoadLaneSectionSide::Both || Section.Side == ERoadLaneSectionSide::Right)
		{
			for (int i = 0; i < Section.Right.Num(); ++i)
			{
				auto& Lane = Section.Right[i];
				Lane.SOffsetEnd_Cached = Section.SOffsetEnd_Cached;
			}
			FinishedRighSectionIndex = SectionIndex;
		}
		else if (FinishedRighSectionIndex >= 0)
		{
			for (int i = 0; i < Sections[FinishedRighSectionIndex].Right.Num(); ++i)
			{
				auto& Lane = Sections[FinishedRighSectionIndex].Right[i];
				Lane.SOffsetEnd_Cached = Section.SOffsetEnd_Cached;
			}
		}
	}
}

void FRoadLayout::TrimSections(double SplineLength, double Tolerance, URoadSplineComponent* OwnedRoadSpline)
{
	UpdateBounds(SplineLength);

	MetaRoad::TrimCurveInRang(ROffset, 0.0, SplineLength, false);

	bool bWasRemoved = false;
	do
	{
		bWasRemoved = false;
		for (auto It = Sections.CreateIterator(); It; ++It)
		{
			if ((It->SOffset >= SplineLength) || ((It->SOffsetEnd_Cached - It->SOffset) <= Tolerance))
			{
				auto NextIt = (It + 1);

				if (NextIt && (NextIt->SOffsetEnd_Cached - It->SOffset) <= Tolerance)
				{
					++It;
				}
				It.RemoveCurrent();
				bWasRemoved = true;
				UpdateBounds(SplineLength);
			}
		}
	} while (bWasRemoved);

	UpdateLayout(OwnedRoadSpline);

	for (auto& It: Sections)
	{
		It.Trim(false);
	}
}

double FRoadLayout::EvalROffset(double S) const
{
	if (ROffset.GetNumKeys() == 0)
	{
		return 0.0;
	}
	else
	{
		return ROffset.Eval(S);
	}
}

int FRoadLayout::FindSideSection(int SectionIndex, ERoadLaneSectionSide Side) const
{
	for (; SectionIndex >= 0; --SectionIndex)
	{
		if (Sections[SectionIndex].Side == Side || Sections[SectionIndex].Side == ERoadLaneSectionSide::Both)
		{
			break;
		}
	}
	if (SectionIndex < 0)
	{
		SectionIndex = 0;
	}

	return SectionIndex;
}

TPair<FRoadLaneSection&, FRoadLaneSection&> FRoadLayout::GetLeftRighSections(int SectionIndex)
{
	const int LeftSectionIndex = FindSideSection(SectionIndex, ERoadLaneSectionSide::Left);
	const int RightSectionIndex = FindSideSection(SectionIndex, ERoadLaneSectionSide::Right);

	return { Sections[LeftSectionIndex], Sections[RightSectionIndex] };
}

TPair<const FRoadLaneSection&, const FRoadLaneSection&> FRoadLayout::GetLeftRighSections(int SectionIndex) const
{
	const int LeftSectionIndex = FindSideSection(SectionIndex, ERoadLaneSectionSide::Left);
	const int RightSectionIndex = FindSideSection(SectionIndex, ERoadLaneSectionSide::Right);

	return { Sections[LeftSectionIndex], Sections[RightSectionIndex] };
}

TPair< TArray<FRoadLane>&, TArray<FRoadLane>&> FRoadLayout::GetLeftRighLanes(int SectionIndex)
{
	auto [LeftSection, RightSection] = GetLeftRighSections(SectionIndex);
	return { LeftSection.Left, RightSection.Right };
}

TPair< const TArray<FRoadLane>&, const TArray<FRoadLane>&> FRoadLayout::GetLeftRighLanes(int SectionIndex) const
{
	auto [LeftSection, RightSection] = GetLeftRighSections(SectionIndex);
	return { LeftSection.Left, RightSection.Right };
}

int FRoadLayout::FindSectionAtSOffset(double S) const
{
	if (Sections.Num() == 0)
	{
		return INDEX_NONE;
	}

	for (int SectionIndex = 0; SectionIndex < Sections.Num(); ++SectionIndex)
	{
		if (Sections[SectionIndex].SOffsetEnd_Cached > S)
		{
			return SectionIndex;
		}
	}

	return Sections.Num() - 1;
}

//----------------------------------------------------------------------------------------

FRoadLane::FRoadLane()
{
	Width.SetDefaultValue(MetaRoad::DefaultRoadLaneWidth);
}

/*
URoadSplineComponent* FRoadLane::GetOwnedRoadSplineChecked() const
{ 
	check(OwnedRoadSpline.IsValid());
	return OwnedRoadSpline.Get();
}
*/

bool FRoadLane::IsLaneValid() const
{
	if (OwnedRoadLayout.IsValid())
	{
		auto& Sections = (*OwnedRoadLayout.Pin())->Sections;
		if (Sections.IsValidIndex(StartSectionIndex))
		{
			const auto& Section = Sections[StartSectionIndex];
			const FRoadLane* Lane = nullptr;

			if (LaneIndex > 0 && LaneIndex <= Section.Right.Num())
			{
				Lane = &Section.Right[LaneIndex - 1];
			}
			else if (LaneIndex < 0 && -LaneIndex <= Section.Left.Num())
			{
				Lane = &Section.Left[ - LaneIndex - 1];
			}

			if (Lane == this)
			{
				return true;
			}
		}
	}
	return false;
}

FRoadZoneType FRoadLane::GetType() const
{
	if (auto* RoadZonePtr = RoadZone.GetPtr<FRoadZone>())
	{
		return RoadZonePtr->ZoneType;
	}
	return FRoadZoneType();
}

bool FRoadLane::IsForwardLane() const
{
	return (LaneIndex > 0) ^ (Direction == ERoadLaneDirection::Invert) ^ ((*OwnedRoadLayout.Pin())->Direction == ERoadDirection::LeftHand);
}

const FRoadLaneSection& FRoadLane::GetStartSection() const
{
	return (*OwnedRoadLayout.Pin())->Sections[StartSectionIndex];
}

FRoadLaneSection& FRoadLane::GetStartSection()
{
	return (*OwnedRoadLayout.Pin())->Sections[StartSectionIndex];
}

const FRoadLaneSection& FRoadLane::GetEndSection() const
{
	return (*OwnedRoadLayout.Pin())->Sections[EndSectionIndex];
}	

FRoadLaneSection& FRoadLane::GetEndSection()
{
	return (*OwnedRoadLayout.Pin())->Sections[EndSectionIndex];
}	

double FRoadLane::GetStartOffset() const 
{ 
	return GetStartSection().SOffset; 
}

void FRoadLane::Trim(bool bFitWidth)
{
	double SOffsetEnd = GetEndOffset() - GetStartOffset();
	MetaRoad::TrimCurveInRang(Width, 0.0, SOffsetEnd, bFitWidth);
	for (auto& [Key, Value] : Attributes)
	{
		Value.Trim(0.0, SOffsetEnd);
	}
}

//---------------------------------------------------------------------------------------
FRoadZone::FRoadZone()
{
	// THE CURB DEFAULTS FOR EVERY SURFACE. Both halves are what make "tick an edge and get a curb" true on a
	// driving zone the way it has always been true on a sidewalk:
	//
	//  - the profile is set HERE, on the base, rather than on the sidewalk where it used to live. FCurbsOp skips
	//    a polyline whose profile is null, so leaving it unset would make the flags look inert. (It warns now
	//    too, but a default that works beats a message explaining why nothing happened.)
	//  - the edge flags are NOT set here: they default to false so that a driving lane saved before the curb
	//    moved onto FRoadZone -- and therefore carrying no tag for them -- does not sprout kerbs on both edges.
	//    FRoadZoneSidewalk's constructor turns them back on for the one subtype that curbs by default.
	//
	// Never resolve assets in a USTRUCT constructor: FInstancedStruct re-constructs a throwaway instance during
	// package save, and resolving there (.Get()/LoadSynchronous) is fatal / makes serialization non-deterministic
	// in UE 5.8. So the profile is a soft PATH, resolved lazily on the game thread (FCurbsOp's ctor), and the
	// default cap shape below is baked as inline curve keys rather than referencing an asset at all.
	CurbProfile = FSoftObjectPath(TEXT("/MetaRoad/MetaRoad/Profiles/Curbs/DefaultCurb.DefaultCurb"));

	// Default cap profile = a semicircle: X in [0,1], Y in [0,0.5] (centre (0.5,0), radius 0.5).
	// Sampled uniformly in angle (phi from pi to 0) so keys cluster at the steep ends. Each cubic key
	// carries the analytic circle slope (-cot phi), so every segment matches the arc in both position
	// and tangent -- a handful of points already reproduce the circle. The two base endpoints (true
	// slope is vertical/infinite, which a scalar Y-of-X curve can't hold) use the slope half a step
	// inward: near-vertical yet overshoot-free. Filled inline -- no external-asset dependency,
	// deterministic; a user-assigned ExternalCurve still takes precedence (GetRichCurveConst prefers it).
	auto FillSemicircleCap = [](FRuntimeFloatCurve& Curve)
	{
		FRichCurve& RichCurve = Curve.EditorCurveData;
		RichCurve.Reset();
		constexpr int32 NumSegments = 16;
		for (int32 i = 0; i <= NumSegments; ++i)
		{
			const float Phi = PI * (1.0f - static_cast<float>(i) / NumSegments);       // pi..0
			const float X = 0.5f + 0.5f * FMath::Cos(Phi);                             // 0..1 (monotonic)
			const float Y = 0.5f * FMath::Sin(Phi);                                    // 0..0.5..0
			// Tangent = -cot(phi); at the ends nudge phi half a step inward so it stays finite.
			const float SlopePhi = PI * (1.0f - FMath::Clamp(static_cast<float>(i), 0.5f, NumSegments - 0.5f) / NumSegments);
			const float Slope = -FMath::Cos(SlopePhi) / FMath::Sin(SlopePhi);
			const FKeyHandle KeyHandle = RichCurve.AddKey(X, Y);
			RichCurve.SetKeyInterpMode(KeyHandle, RCIM_Cubic);
			RichCurve.SetKeyTangentMode(KeyHandle, RCTM_User);
			FRichCurveKey& Key = RichCurve.GetKey(KeyHandle);
			Key.ArriveTangent = Slope;
			Key.LeaveTangent = Slope;
		}
	};
	FillSemicircleCap(BeginCapCurve);
	FillSemicircleCap(EndCapCurve);
}

//---------------------------------------------------------------------------------------
FRoadZoneSidewalk::FRoadZoneSidewalk()
{
	ZoneType = ERoadZoneTypes::Sidewalk;

	// The one subtype that curbs by default. Everything else about the curb -- the profile, the cap curves --
	// comes from FRoadZone's constructor; only these two flags are the sidewalk's own, and they must be set
	// HERE rather than as base defaults, or every driving lane saved before the curb moved onto FRoadZone would
	// come back with kerbs down both edges (no serialized tag => the C++ default applies). Constructor rather
	// than base default in the other direction too: the loader default-constructs and then applies tags, so a
	// sidewalk saved with a flag explicitly cleared still comes back cleared.
	bInsideCurb = true;
	bOutsideCurb = true;
}

//----------------------------------------------------------------------------------------
int32 URoadConnection::GlobalTransformMagic = 0;

URoadConnection::URoadConnection(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		// I disable the check below; sometimes there are situations when URoadConnection is not the Outer of URoadSplineComponent. 
		// For example, in some duplication use cases.
		//checkf(Cast<URoadSplineComponent>(GetOuter()), TEXT("Outer object must be only URoadSplineComponent for URoadConnection"));
	}
}

URoadSplineComponent* URoadConnection::GetOwnedRoadSpline() const
{
	return Cast<URoadSplineComponent>(GetOuter());
}

URoadSplineComponent* URoadConnection::GetOwnedRoadSplineChecked() const
{
	return CastChecked<URoadSplineComponent>(GetOuter());
}

bool URoadConnection::IsConnectionValid() const
{
	return IsValid(GetOwnedRoadSpline());
}

const FTransform URoadConnection::GetTransform(ESplineCoordinateSpace::Type Space) const
{
	URoadSplineComponent* OwnedRoadSpline = GetOwnedRoadSplineChecked();
	check(IsValid(OwnedRoadSpline));

	FTransform Transform;

	if (IsSuccessorConnection())
	{
		Transform = OwnedRoadSpline->GetTransformAtSplinePoint(OwnedRoadSpline->GetNumberOfSplinePoints() - 1, ESplineCoordinateSpace::Local);
	}
	else  // IsPredecessorConnection
	{
		Transform = OwnedRoadSpline->GetTransformAtSplinePoint(0, ESplineCoordinateSpace::Local);
	}
	
	if (Space == ESplineCoordinateSpace::World)
	{
		return Transform * OwnedRoadSpline->GetComponentTransform();
	}
	return Transform;
}


bool URoadConnection::CanTransform() const
{
	URoadConnection* RootRoadConnection = nullptr;
	ULaneConnection* LaneConnection = OuterLaneConnection.Get();


	while (LaneConnection && LaneConnection->IsConnectionValid())
	{
		URoadConnection* NewRoadConnection = nullptr;
		if (LaneConnection->IsRoadSuccessorConnection())
		{
			RootRoadConnection = LaneConnection->GetOwnedRoadSplineChecked()->GetSuccessorConnection();
		}
		else if (LaneConnection->IsRoadPredecessorConnection())
		{
			RootRoadConnection = LaneConnection->GetOwnedRoadSplineChecked()->GetPredecessorConnection();
		}
		else
		{
			return false;
		}

		if (RootRoadConnection && RootRoadConnection->IsConnected())
		{
			LaneConnection = RootRoadConnection->OuterLaneConnection.Get();
		}
		else
		{
			return true;
		}

		if (LaneConnection == OuterLaneConnection.Get())
		{
			checkf(false, TEXT("Loop connection detected"));
			return false;
		}
	}

	return true;
}

bool URoadConnection::SetTransform(const FTransform& Transform, bool bUpdateSpline, ESplineCoordinateSpace::Type Space)
{
	URoadSplineComponent* OwnedRoadSpline = GetOwnedRoadSplineChecked();

	if (GlobalTransformMagic != 0 && TransformMagic == GlobalTransformMagic)
	{
		return false;
	}

	TransformMagic = GlobalTransformMagic;

	if (GetTransform(Space).EqualsNoScale(Transform))
	{
		return false;
	}

	const int PointIndex = IsPredecessorConnection() ? 0 : OwnedRoadSpline->GetNumberOfSplinePoints() - 1;
	auto& Point = OwnedRoadSpline->SplineCurves.Position.Points[PointIndex];

	const float LeaveTangentSize = Point.LeaveTangent.Size();
	const float ArriveTangentSize = Point.ArriveTangent.Size();

	OwnedRoadSpline->SetLocationAtSplinePoint(PointIndex, Transform.GetTranslation(), Space, false);
	OwnedRoadSpline->SetRotationAtSplinePoint_Fixed(PointIndex, Transform.GetRotation().Rotator(), Space, false);

	Point.LeaveTangent *= LeaveTangentSize;
	Point.ArriveTangent *= ArriveTangentSize;

	if (OwnedRoadSpline->GetNumberOfSplinePoints() >= 2)
	{
		if (IsPredecessorConnection())
		{
			if (Point.InterpMode == EInterpCurveMode::CIM_Linear)
			{
				Point.InterpMode = EInterpCurveMode::CIM_CurveUser;
			}
		}
		else
		{
			auto& PrevPoint = OwnedRoadSpline->SplineCurves.Position.Points[PointIndex - 1];
			if (PrevPoint.InterpMode == EInterpCurveMode::CIM_Linear)
			{
				PrevPoint.InterpMode = EInterpCurveMode::CIM_CurveUser;
			}
		}
	}

	if (bUpdateSpline)
	{
		OwnedRoadSpline->UpdateSpline(PointIndex);
		OwnedRoadSpline->MarkRenderStateDirty();
	}

	/*
	if (GlobalTransformMagic != 0)
	{
		OwnedRoadSpline->UpdateMagicTransform(false);
	}
	*/

	//UE_LOG(LogMetaRoad, Warning, TEXT("URoadConnection::SetTransform(%s); for %s "), *Transform.GetLocation().ToString(), *Label);

	return true;
}

bool URoadConnection::SetTransformFormOuter(bool bUpdateSpline)
{
	check(IsConnectionValid());

	if (IsConnected())
	{
		return SetTransform(OuterLaneConnection->EvalTransform(0.0, ESplineCoordinateSpace::World), bUpdateSpline, ESplineCoordinateSpace::World);
	}
	return false;
}

bool URoadConnection::SetTransformToOuter()
{
	check(IsConnectionValid());

	if (IsConnected())
	{
		const FTransform Transform = GetTransform(ESplineCoordinateSpace::World);
		if (OuterLaneConnection->SetTransform(Transform, true, ESplineCoordinateSpace::World))
		{
			for (auto& It : OuterLaneConnection->OuterRoadConnections)
			{
				if (It.IsValid() && It != this)
				{
					It->SetTransform(Transform, true, ESplineCoordinateSpace::World);
				}
			}
			return true;
		}
	}

	return false;
}

bool URoadConnection::IsSuccessorConnection() const
{
	URoadSplineComponent* OwnedRoadSpline = GetOwnedRoadSplineChecked();
	check(IsValid(OwnedRoadSpline));

	if (OwnedRoadSpline->GetSuccessorConnection() == this)
	{
		return true;
	}
	
	return false;
}

bool URoadConnection::IsPredecessorConnection() const
{
	URoadSplineComponent* OwnedRoadSpline = GetOwnedRoadSplineChecked();
	check(IsValid(OwnedRoadSpline));

	if (OwnedRoadSpline->GetPredecessorConnection() == this)
	{
		return true;
	}
	
	return false;
}

/**
 * BOTH SIDES OF A JOINT ARE INVALIDATED WHEN THE JOINT ITSELF CHANGES.
 *
 * Making or breaking a connection is an edit to the MESH of both roads, and it used to invalidate neither.
 * Nothing here moves a spline point, so the two paths that do dirty a road -- UpdateSpline, and the
 * transform push in SetTransformFormOuter -- are never reached; UDrawIntersectionTool's solver even passes
 * bUpdateSpline = false deliberately. The result was a road still built for a seam that no longer exists,
 * and a road not yet built for one that does, both reporting "Up to date".
 *
 * It matters more than it used to: the connection graph is now the ONLY input the cross-scope seam channels
 * have (FRoadExternalSeamFrame, FRoadSplineUVOrigin -- see RoadTriangulationData.h). Connecting two roads is
 * precisely the edit that has to reach the neighbour.
 *
 * THE ACTOR OVERLOAD, Source = nullptr, on purpose. Passing a component would make
 * UMagneticSplineComponent::OnMetaRoadDirty re-pin and re-magnetize anything following that spline -- a
 * mutation of authored geometry on an actor whose geometry did not move. Only the link changed.
 */
static void MarkJointDirty(const URoadConnection* Road, const ULaneConnection* Lane)
{
	if (Road)
	{
		MetaRoad::MarkRoadDirty(Cast<AMetaRoad>(Road->GetTypedOuter<AActor>()));
	}
	if (Lane)
	{
		if (const URoadSplineComponent* FarSpline = Lane->GetOwnedRoadSpline())
		{
			MetaRoad::MarkRoadDirty(Cast<AMetaRoad>(FarSpline->GetOwner()));
		}
	}
}

bool URoadConnection::ConnectTo(ULaneConnection* InOuterLaneConnection)
{
	if (!CanConnectTo(InOuterLaneConnection, true))
	{
		return false;
	}

	Modify();

	if (IsConnected())
	{
		Disconnect();
	}

	OuterLaneConnection = InOuterLaneConnection;

	InitConnection();

	// After InitConnection, so the far lane's OuterRoadConnections already names us: a subscriber that
	// rebuilds on this event must see the graph the build will gather, not the one before it.
	MarkJointDirty(this, InOuterLaneConnection);

	return true;
}

void URoadConnection::InitConnection()
{
	if (OuterLaneConnection.IsValid())
	{
		OuterLaneConnection.LoadSynchronous();
		if (OuterLaneConnection->IsConnectionValid())
		{
			OuterLaneConnection->Modify();
			OuterLaneConnection->OuterRoadConnections.Add(this);
		}
		else
		{
			UE_LOG(LogMetaRoad, Error, TEXT("URoadConnection::InitConnection(); OuterLaneConnection is broken"));
			Disconnect();
		}
	}
}

void URoadConnection::Disconnect()
{
	if (OuterLaneConnection.IsValid())
	{
		Modify();
		OuterLaneConnection->Modify();
		// Captured BEFORE the pointer is cleared -- otherwise the far road, the one that keeps a mesh built
		// for a joint that no longer exists, is exactly the one that cannot be reached to be told.
		ULaneConnection* const FarLane = OuterLaneConnection.Get();
		OuterLaneConnection->OuterRoadConnections.Remove(this);
		OuterLaneConnection = nullptr;
		MarkJointDirty(this, FarLane);
	}
}

bool URoadConnection::IsConnected() const 
{ 
	return OuterLaneConnection.IsValid() && OuterLaneConnection->IsConnectionValid(); 
}

bool URoadConnection::IsConnectionFree() const
{
	if (IsConnected())
	{
		return false;
	}

	auto& Layout = GetOwnedRoadSplineChecked()->GetRoadLayout();

	if (Layout.Sections.Num() == 0)
	{
		return false;
	}

	if (IsPredecessorConnection())
	{
		for (auto& Lane : Layout.Sections[0].Left)
		{
			if (Lane.IsForwardLane())
			{
				if (Lane.PredecessorConnection->IsConnected())
				{
					return false;
				}
			}
			else
			{
				if (Lane.SuccessorConnection->IsConnected())
				{
					return false;
				}
			}
		}

		for (auto& Lane : Layout.Sections[0].Right)
		{
			if (Lane.IsForwardLane())
			{
				if (Lane.PredecessorConnection->IsConnected())
				{
					return false;
				}
			}
			else
			{
				if (Lane.SuccessorConnection->IsConnected())
				{
					return false;
				}
			}
		}
	}
	else if (IsSuccessorConnection())
	{
		const int LeftSectionIndex = Layout.FindSideSection(Layout.Sections.Num() - 1, ERoadLaneSectionSide::Left);
		const int RightSectionIndex = Layout.FindSideSection(Layout.Sections.Num() - 1, ERoadLaneSectionSide::Right);

		for (auto& Lane : Layout.Sections[LeftSectionIndex].Left)
		{
			if (Lane.IsForwardLane())
			{
				if (Lane.SuccessorConnection->IsConnected())
				{
					return false;
				}
			}
			else
			{
				if (Lane.PredecessorConnection->IsConnected())
				{
					return false;
				}
			}
		}

		for (auto& Lane : Layout.Sections[RightSectionIndex].Right)
		{
			if (Lane.IsForwardLane())
			{
				if (Lane.SuccessorConnection->IsConnected())
				{
					return false;
				}
			}
			else
			{
				if (Lane.PredecessorConnection->IsConnected())
				{
					return false;
				}
			}
		}
	}
	return true;
}

bool URoadConnection::CanConnectTo(const ULaneConnection* InOuterLaneConnection, bool bLog) const
{
	URoadSplineComponent* OwnedRoadSpline = GetOwnedRoadSplineChecked();

	if (OwnedRoadSpline->IsClosedLoop())
	{
		return false;
	}

	if (!IsValid(InOuterLaneConnection) || !InOuterLaneConnection->IsConnectionValid())
	{
		return false;
	}

	if (InOuterLaneConnection->GetOwnedRoadSplineChecked() == OwnedRoadSpline)
	{
		if (bLog) UE_LOG(LogMetaRoad, Warning, TEXT("URoadConnection::CanConnectTo(); Don't support loop connections"));
		return false;
	}

	if (!(InOuterLaneConnection->IsSuccessorConnection() ^ IsSuccessorConnection()))
	{
		if (bLog) UE_LOG(LogMetaRoad, Warning, TEXT("URoadConnection::CanConnectTo(); Successors & Predecessors connection mismatch"));
		return false;
	}
	
	// Iteratively find road connection == this in heap of connections
	const ULaneConnection* LaneConnection = InOuterLaneConnection;
	while (LaneConnection)
	{
		if (!LaneConnection->IsConnectionValid())
		{
			return false;
		}

		const URoadConnection* RoadConnection = nullptr;

		if (LaneConnection->IsRoadSuccessorConnection())
		{
			RoadConnection = LaneConnection->GetOwnedRoadSplineChecked()->GetSuccessorConnection();
		}
		else if (LaneConnection->IsRoadPredecessorConnection())
		{
			RoadConnection = LaneConnection->GetOwnedRoadSplineChecked()->GetPredecessorConnection();
		}

		if (RoadConnection == this)
		{
			if (bLog) UE_LOG(LogMetaRoad, Warning, TEXT("URoadConnection::CanConnectTo(); Detected heap connection"));
			return false;
		}

		if (RoadConnection && RoadConnection->IsConnected())
		{
			const ULaneConnection* OuterLaneConnection2 = RoadConnection->OuterLaneConnection.Get();
			if (OuterLaneConnection2->IsRoadPredecessorConnection())
			{
				RoadConnection = OuterLaneConnection2->GetOwnedRoadSplineChecked()->GetPredecessorConnection();
			}
			else if (OuterLaneConnection2->IsRoadSuccessorConnection())
			{
				RoadConnection = OuterLaneConnection2->GetOwnedRoadSplineChecked()->GetSuccessorConnection();
			}
		}

		if (RoadConnection == this)
		{
			if (bLog) UE_LOG(LogMetaRoad, Warning, TEXT("URoadConnection::CanConnectTo(); Detected heap connection"));
			return false;
		}

		if (RoadConnection)
		{
			LaneConnection = RoadConnection->GetOuterConnection();
		}
		else
		{
			break;
		}

		if (LaneConnection == InOuterLaneConnection)
		{
			checkf(false, TEXT("Detected loop connection for %s connection"), *InOuterLaneConnection->GetName());
			return false;
		}
	}

	return true;
}

void URoadConnection::BeginDestroy()
{
	Super::BeginDestroy();
	Disconnect();
}

void URoadConnection::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);

	if (Ar.IsLoading())
	{
		
	}
}

void URoadConnection::PostLoad()
{
	Super::PostLoad();

	//InitConnection();
}

void URoadConnection::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
{
	Super::ExportCustomProperties(Out, Indent);
}

void URoadConnection::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
{
	Super::ImportCustomProperties(SourceText, Warn);
}

void URoadConnection::PreDuplicate(FObjectDuplicationParameters& DupParams)
{
	Super::PreDuplicate(DupParams);
}

/*
void URoadConnection::PostInitProperties()
{
	Super::PostInitProperties();
}
*/


//----------------------------------------------------------------------------------------
ULaneConnection::ULaneConnection(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

const FRoadLane& ULaneConnection::GetOwnedRoadLane() const
{
	return OwnedRoadSpline->GetLaneSection(SectionIndex).GetLaneByIndex(LaneIndex);
}

FRoadLane& ULaneConnection::GetOwnedRoadLane()
{
	return OwnedRoadSpline->GetLaneSection(SectionIndex).GetLaneByIndex(LaneIndex);
}

bool ULaneConnection::IsConnectionValid() const 
{ 
	if (!OwnedRoadSpline.IsValid())
	{
		return false;
	}

	FRoadLane* OwnedlLane = OwnedRoadSpline->GetRoadLane(SectionIndex, LaneIndex);
	if (!OwnedlLane)
	{
		return false;
	}

	if (!OwnedlLane->IsLaneValid())
	{
		return false;
	}

	if (OwnedlLane->PredecessorConnection != this && OwnedlLane->SuccessorConnection != this)
	{
		return false;
	}

	return true;
}

bool ULaneConnection::IsConnected() const
{
	for (auto& It : OuterRoadConnections)
	{
		if (It.IsValid() && It->OuterLaneConnection.LoadSynchronous() == this)
		{
			return true;
		}
	}
	return false;
}
/*
bool ULaneConnection::ConnectTo(URoadConnection* InRoadConnection)
{
	check(IsConnectionValid());
	check(IsValid(InRoadConnection));

	RoadConnections.Add(InRoadConnection);
	InRoadConnection->LaneConnection = this;
	return true;
}
*/

void ULaneConnection::DisconnectAll()
{
	Modify();

	for (auto& It : OuterRoadConnections)
	{
		if (It.IsValid())
		{
			if (It->OuterLaneConnection == this)
			{
				It->Modify();
				It->OuterLaneConnection = nullptr;
			}
		}
	}
	OuterRoadConnections.Reset();
}

const FTransform ULaneConnection::EvalTransform(double Alpha, ESplineCoordinateSpace::Type Space) const
{
	check(IsConnectionValid());

	auto& Lane = GetOwnedRoadLane();
	auto& Section = OwnedRoadSpline->GetLaneSection(SectionIndex);

	const double SOffest = EvalSOffset();
	const double SParam = OwnedRoadSpline->GetInputKeyValueAtDistanceAlongSpline(SOffest);
	const FTransform Transform0 = Lane.IsForwardLane()
		? OwnedRoadSpline->GetTransformAtSplineInputKey(SParam, Space)
		: OwnedRoadSpline->GetBackwardTransformAtSplineInputKey(SParam, Space);

	FTransform Transform = Transform0;
	const double ROffset = Section.EvalLaneROffset(LaneIndex, SOffest, Alpha) + OwnedRoadSpline->EvalROffset(SOffest);
	const FVector RVector = OwnedRoadSpline->GetRightVectorAtSplineInputKey(SParam, Space);
	Transform.SetLocation(Transform.GetLocation() + RVector * ROffset);
	return Transform;
}

double ULaneConnection::EvalSOffset() const
{
	check(IsConnectionValid());

	// A reversed lane swaps which spline end its predecessor/successor sit at.
	auto& Lane = GetOwnedRoadLane();
	if (Lane.IsForwardLane())
	{
		return IsSuccessorConnection() ? Lane.GetEndOffset() : Lane.GetStartOffset();
	}
	return IsSuccessorConnection() ? Lane.GetStartOffset() : Lane.GetEndOffset();
}

void ULaneConnection::SetTransformToOuter()
{
	check(IsConnectionValid());

	const FTransform Transform = EvalTransform(0.0, ESplineCoordinateSpace::World);
	for (auto& Connection : OuterRoadConnections)
	{
		if (Connection.IsValid())
		{
			Connection->SetTransform(Transform, true, ESplineCoordinateSpace::World);
		}
	}
}

bool ULaneConnection::CanTransform() const
{
	return IsRoadSuccessorConnection() || IsRoadPredecessorConnection();
}

bool ULaneConnection::SetTransform(const FTransform& Transform, bool bUpdateSpline, ESplineCoordinateSpace::Type Space)
{
	check(IsConnectionValid());

	auto& OwnedLane = GetOwnedRoadLane();

	URoadConnection* RoadConnection = nullptr;;

	if (IsRoadSuccessorConnection())
	{
		RoadConnection = OwnedRoadSpline->GetSuccessorConnection();
	}
	else if (IsRoadPredecessorConnection())
	{
		RoadConnection = OwnedRoadSpline->GetPredecessorConnection();
	}

	if (IsValid(RoadConnection))
	{
		FTransform NewTransform = Transform;
		if (!OwnedLane.IsForwardLane())
		{
			NewTransform.SetRotation(MetaRoad::InvertRotation(NewTransform.GetRotation()));
		}

		const double SOffset = (IsSuccessorConnection() ^ (!OwnedLane.IsForwardLane())) ? OwnedRoadSpline->GetSplineLength() : 0;
		const double ROffset = OwnedLane.GetStartSection().EvalLaneROffset(OwnedLane.GetLaneIndex(), SOffset, 0.0) + OwnedRoadSpline->EvalROffset(SOffset);
		const FVector RVector = NewTransform.GetRotation().GetRightVector();
		
		NewTransform.SetLocation(NewTransform.GetLocation() - RVector * ROffset);
		return RoadConnection->SetTransform(NewTransform, bUpdateSpline, Space);
	}

	return false;
}

bool ULaneConnection::IsSuccessorConnection() const
{
	return GetOwnedRoadLane().SuccessorConnection == this;
}

inline bool ULaneConnection::IsRoadSuccessorConnection() const
{
	auto & Lane = GetOwnedRoadLane();
	if (Lane.GetEndSectionIndex() == GetOwnedRoadSplineChecked()->GetLaneSectionsNum() - 1)
	{
		return IsSuccessorConnection() ^ (!Lane.IsForwardLane());
	}
	return false;
}

inline bool ULaneConnection::IsRoadPredecessorConnection() const
{
	auto & Lane = GetOwnedRoadLane();
	if (Lane.GetStartSectionIndex() == 0)
	{
		return !IsSuccessorConnection() ^ (!Lane.IsForwardLane());
	}
	return false;
}

const FGuid& ULaneConnection::GetAndUpdateGuid()
{
	if (GuidFrameCounter != GFrameCounter || !Guid.IsValid())
	{
		GuidFrameCounter = GFrameCounter;
		Guid = FGuid::NewGuid();
	}
	return Guid;
}


void ULaneConnection::BeginDestroy()
{
	Super::BeginDestroy();

	if (IsConnectionValid())
	{
		DisconnectAll();
	}
}

void ULaneConnection::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
}

void ULaneConnection::PostEditImport()
{
	Super::PostEditImport();

	OuterRoadConnections.Reset();
}

void ULaneConnection::ExportCustomProperties(FOutputDevice& Out, uint32 Indent)
{
	Super::ExportCustomProperties(Out, Indent);
}

void ULaneConnection::ImportCustomProperties(const TCHAR* SourceText, FFeedbackContext* Warn)
{
	Super::ImportCustomProperties(SourceText, Warn);
}

void ULaneConnection::PreDuplicate(FObjectDuplicationParameters& DupParams)
{
	Super::PreDuplicate(DupParams);
}
