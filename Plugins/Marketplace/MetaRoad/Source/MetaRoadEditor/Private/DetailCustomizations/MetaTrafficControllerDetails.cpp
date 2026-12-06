/*
 * Copyright (c) 2026 Ivan Zhukov. All Rights Reserved.
 * Email: ivzhuk7@gmail.com
 */

#include "MetaTrafficControllerDetails.h"
#include "Components/MetaTrafficController.h"
#include "Components/RoadSplineComponent.h"
#include "ComponentVisualizers/MetaTrafficControllerVisualizer.h"

#include "DetailLayoutBuilder.h"
#include "DetailCategoryBuilder.h"
#include "DetailWidgetRow.h"
#include "IPropertyUtilities.h"
#include "ScopedTransaction.h"
#include "Editor.h"
#include "UnrealEdGlobals.h"
#include "Editor/UnrealEdEngine.h"
#include "SEnumCombo.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "FMetaTrafficControllerDetails"

TSharedRef<IDetailCustomization> FMetaTrafficControllerDetails::MakeInstance()
{
	return MakeShareable(new FMetaTrafficControllerDetails);
}

FMetaTrafficControllerDetails::~FMetaTrafficControllerDetails()
{
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
	}
}

TSharedPtr<FMetaTrafficControllerVisualizer> FMetaTrafficControllerDetails::GetVisualizer() const
{
	if (!GUnrealEd)
	{
		return nullptr;
	}
	TSharedPtr<FComponentVisualizer> Visualizer = GUnrealEd->FindComponentVisualizer(UMetaTrafficController::StaticClass());
	return StaticCastSharedPtr<FMetaTrafficControllerVisualizer>(Visualizer);
}

void FMetaTrafficControllerDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	PropertyUtilities = DetailBuilder.GetPropertyUtilities();

	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);

	IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(TEXT("Traffic Controller"));

	if (Objects.Num() != 1)
	{
		Category.AddCustomRow(LOCTEXT("MultiSelectRow", "Phases"))
		.WholeRowContent()
		[
			SNew(STextBlock)
			.Text(LOCTEXT("MultiSelect", "Phase editing is not available for multi-selection."))
			.Font(IDetailLayoutBuilder::GetDetailFontItalic())
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];
		return;
	}

	Controller = Cast<UMetaTrafficController>(Objects[0].Get());
	UMetaTrafficController* Ctrl = GetController();
	if (!Ctrl)
	{
		return;
	}

	Ctrl->EnsurePhaseArraysSynced();

	// The component selected in the components tree becomes the visualizer's edited controller.
	if (TSharedPtr<FMetaTrafficControllerVisualizer> Visualizer = GetVisualizer())
	{
		Visualizer->SetActiveController(Ctrl);
	}

	Category.AddCustomRow(LOCTEXT("PhasesRow", "Phases"))
	.WholeRowContent()
	[
		BuildPhaseListWidget()
	];

	Category.AddCustomRow(LOCTEXT("SignalStatesRow", "Signal States"))
	.WholeRowContent()
	[
		BuildSignalStatesWidget()
	];

	// Prime the diff BEFORE the ticker starts, or the first tick force-refreshes in a loop
	// (every refresh builds a fresh customization instance).
	LastSignature = Ctrl->Phases.Num() * 1024 + Ctrl->Signals.Num();

	if (!TickerHandle.IsValid())
	{
		// CreateRaw is safe: the destructor always removes the ticker.
		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FMetaTrafficControllerDetails::TickRefresh), 0.25f);
	}
}

// ---------------------------------------------------------------------------
// Phase list
// ---------------------------------------------------------------------------

int32 FMetaTrafficControllerDetails::GetActivePhaseIndex() const
{
	const UMetaTrafficController* Ctrl = Controller.Get();
	if (!Ctrl)
	{
		return 0;
	}
	return FMath::Clamp(Ctrl->EditorPreviewPhaseIndex, 0, FMath::Max(0, Ctrl->Phases.Num() - 1));
}

TSharedRef<SWidget> FMetaTrafficControllerDetails::BuildPhaseListWidget()
{
	UMetaTrafficController* Ctrl = GetController();

	PhaseItems.Reset();
	for (int32 i = 0; i < Ctrl->Phases.Num(); ++i)
	{
		FPhaseItemPtr Item = MakeShared<FPhaseItem>();
		Item->PhaseIndex = i;
		PhaseItems.Add(Item);
	}

	PhaseListView = SNew(SListView<FPhaseItemPtr>)
		.ListItemsSource(&PhaseItems)
		.SelectionMode(ESelectionMode::Single)
		.OnSelectionChanged_Lambda([this](FPhaseItemPtr Item, ESelectInfo::Type SelectInfo)
		{
			if (Item.IsValid() && SelectInfo != ESelectInfo::Direct)
			{
				OnSelectPhase(Item->PhaseIndex);
			}
		})
		.OnGenerateRow_Lambda([this](FPhaseItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable) -> TSharedRef<ITableRow>
		{
			const int32 PhaseIndex = Item->PhaseIndex;

			return SNew(STableRow<FPhaseItemPtr>, OwnerTable)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth().VAlign(VAlign_Center).Padding(4.f, 1.f)
				[
					SNew(STextBlock)
					.Text(FText::AsNumber(PhaseIndex))
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				]
				+ SHorizontalBox::Slot()
				.FillWidth(1.f).VAlign(VAlign_Center).Padding(4.f, 1.f)
				[
					SNew(SEditableTextBox)
					.Text_Lambda([this, PhaseIndex]()
					{
						const UMetaTrafficController* Ctrl = Controller.Get();
						return (Ctrl && Ctrl->Phases.IsValidIndex(PhaseIndex)) ? FText::FromString(Ctrl->Phases[PhaseIndex].Name) : FText::GetEmpty();
					})
					.Font(IDetailLayoutBuilder::GetDetailFont())
					.OnTextCommitted_Lambda([this, PhaseIndex](const FText& NewText, ETextCommit::Type)
					{
						UMetaTrafficController* Ctrl = Controller.Get();
						if (Ctrl && Ctrl->Phases.IsValidIndex(PhaseIndex) && Ctrl->Phases[PhaseIndex].Name != NewText.ToString())
						{
							const FScopedTransaction Transaction(LOCTEXT("RenamePhase", "Rename Phase"));
							Ctrl->Modify();
							Ctrl->Phases[PhaseIndex].Name = NewText.ToString();
						}
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth().VAlign(VAlign_Center).Padding(4.f, 1.f)
				[
					SNew(SBox)
					.WidthOverride(70.f)
					[
						SNew(SSpinBox<double>)
						.MinValue(0.0)
						.Delta(0.5)
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.ToolTipText(LOCTEXT("PhaseDurationTooltip", "Phase duration [seconds]"))
						.Value_Lambda([this, PhaseIndex]()
						{
							const UMetaTrafficController* Ctrl = Controller.Get();
							return (Ctrl && Ctrl->Phases.IsValidIndex(PhaseIndex)) ? Ctrl->Phases[PhaseIndex].Duration : 0.0;
						})
						.OnValueCommitted_Lambda([this, PhaseIndex](double NewValue, ETextCommit::Type)
						{
							UMetaTrafficController* Ctrl = Controller.Get();
							if (Ctrl && Ctrl->Phases.IsValidIndex(PhaseIndex) && Ctrl->Phases[PhaseIndex].Duration != NewValue)
							{
								const FScopedTransaction Transaction(LOCTEXT("SetPhaseDuration", "Set Phase Duration"));
								Ctrl->Modify();
								Ctrl->Phases[PhaseIndex].Duration = NewValue;
							}
						})
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth().VAlign(VAlign_Center).Padding(2.f, 1.f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.ToolTipText(LOCTEXT("DeletePhaseTooltip", "Delete phase"))
					.OnClicked_Lambda([this, PhaseIndex]() -> FReply
					{
						OnDeletePhase(PhaseIndex);
						return FReply::Handled();
					})
					[
						SNew(SImage)
						.Image(FAppStyle::GetBrush("Icons.Delete"))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]
			];
		});

	// Mirror the visualizer's active phase into the initial list selection.
	const int32 ActivePhase = GetActivePhaseIndex();
	if (PhaseItems.IsValidIndex(ActivePhase))
	{
		PhaseListView->SetSelection(PhaseItems[ActivePhase], ESelectInfo::Direct);
	}

	return SNew(SVerticalBox)
	+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.FillWidth(1.f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("PhasesCaption", "Phases"))
			.Font(IDetailLayoutBuilder::GetDetailFontBold())
		]
		+ SHorizontalBox::Slot()
		.AutoWidth().Padding(2.f, 0.f)
		[
			SNew(SButton)
			.Text(LOCTEXT("AddPhase", "Add"))
			.ToolTipText(LOCTEXT("AddPhaseTooltip", "Append a phase (states copied from the last phase, all Red otherwise)"))
			.OnClicked_Lambda([this]() -> FReply { OnAddPhase(); return FReply::Handled(); })
		]
		+ SHorizontalBox::Slot()
		.AutoWidth().Padding(2.f, 0.f)
		[
			SNew(SButton)
			.Text(LOCTEXT("DuplicatePhase", "Duplicate"))
			.ToolTipText(LOCTEXT("DuplicatePhaseTooltip", "Duplicate the selected phase"))
			.OnClicked_Lambda([this]() -> FReply { OnDuplicatePhase(); return FReply::Handled(); })
		]
	]
	+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
	[
		PhaseItems.Num() > 0
			? StaticCastSharedRef<SWidget>(PhaseListView.ToSharedRef())
			: StaticCastSharedRef<SWidget>(
				SNew(STextBlock)
				.Text(LOCTEXT("NoPhases", "No phases. Click Add to create the first one."))
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground()))
	];
}

void FMetaTrafficControllerDetails::OnAddPhase()
{
	UMetaTrafficController* Ctrl = GetController();
	if (!Ctrl)
	{
		return;
	}
	int32 NewIndex = INDEX_NONE;
	{
		const FScopedTransaction Transaction(LOCTEXT("AddPhaseTx", "Add Phase"));
		Ctrl->Modify();
		NewIndex = Ctrl->AddPhase();
	}
	OnSelectPhase(NewIndex);
	RequestRefresh();
}

void FMetaTrafficControllerDetails::OnDuplicatePhase()
{
	UMetaTrafficController* Ctrl = GetController();
	if (!Ctrl || Ctrl->Phases.Num() == 0)
	{
		return;
	}
	int32 NewIndex = INDEX_NONE;
	{
		const FScopedTransaction Transaction(LOCTEXT("DuplicatePhaseTx", "Duplicate Phase"));
		Ctrl->Modify();
		NewIndex = Ctrl->DuplicatePhase(GetActivePhaseIndex());
	}
	if (NewIndex != INDEX_NONE)
	{
		OnSelectPhase(NewIndex);
	}
	RequestRefresh();
}

void FMetaTrafficControllerDetails::OnDeletePhase(int32 PhaseIndex)
{
	UMetaTrafficController* Ctrl = GetController();
	if (!Ctrl || !Ctrl->Phases.IsValidIndex(PhaseIndex))
	{
		return;
	}
	{
		const FScopedTransaction Transaction(LOCTEXT("DeletePhaseTx", "Delete Phase"));
		Ctrl->Modify();
		Ctrl->RemovePhaseAt(PhaseIndex);
	}
	OnSelectPhase(FMath::Clamp(PhaseIndex, 0, FMath::Max(0, Ctrl->Phases.Num() - 1)));
	RequestRefresh();
}

void FMetaTrafficControllerDetails::OnSelectPhase(int32 PhaseIndex)
{
	// Viewport preview phase lives on the controller (transient view-state, no transaction);
	// the signal descriptor reads it when coloring signals/links.
	if (UMetaTrafficController* Ctrl = GetController())
	{
		Ctrl->EditorPreviewPhaseIndex = PhaseIndex;
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports(true);
		}
	}
}

// ---------------------------------------------------------------------------
// Signal states of the selected phase
// ---------------------------------------------------------------------------

TSharedRef<SWidget> FMetaTrafficControllerDetails::BuildSignalStatesWidget()
{
	UMetaTrafficController* Ctrl = GetController();

	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
	[
		SNew(STextBlock)
		.Text_Lambda([this]()
		{
			const UMetaTrafficController* Ctrl = Controller.Get();
			const int32 PhaseIndex = GetActivePhaseIndex();
			if (Ctrl && Ctrl->Phases.IsValidIndex(PhaseIndex))
			{
				return FText::Format(LOCTEXT("StatesCaption", "Signal States — {0}"), FText::FromString(Ctrl->Phases[PhaseIndex].Name));
			}
			return LOCTEXT("StatesCaptionNoPhase", "Signal States");
		})
		.Font(IDetailLayoutBuilder::GetDetailFontBold())
	];

	if (Ctrl->Signals.Num() == 0)
	{
		Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("NoSignals", "No linked signals. Right-click a signal point in the viewport to link it."))
			.Font(IDetailLayoutBuilder::GetDetailFontItalic())
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.AutoWrapText(true)
		];
		return Box;
	}

	const TArray<FMetaTrafficResolvedSignal>& Resolved = Ctrl->GetResolvedSignals();

	for (int32 LinkIndex = 0; LinkIndex < Ctrl->Signals.Num(); ++LinkIndex)
	{
		const bool bResolved = Resolved.IsValidIndex(LinkIndex) && Resolved[LinkIndex].GetKey() != nullptr;

		FText Label;
		if (bResolved)
		{
			const FMetaTrafficResolvedSignal& Address = Resolved[LinkIndex];
			const FRoadLaneAttributeKey* Key = Address.GetKey();
			Label = FText::Format(LOCTEXT("SignalRowLabel", "{0} · Lane {1} · S={2}m"),
				FText::FromName(Address.Spline->GetFName()),
				FText::AsNumber(Address.LaneIndex),
				FText::AsNumber(FMath::RoundToInt(Key->SOffset / 100.0)));
		}
		else
		{
			Label = LOCTEXT("SignalRowStale", "Missing signal (stale link)");
		}

		const FGuid SignalId = Ctrl->Signals[LinkIndex].SignalId;

		Box->AddSlot().AutoHeight().Padding(2.f, 1.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.f).VAlign(VAlign_Center).Padding(4.f, 1.f)
			[
				SNew(STextBlock)
				.Text(Label)
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.ColorAndOpacity(bResolved ? FSlateColor::UseForeground() : FSlateColor(FLinearColor::Red))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth().VAlign(VAlign_Center).Padding(2.f, 1.f)
			[
				SNew(SBox)
				.WidthOverride(110.f)
				[
					SNew(SEnumComboBox, StaticEnum<EMetaTrafficSignalState>())
					.CurrentValue_Lambda([this, LinkIndex]() -> int32
					{
						const UMetaTrafficController* Ctrl = Controller.Get();
						return Ctrl ? static_cast<int32>(Ctrl->GetSignalStateInPhase(GetActivePhaseIndex(), LinkIndex)) : 0;
					})
					.OnEnumSelectionChanged(SEnumComboBox::FOnEnumSelectionChanged::CreateLambda([this, LinkIndex](int32 NewValue, ESelectInfo::Type)
					{
						UMetaTrafficController* Ctrl = Controller.Get();
						if (!Ctrl)
						{
							return;
						}
						const FScopedTransaction Transaction(LOCTEXT("SetSignalStateTx", "Set Signal State"));
						Ctrl->Modify();
						Ctrl->SetSignalStateInPhase(GetActivePhaseIndex(), LinkIndex, static_cast<EMetaTrafficSignalState>(NewValue));
						if (GEditor)
						{
							GEditor->RedrawLevelEditingViewports(true);
						}
					}))
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth().VAlign(VAlign_Center).Padding(2.f, 1.f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ToolTipText(LOCTEXT("UnlinkSignalTooltip", "Remove this signal from the controller"))
				.OnClicked_Lambda([this, SignalId]() -> FReply
				{
					UMetaTrafficController* Ctrl = Controller.Get();
					if (Ctrl)
					{
						const FScopedTransaction Transaction(LOCTEXT("UnlinkSignalTx", "Unlink Traffic Signal"));
						Ctrl->Modify();
						Ctrl->RemoveSignalLink(SignalId);
						if (GEditor)
						{
							GEditor->RedrawLevelEditingViewports(true);
						}
						RequestRefresh();
					}
					return FReply::Handled();
				})
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush("Icons.Delete"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		];
	}

	return Box;
}

// ---------------------------------------------------------------------------
// Refresh
// ---------------------------------------------------------------------------

void FMetaTrafficControllerDetails::RequestRefresh()
{
	if (TSharedPtr<IPropertyUtilities> Utilities = PropertyUtilities.Pin())
	{
		Utilities->ForceRefresh();
	}
}

bool FMetaTrafficControllerDetails::TickRefresh(float DeltaTime)
{
	UMetaTrafficController* Ctrl = Controller.Get();
	if (!Ctrl)
	{
		return true;
	}

	// Structural signature: rebuilt rows depend on phase/link counts (viewport link/unlink
	// changes Signals.Num()); states and captions read live via _Lambda attributes, so no
	// finer-grained change signal is needed.
	const int32 Signature = Ctrl->Phases.Num() * 1024 + Ctrl->Signals.Num();
	if (Signature != LastSignature)
	{
		LastSignature = Signature;
		RequestRefresh();
	}
	return true;
}

#undef LOCTEXT_NAMESPACE
