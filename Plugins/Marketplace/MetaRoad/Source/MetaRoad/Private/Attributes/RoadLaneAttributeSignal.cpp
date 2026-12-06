/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "Attributes/RoadLaneAttributeSignal.h"
#include "Components/MetaTrafficController.h"
#include "Components/RoadSplineComponent.h"
#include "GameFramework/Actor.h"

#if WITH_EDITOR
#include "Utils/DrawUtils.h"
#include "ScopedTransaction.h"
#include "Editor.h"
#include "SceneManagement.h"
#include "SceneView.h"
#include "CanvasTypes.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Materials/Material.h" // GEngine->VertexColorMaterial->GetRenderProxy()
#include "Engine/Engine.h" // GEngine (do not rely on Editor.h pulling it transitively)
#endif

namespace MetaRoad
{
	namespace SignalLocal
	{
		// Visits signal keys of one lane-attribute map. Returns false when the visitor stopped.
		template<typename VisitorType>
		bool VisitLaneSignals(int SectionIndex, int LaneIndex, TMap<TSoftClassPtr<URoadLaneAttributeDescriptor>, FRoadLaneAttribute>& Attributes, VisitorType&& Visitor)
		{
			for (auto& Pair : Attributes)
			{
				FRoadLaneAttribute& Attribute = Pair.Value;
				if (!Attribute.IsChildOf<FRoadLaneAttributeValueSignal>())
				{
					continue;
				}
				for (int KeyIndex = 0; KeyIndex < Attribute.Keys.Num(); ++KeyIndex)
				{
					FRoadLaneAttributeValueSignal* Signal = Attribute.Keys[KeyIndex].GetValuePtr<FRoadLaneAttributeValueSignal>();
					if (Signal && !Visitor(SectionIndex, LaneIndex, Attribute, KeyIndex, *Signal))
					{
						return false;
					}
				}
			}
			return true;
		}
	}

	void ForEachSignalKey(URoadSplineComponent& Spline,
		TFunctionRef<bool(int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)> Visitor)
	{
		TArray<FRoadLaneSection>& Sections = Spline.GetLaneSections();
		for (int SectionIndex = 0; SectionIndex < Sections.Num(); ++SectionIndex)
		{
			FRoadLaneSection& Section = Sections[SectionIndex];
			for (int i = 0; i < Section.Left.Num(); ++i)
			{
				if (!SignalLocal::VisitLaneSignals(SectionIndex, -(i + 1), Section.Left[i].Attributes, Visitor))
				{
					return;
				}
			}
			for (int i = 0; i < Section.Right.Num(); ++i)
			{
				if (!SignalLocal::VisitLaneSignals(SectionIndex, i + 1, Section.Right[i].Attributes, Visitor))
				{
					return;
				}
			}
		}
	}

	void ForEachSignalKey(AActor& RoadActor,
		TFunctionRef<bool(URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)> Visitor)
	{
		TInlineComponentArray<URoadSplineComponent*> Splines(&RoadActor);
		for (URoadSplineComponent* Spline : Splines)
		{
			bool bContinue = true;
			ForEachSignalKey(*Spline, [&](int SectionIndex, int LaneIndex, FRoadLaneAttribute& Attribute, int KeyIndex, FRoadLaneAttributeValueSignal& Signal)
			{
				bContinue = Visitor(*Spline, SectionIndex, LaneIndex, Attribute, KeyIndex, Signal);
				return bContinue;
			});
			if (!bContinue)
			{
				return;
			}
		}
	}

	int DeduplicateSignalIds(URoadSplineComponent& Spline)
	{
		AActor* Owner = Spline.GetOwner();
		if (!Owner)
		{
			return 0;
		}

		// Ids owned by the OTHER components of the actor - those always keep their identity.
		TSet<FGuid> TakenIds;
		ForEachSignalKey(*Owner, [&](URoadSplineComponent& OtherSpline, int, int, FRoadLaneAttribute&, int, FRoadLaneAttributeValueSignal& Signal)
		{
			if (&OtherSpline != &Spline && Signal.SignalId.IsValid())
			{
				TakenIds.Add(Signal.SignalId);
			}
			return true;
		});

		int NumReassigned = 0;
		ForEachSignalKey(Spline, [&](int, int, FRoadLaneAttribute&, int, FRoadLaneAttributeValueSignal& Signal)
		{
			if (!Signal.SignalId.IsValid() || TakenIds.Contains(Signal.SignalId))
			{
				Signal.SignalId = FGuid::NewGuid();
				++NumReassigned;
			}
			TakenIds.Add(Signal.SignalId);
			return true;
		});
		return NumReassigned;
	}

	FString SignalStateToBulbString(EMetaTrafficSignalKind Kind, EMetaTrafficSignalState State)
	{
		// Bulb order is top to bottom (OpenSCENARIO/esmini convention).
		if (Kind == EMetaTrafficSignalKind::PedestrianLight)
		{
			// red;green
			switch (State)
			{
			case EMetaTrafficSignalState::Green:  return TEXT("off;on");
			case EMetaTrafficSignalState::Off:    return TEXT("off;off");
			default:                              return TEXT("on;off");
			}
		}

		// red;yellow;green
		switch (State)
		{
		case EMetaTrafficSignalState::Red:       return TEXT("on;off;off");
		case EMetaTrafficSignalState::RedYellow: return TEXT("on;on;off");
		case EMetaTrafficSignalState::Yellow:    return TEXT("off;on;off");
		case EMetaTrafficSignalState::Green:     return TEXT("off;off;on");
		case EMetaTrafficSignalState::Off:
		default:                                 return TEXT("off;off;off");
		}
	}
}

FString FRoadLaneAttributeValueSignal::GetEffectiveCountry() const
{
	return Country.IsEmpty() ? TEXT("OpenDRIVE") : Country;
}

FString FRoadLaneAttributeValueSignal::GetEffectiveType() const
{
	if (!Type.IsEmpty())
	{
		return Type;
	}
	return Kind == EMetaTrafficSignalKind::PedestrianLight ? TEXT("1000002") : TEXT("1000001");
}

FString FRoadLaneAttributeValueSignal::GetEffectiveSubType() const
{
	return SubType.IsEmpty() ? TEXT("-1") : SubType;
}

void URoadLaneAttributeSignalDescriptor::InitializeNewKey(FRoadLaneAttributeKey& Key) const
{
	if (FRoadLaneAttributeValueSignal* Signal = Key.GetValuePtr<FRoadLaneAttributeValueSignal>())
	{
		Signal->SignalId = FGuid::NewGuid();
	}
}

#if WITH_EDITOR

#define LOCTEXT_NAMESPACE "RoadLaneAttributeSignal"

namespace MetaRoad
{
	FColor GetSignalStateColor(EMetaTrafficSignalState State)
	{
		switch (State)
		{
		case EMetaTrafficSignalState::Green:     return FColor(40, 220, 60);
		case EMetaTrafficSignalState::Yellow:    return FColor(255, 200, 0);
		case EMetaTrafficSignalState::RedYellow: return FColor(255, 120, 0);
		case EMetaTrafficSignalState::Red:       return FColor(230, 40, 40);
		case EMetaTrafficSignalState::Off:
		default:                                 return FColor(128, 128, 128);
		}
	}

	bool GetSignalWorldPose(const URoadSplineComponent& Spline, int SectionIndex, int LaneIndex, int KeyIndex, FVector& OutBase, FVector& OutHead)
	{
		if (!Spline.GetLaneSections().IsValidIndex(SectionIndex))
		{
			return false;
		}
		const FRoadLaneSection& Section = Spline.GetLaneSections()[SectionIndex];
		if (!Section.CheckLaneIndex(LaneIndex))
		{
			return false;
		}
		const FRoadLane& Lane = Section.GetLaneByIndex(LaneIndex);

		for (const auto& Pair : Lane.Attributes)
		{
			const FRoadLaneAttribute& Attribute = Pair.Value;
			if (!Attribute.IsChildOf<FRoadLaneAttributeValueSignal>() || !Attribute.Keys.IsValidIndex(KeyIndex))
			{
				continue;
			}
			const FRoadLaneAttributeKey& Key = Attribute.Keys[KeyIndex];
			const FRoadLaneAttributeValueSignal* Signal = Key.GetValuePtr<FRoadLaneAttributeValueSignal>();
			if (!Signal)
			{
				continue;
			}
			const double AbsS = Lane.GetStartOffset() + Key.SOffset;
			const FRoadPosition Pose = Spline.EvalAttributeAnchorPosition(SectionIndex, LaneIndex, AbsS, *Signal, ESplineCoordinateSpace::World);
			OutBase = Pose.Location;
			OutHead = Pose.Location + Pose.Quat.RotateVector(FVector::UpVector) * Signal->ZOffset;
			return true;
		}
		return false;
	}
}

namespace SignalVisLocal
{
	// Chord tolerance / segmentation of the lane association polyline [cm]
	constexpr double PolylineMaxSquareDistance = 25.0;
	constexpr double PolylineMinSegmentLength = 50.0;
	constexpr float LinkThicknessAccented = 4.0f;
	constexpr float LinkThicknessOther = 1.5f;
	constexpr double ArrowLength = 80.0;

	// Head = the traffic-light "bulb": screen-constant disc radius [px] + world fallback [cm].
	constexpr float HeadPixelRadius = 10.0f;
	constexpr float HeadPixelRadiusSelected = 16.0f;
	constexpr double HeadFallbackWorldRadius = 30.0;
	constexpr int32 HeadDiscNumSides = 16;

	// Linked to a non-accented (unselected, one of several) controller
	const FColor OtherControllerColor(100, 110, 140);


	FText GetControllerLabel(const UMetaTrafficController& Controller)
	{
		return Controller.DisplayName.IsEmpty() ? FText::FromName(Controller.GetFName()) : FText::FromString(Controller.DisplayName);
	}

	UMetaTrafficController* FindOwnerController(const URoadSplineComponent& Spline, const FGuid& SignalId)
	{
		const AActor* Owner = Spline.GetOwner();
		if (!Owner || !SignalId.IsValid())
		{
			return nullptr;
		}
		TInlineComponentArray<UMetaTrafficController*> Controllers(Owner);
		for (UMetaTrafficController* Controller : Controllers)
		{
			if (Controller->FindSignalLinkIndex(SignalId) != INDEX_NONE)
			{
				return Controller;
			}
		}
		return nullptr;
	}

	// Accent rule: a controller draws with full state colors when it is selected in the
	// editor or is the actor's only controller; others are dimmed. (Replaces the old
	// "active controller from the Details bridge" rule - IsSelected() is CDO-reachable.)
	bool IsControllerAccented(const UMetaTrafficController& Controller)
	{
		if (Controller.IsSelected())
		{
			return true;
		}
		const AActor* Owner = Controller.GetOwner();
		if (!Owner)
		{
			return false;
		}
		TInlineComponentArray<UMetaTrafficController*> All(Owner);
		return All.Num() == 1;
	}

	int32 GetPreviewPhaseIndex(const UMetaTrafficController& Controller)
	{
		return FMath::Clamp(Controller.EditorPreviewPhaseIndex, 0, FMath::Max(0, Controller.Phases.Num() - 1));
	}
}

void URoadLaneAttributeSignalDescriptor::Draw(const FAttributeDrawParams& Params) const
{
	const FRoadLaneAttribute* Attribute = Params.Attribute;
	if (!Attribute || !Attribute->Keys.IsValidIndex(Params.AttributeIndex))
	{
		return;
	}
	const FRoadLaneAttributeKey& Key = Attribute->Keys[Params.AttributeIndex];
	const FRoadLaneAttributeValueSignal* Signal = Key.GetValuePtr<FRoadLaneAttributeValueSignal>();
	if (!Signal)
	{
		Super::Draw(Params);
		return;
	}

	const URoadSplineComponent& Spline = *Params.Spline;
	if (!Spline.GetLaneSections().IsValidIndex(Params.SectionIndex))
	{
		return;
	}
	const FRoadLaneSection& Section = Spline.GetLaneSections()[Params.SectionIndex];
	if (!Section.CheckLaneIndex(Params.LaneIndex))
	{
		return;
	}
	const FRoadLane& Lane = Section.GetLaneByIndex(Params.LaneIndex);

	FVector Base, Head;
	if (!MetaRoad::GetSignalWorldPose(Spline, Params.SectionIndex, Params.LaneIndex, Params.AttributeIndex, Base, Head))
	{
		return;
	}

	// Color: owner's state in its previewed phase; dim for non-accented owners; neutral when unlinked.
	UMetaTrafficController* Owner = SignalVisLocal::FindOwnerController(Spline, Signal->SignalId);
	const bool bAccented = Owner && SignalVisLocal::IsControllerAccented(*Owner);
	FColor Color = FMetaRoadColors::EmptyColor;
	if (Owner)
	{
		Color = bAccented
			? MetaRoad::GetSignalStateColor(Owner->GetSignalStateInPhase(SignalVisLocal::GetPreviewPhaseIndex(*Owner), Owner->FindSignalLinkIndex(Signal->SignalId)))
			: SignalVisLocal::OtherControllerColor;
	}

	const bool bSelected = Params.bIsAttributeSelected;
	FPrimitiveDrawInterface* PDI = Params.PDI;

	// Lane association line first: it belongs to the host's SEGMENT proxy - all key-handle
	// primitives must come after the SetKeyHitProxy switch. Drawn for EVERY signal (an
	// unlinked one shows the neutral-colored guide of the lane it would control).
	{
		// Segment = this key's validity range in TRAFFIC direction (GetRange(true): forward
		// lanes = [key S, next key S] with lane-end fallback; reverse lanes mirror toward
		// decreasing S). bForward only picks which polyline end carries the arrowhead.
		const bool bForward = Lane.IsForwardLane();
		const auto [S0, S1] = Params.GetRange(/*bInTrafficDirection*/ true);

		if (S1 - S0 >= UE_KINDA_SMALL_NUMBER)
		{
			TArray<FRoadPosition> Points;
			Spline.ConvertSplineToPolyline(
				[&](double S, ESplineCoordinateSpace::Type Space) { return Spline.GetRoadPosition(Params.SectionIndex, Params.LaneIndex, 0.5, S, Space); },
				ESplineCoordinateSpace::World,
				SignalVisLocal::PolylineMaxSquareDistance, SignalVisLocal::PolylineMinSegmentLength,
				S0, S1, {}, false, Points);

			if (Points.Num() >= 2)
			{
				// Selected key highlights its guide line (same convention as the base
				// attribute segment); the pole head keeps the state color + selection ring.
				const FColor LineColor = bSelected ? FMetaRoadColors::SelectedColor : Color;
				const float Thickness = (bAccented || bSelected) ? SignalVisLocal::LinkThicknessAccented : SignalVisLocal::LinkThicknessOther;
				for (int32 i = 0; i < Points.Num() - 1; ++i)
				{
					PDI->DrawLine(Points[i].Location, Points[i + 1].Location, LineColor, SDPG_Foreground, Thickness, 0.0f, true);
				}

				const FVector Tip = bForward ? Points.Last().Location : Points[0].Location;
				const FVector Prev = bForward ? Points[Points.Num() - 2].Location : Points[1].Location;
				const FVector Dir = (Tip - Prev).GetSafeNormal();
				if (!Dir.IsNearlyZero())
				{
					const FVector SideDir = FVector::CrossProduct(Dir, FVector::UpVector).GetSafeNormal();
					const FVector Back = Tip - Dir * SignalVisLocal::ArrowLength;
					PDI->DrawLine(Tip, Back + SideDir * SignalVisLocal::ArrowLength * 0.5, LineColor, SDPG_Foreground, Thickness, 0.0f, true);
					PDI->DrawLine(Tip, Back - SideDir * SignalVisLocal::ArrowLength * 0.5, LineColor, SDPG_Foreground, Thickness, 0.0f, true);
				}
			}
		}
	}

	// Key handle: the STANDARD grab point at the anchor first (it applies the selected-lane
	// gate and switches the hit proxy), then the pole marker on top of it.
	DrawStandardKeyHandle(Params, Color);

	//PDI->DrawPoint(Base, Color, 6.0f, SDPG_Foreground);
	PDI->DrawLine(Base, Head, Color, SDPG_Foreground, 0.0f, 0.0f, true);

	// Head = the traffic-light "bulb": a camera-facing disc with a constant screen-space
	// radius. The disc mesh carries no hit proxy, so a point of the same screen size is
	// drawn underneath to keep the head clickable (it is also the null-View fallback look).
	const float HeadPixelRadius = bSelected ? SignalVisLocal::HeadPixelRadiusSelected : SignalVisLocal::HeadPixelRadius;
	//PDI->DrawPoint(Head, Color, HeadPixelRadius * 2.0f, SDPG_Foreground);
	// Host-provided editor UI material (UMetaRoadEditorSettings::UIVertexColorMaterial - the same
	// one the Create tools' discs use). GEngine->VertexColorMaterial does not render here.
	UMaterialInterface* DiscMaterial = Params.UIVertexColorMaterial;
	if (!DiscMaterial && GEngine)
	{
		DiscMaterial = GEngine->VertexColorMaterial;
	}
	if (DiscMaterial)
	{
		DrawUtils::DrawScreenSizedDisc(PDI, Params.View, Head, Color, HeadPixelRadius,
			SignalVisLocal::HeadFallbackWorldRadius, SignalVisLocal::HeadDiscNumSides,
			DiscMaterial->GetRenderProxy(), SDPG_Foreground);
	}
}

void URoadLaneAttributeSignalDescriptor::DrawHUD(const FAttributeHUDParams& Params) const
{
	if (!Params.View || !Params.Canvas)
	{
		return;
	}
	const FRoadLaneAttributeKey* Key = Params.Key.GetKey();
	const FRoadLaneAttributeValueSignal* Signal = Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
	if (!Signal)
	{
		return;
	}

	FVector Base, Head;
	if (!MetaRoad::GetSignalWorldPose(*Params.Key.Spline, Params.Key.SectionIndex, Params.Key.LaneIndex, Params.Key.KeyIndex, Base, Head))
	{
		return;
	}

	const FVector4 Projected = Params.View->WorldToScreen(Head);
	if (Projected.W <= 0.0)
	{
		return;
	}
	FVector2D Pixel;
	if (!Params.View->ScreenToPixel(Projected, Pixel))
	{
		return;
	}

	const UMetaTrafficController* Owner = SignalVisLocal::FindOwnerController(*Params.Key.Spline, Signal->SignalId);
	const FText Label = Owner
		? FText::Format(LOCTEXT("SignalHudLinked", "Signal — {0}"), SignalVisLocal::GetControllerLabel(*Owner))
		: LOCTEXT("SignalHudUnlinked", "Signal — unlinked");

	const double DPIScale = FMath::Max(Params.Canvas->GetDPIScale(), 0.01f);
	Params.Canvas->DrawShadowedString(Pixel.X / DPIScale + 12.0, Pixel.Y / DPIScale - 24.0, *Label.ToString(), GEngine->GetSmallFont(), FMetaRoadColors::SelectedColor);
}

void URoadLaneAttributeSignalDescriptor::GenerateContextMenuSections(FMenuBuilder& InMenuBuilder, const FAttributeKeyRef& KeyRef) const
{
	const FRoadLaneAttributeKey* Key = KeyRef.GetKey();
	const FRoadLaneAttributeValueSignal* Signal = Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
	if (!Signal || !KeyRef.Spline)
	{
		return;
	}

	AActor* Owner = KeyRef.Spline->GetOwner();
	UMetaTrafficController* LinkOwner = SignalVisLocal::FindOwnerController(*KeyRef.Spline, Signal->SignalId);

	// Capture a weak, index-based address: the menu executes later, the layout may have moved.
	struct FCapturedKey
	{
		TWeakObjectPtr<URoadSplineComponent> Spline;
		TSubclassOf<URoadLaneAttributeDescriptor> Descriptor;
		int SectionIndex, LaneIndex, KeyIndex;

		FAttributeKeyRef Resolve() const
		{
			FAttributeKeyRef Ref;
			Ref.Spline = Spline.Get();
			Ref.Descriptor = Descriptor;
			Ref.SectionIndex = SectionIndex;
			Ref.LaneIndex = LaneIndex;
			Ref.KeyIndex = KeyIndex;
			return Ref;
		}
	};
	const FCapturedKey Captured{ KeyRef.Spline, KeyRef.Descriptor, KeyRef.SectionIndex, KeyRef.LaneIndex, KeyRef.KeyIndex };

	InMenuBuilder.BeginSection(TEXT("MetaTrafficSignal"), LOCTEXT("SignalSection", "Traffic Signal"));

	if (!LinkOwner)
	{
		TInlineComponentArray<UMetaTrafficController*> Controllers(Owner);
		if (Controllers.Num() == 0)
		{
			InMenuBuilder.AddMenuEntry(
				LOCTEXT("NoControllers", "No Traffic Controller on actor"),
				LOCTEXT("NoControllersTooltip", "Add a Meta Traffic Controller component to the AMetaRoad actor to link signals."),
				FSlateIcon(),
				FUIAction(FExecuteAction(), FCanExecuteAction::CreateLambda([]() { return false; })));
		}
		for (UMetaTrafficController* Controller : Controllers)
		{
			InMenuBuilder.AddMenuEntry(
				FText::Format(LOCTEXT("LinkTo", "Link to {0}"), SignalVisLocal::GetControllerLabel(*Controller)),
				LOCTEXT("LinkToTooltip", "Add this signal to the controller. The association line runs along the lane in traffic direction."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([Captured, WeakController = TWeakObjectPtr<UMetaTrafficController>(Controller)]()
				{
					LinkSignalAction(Captured.Resolve(), WeakController.Get());
				})));
		}
	}
	else
	{
		InMenuBuilder.AddMenuEntry(
			FText::Format(LOCTEXT("UnlinkFrom", "Unlink from {0}"), SignalVisLocal::GetControllerLabel(*LinkOwner)),
			LOCTEXT("UnlinkTooltip", "Remove this signal from the controller."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([Captured, WeakController = TWeakObjectPtr<UMetaTrafficController>(LinkOwner)]()
			{
				UnlinkSignalAction(Captured.Resolve(), WeakController.Get());
			})));

		const int32 PhaseIndex = SignalVisLocal::GetPreviewPhaseIndex(*LinkOwner);
		const FText PhaseName = LinkOwner->Phases.IsValidIndex(PhaseIndex)
			? FText::FromString(LinkOwner->Phases[PhaseIndex].Name)
			: LOCTEXT("NoPhase", "<no phases>");

		InMenuBuilder.AddSubMenu(
			FText::Format(LOCTEXT("SetStateInPhase", "Set State in Phase '{0}'"), PhaseName),
			LOCTEXT("SetStateTooltip", "State of this signal in the phase previewed in the viewport (Details phase list)."),
			FNewMenuDelegate::CreateLambda([Captured, WeakController = TWeakObjectPtr<UMetaTrafficController>(LinkOwner), PhaseIndex, SignalId = Signal->SignalId](FMenuBuilder& SubMenu)
			{
				const UEnum* StateEnum = StaticEnum<EMetaTrafficSignalState>();
				for (int32 EnumIndex = 0; EnumIndex < StateEnum->NumEnums() - 1; ++EnumIndex)
				{
					const EMetaTrafficSignalState State = static_cast<EMetaTrafficSignalState>(StateEnum->GetValueByIndex(EnumIndex));
					SubMenu.AddMenuEntry(
						StateEnum->GetDisplayNameTextByIndex(EnumIndex),
						FText::GetEmpty(),
						FSlateIcon(),
						FUIAction(
							FExecuteAction::CreateLambda([Captured, WeakController, State]()
							{
								SetSignalStateAction(Captured.Resolve(), WeakController.Get(), State);
							}),
							FCanExecuteAction::CreateLambda([WeakController, PhaseIndex]()
							{
								const UMetaTrafficController* Controller = WeakController.Get();
								return Controller && Controller->Phases.IsValidIndex(PhaseIndex);
							}),
							FIsActionChecked::CreateLambda([WeakController, PhaseIndex, SignalId, State]()
							{
								const UMetaTrafficController* Controller = WeakController.Get();
								return Controller && Controller->GetSignalStateInPhase(PhaseIndex, Controller->FindSignalLinkIndex(SignalId)) == State;
							})),
						NAME_None,
						EUserInterfaceActionType::RadioButton);
				}
			}));
	}

	InMenuBuilder.EndSection();
}

void URoadLaneAttributeSignalDescriptor::LinkSignalAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller)
{
	FRoadLaneAttributeKey* Key = KeyRef.GetKey();
	FRoadLaneAttributeValueSignal* Signal = Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
	if (!Signal || !Controller || !KeyRef.Spline)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("LinkSignal", "Link Traffic Signal"));

	// Ensure a valid id, unique across the actor's OTHER signal keys (template-created keys
	// arrive with a zero guid; duplicated keys carry a verbatim copy).
	bool bNeedsFreshId = !Signal->SignalId.IsValid();
	if (!bNeedsFreshId && KeyRef.Spline->GetOwner())
	{
		MetaRoad::ForEachSignalKey(*KeyRef.Spline->GetOwner(), [&](URoadSplineComponent&, int, int, FRoadLaneAttribute&, int, FRoadLaneAttributeValueSignal& Other)
		{
			if (&Other != Signal && Other.SignalId == Signal->SignalId)
			{
				bNeedsFreshId = true;
				return false;
			}
			return true;
		});
	}
	if (bNeedsFreshId)
	{
		KeyRef.Spline->Modify();
		Signal->SignalId = FGuid::NewGuid();
	}

	Controller->Modify();
	Controller->AddSignalLink(Signal->SignalId, KeyRef.Spline);

	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(true);
	}
}

void URoadLaneAttributeSignalDescriptor::UnlinkSignalAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller)
{
	const FRoadLaneAttributeKey* Key = KeyRef.GetKey();
	const FRoadLaneAttributeValueSignal* Signal = Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
	if (!Signal || !Controller)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("UnlinkSignal", "Unlink Traffic Signal"));
	Controller->Modify();
	Controller->RemoveSignalLink(Signal->SignalId);

	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(true);
	}
}

void URoadLaneAttributeSignalDescriptor::SetSignalStateAction(const FAttributeKeyRef& KeyRef, UMetaTrafficController* Controller, EMetaTrafficSignalState State)
{
	const FRoadLaneAttributeKey* Key = KeyRef.GetKey();
	const FRoadLaneAttributeValueSignal* Signal = Key ? Key->GetValuePtr<FRoadLaneAttributeValueSignal>() : nullptr;
	if (!Signal || !Controller)
	{
		return;
	}

	const int32 PhaseIndex = SignalVisLocal::GetPreviewPhaseIndex(*Controller);
	const int32 LinkIndex = Controller->FindSignalLinkIndex(Signal->SignalId);
	if (!Controller->Phases.IsValidIndex(PhaseIndex) || LinkIndex == INDEX_NONE)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("SetSignalState", "Set Signal State"));
	Controller->Modify();
	Controller->SetSignalStateInPhase(PhaseIndex, LinkIndex, State);

	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(true);
	}
}

bool URoadLaneAttributeSignalDescriptor::CanBeAddedTo(const URoadSplineComponent* Spline, int SectionIndex, int LaneIndex) const
{
	if (LaneIndex == MetaRoad::ZeroLaneIndex)
	{
		return false;
	}
	return Super::CanBeAddedTo(Spline, SectionIndex, LaneIndex);
}

#undef LOCTEXT_NAMESPACE

#endif
