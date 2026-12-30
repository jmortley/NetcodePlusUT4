// SUTNCPlusMenu.cpp — NetcodePlus client settings implementation
#include "SUTNCPlusMenu.h"
#include "NCPlusHUDLayout.h"
#include "NCPlusForceModels.h"
#include "NCPlusPerformanceSettings.h"
#include "NCPlusICTFAudioSettings.h"
#include "NCPlusDisplaySettings.h"
#include "NCAimTrainerInputSettings.h"
#include "NCClutchOverlay.h"
#include "NCPlusSpectatorSlideOut.h"
#include "NCReadyUp.h"
#include "UnrealTournament.h"
#include "UTGameState.h"
#include "UTLocalPlayer.h"
#include "UTPlayerController.h"
#include "UTPlayerState.h"
#include "HAL/PlatformProcess.h"
#include "Widgets/Input/STextComboBox.h"
#include "Widgets/Input/SInputKeySelector.h"
#include "Widgets/Layout/SScrollBox.h"

// Mod.ini section (iCTF tab)
static const TCHAR* NCPSection = TEXT("NetcodePlus");
// Gore settings share the legacy [InstagibCTF] section with the damage Blueprint's RagdollTime.
static const TCHAR* IGCTFSection = TEXT("InstagibCTF");

// Ragdoll-time semantics (the iCTF damage-type BP NCPlusUTDmg_Instagib::PlayDeathEffects passes RagdollTime
// straight into a "Set Timer by Function Name" / CleanUpRagdoll node). Engine rule, FTimerManager::SetTimer:
// rate <= 0 never schedules that timer, so retain the legacy 0.01 sentinel when saving slider 0.
// C++ also honors this visibility delay and safely retires hidden online-client corpses after
// camera, carried-object and audio dependencies clear, even if the BP cleanup is disconnected.

// Shared fonts
static FSlateFontInfo BoldFont(int32 Size)   { return FSlateFontInfo(FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Bold.ttf"), Size); }
static FSlateFontInfo RegularFont(int32 Size) { return FSlateFontInfo(FPaths::EngineContentDir() / TEXT("Slate/Fonts/Roboto-Regular.ttf"), Size); }

void SUTNCPlusMenu::Construct(const FArguments& InArgs)
{
	PlayerOwner = InArgs._PlayerOwner;
	ActiveTab = InArgs._InitialTab;   // ContentArea below builds BuildTabContent(ActiveTab)

	// Take mouse input: show the cursor and switch to GameAndUI so Slate gets
	// mouse events. NCPlusHUDDragMode holds the HUD's per-tick GetInputMode poll
	// open (it returns GameOnly during a match and would otherwise re-capture the
	// cursor). Released in ClosePanel. Mirrors SNCPlusHUDDragOverlay.
	NCPlusHUDDragMode::SetActive(true);
	bHeldDragMode = true;
	if (PlayerOwner.IsValid() && PlayerOwner->PlayerController)
	{
		APlayerController* MenuPC = PlayerOwner->PlayerController;
		MenuPC->bShowMouseCursor = true;

		FInputModeGameAndUI InputMode;
		InputMode.SetWidgetToFocus(SharedThis(this));
		InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		InputMode.SetHideCursorDuringCapture(false);
		MenuPC->SetInputMode(InputMode);
	}

	// Semi-transparent dark background
	BackgroundBrush.TintColor = FSlateColor(FLinearColor(0.f, 0.f, 0.f, 0.7f));

	LoadSettings();

	ChildSlot
	[
		SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SNew(SImage)
			.Image(&BackgroundBrush)
		]
		+ SOverlay::Slot()
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(SVerticalBox)

			// Title
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 20, 0, 10)
			.HAlign(HAlign_Center)
			[
				SAssignNew(TitleRow, STextBlock)
				.Text(FText::FromString(TEXT("NETCODEPLUS SETTINGS")))
				.Font(BoldFont(28))
				.ColorAndOpacity(FLinearColor(1.f, 0.6f, 0.f, 1.f))
			]

			// Tab strip
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 0, 0, 12)
			.HAlign(HAlign_Center)
			[
				SAssignNew(TabRow, SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeTabButton(TEXT("Home"), ENCPMenuTab::Home)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeTabButton(TEXT("iCTF"), ENCPMenuTab::ICTF)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeTabButton(TEXT("Force Models"), ENCPMenuTab::ForceModels)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeLaunchButton(TEXT("Weapon Skins"), TEXT("weaponskins"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeLaunchButton(TEXT("HUD Editor"), TEXT("nchud"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 8, 0)
				[
					MakeLaunchButton(TEXT("Cosmetics"), TEXT("cosmetics"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					// Native tab now — was a launch button into the BP mutator's UMG menu
					// before the C++ hitsounds port landed.
					MakeTabButton(TEXT("Hitsounds"), ENCPMenuTab::Hitsounds)
				]
			]

			// Active tab content. Capped to the space the viewport leaves after the
			// title/tabs/buttons and scrolled beyond that; a tab that fits is unchanged
			// (the scroll bar collapses when not needed).
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				SNew(SBox)
				.MaxDesiredHeight(this, &SUTNCPlusMenu::GetTabContentMaxHeight)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SAssignNew(ContentArea, SBox)
						[
							BuildTabContent(ActiveTab)
						]
					]
				]
			]

			// Buttons (always visible)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 25, 0, 20)
			.HAlign(HAlign_Center)
			[
				SAssignNew(ButtonRow, SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0, 0, 10, 0)
				[
					SNew(SButton)
					.Text(FText::FromString(TEXT("Save")))
					.OnClicked(this, &SUTNCPlusMenu::OnSaveClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SButton)
					// "Cancel", not "Close" — this button DISCARDS unsaved checkbox
					// edits (only Save persists + live-applies); "Close" read as
					// "apply and dismiss" and users lost their changes.
					.Text(FText::FromString(TEXT("Cancel")))
					.OnClicked(this, &SUTNCPlusMenu::OnCloseClicked)
				]
			]
		]
	];
}

void SUTNCPlusMenu::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	CachedViewHeight = AllottedGeometry.GetLocalSize().Y;
}

FOptionalSize SUTNCPlusMenu::GetTabContentMaxHeight() const
{
	// Before the first tick there is no allotted height yet: leave the tab uncapped.
	if (CachedViewHeight <= 1.f || !TitleRow.IsValid() || !TabRow.IsValid() || !ButtonRow.IsValid())
	{
		return FOptionalSize();
	}
	// Slot paddings in Construct: title 20+10, tab strip 12, buttons 25+20; plus a small margin.
	const float ChromeHeight = TitleRow->GetDesiredSize().Y + TabRow->GetDesiredSize().Y
		+ ButtonRow->GetDesiredSize().Y + 87.f + 16.f;
	return FOptionalSize(FMath::Max(200.f, CachedViewHeight - ChromeHeight));
}

TSharedRef<SWidget> SUTNCPlusMenu::MakeTabButton(const FString& Label, ENCPMenuTab Tab)
{
	return SNew(SButton)
		.OnClicked(this, &SUTNCPlusMenu::OnTabClicked, Tab)
		.ContentPadding(FMargin(18, 6))
		[
			SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(BoldFont(14))
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::MakeLaunchButton(const FString& Label, const FString& Command)
{
	// Looks like a tab, but instead of swapping content it closes this menu and runs the tool's
	// console command (weaponskins / nchud), which open their own full-screen Slate panels.
	return SNew(SButton)
		.OnClicked(this, &SUTNCPlusMenu::OnLaunchClicked, Command)
		.ContentPadding(FMargin(18, 6))
		[
			SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(BoldFont(14))
		];
}

FReply SUTNCPlusMenu::OnLaunchClicked(FString Command)
{
	// Capture the PC before ClosePanel (which removes this widget), then run the command.
	APlayerController* PC = PlayerOwner.IsValid() ? PlayerOwner->PlayerController : nullptr;
	ClosePanel();
	if (PC)
	{
		PC->ConsoleCommand(Command, false);
	}
	return FReply::Handled();
}

FReply SUTNCPlusMenu::OnTabClicked(ENCPMenuTab Tab)
{
	SwitchTab(Tab);
	return FReply::Handled();
}

void SUTNCPlusMenu::SwitchTab(ENCPMenuTab Tab)
{
	ActiveTab = Tab;
	if (ContentArea.IsValid())
	{
		ContentArea->SetContent(BuildTabContent(Tab));
	}
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildTabContent(ENCPMenuTab Tab)
{
	switch (Tab)
	{
		case ENCPMenuTab::ForceModels: return BuildForceModelsTab();
		case ENCPMenuTab::ICTF:        return BuildICTFTab();
		case ENCPMenuTab::Hitsounds:   return BuildHitsoundsTab();
		case ENCPMenuTab::Home:
		default:                       return BuildHomeTab();
	}
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildHomeTab()
{
	EnsureAnnouncerData();

	const FString VersionLine = FString::Printf(TEXT("Version %d"), NETCODE_PLUGIN_VERSION);
	const int32 AnnouncerIndex = AnnouncerPackEntries.IndexOfByPredicate(
		[this](const FNCPlusAnnouncerPackOption& Pack) { return Pack.Id == SelectedAnnouncerPackId; });
	const TSharedPtr<FString> InitialAnnouncer = AnnouncerPackOptions.IsValidIndex(AnnouncerIndex)
		? AnnouncerPackOptions[AnnouncerIndex]
		: (AnnouncerPackOptions.Num() > 0 ? AnnouncerPackOptions[0] : nullptr);
	const EVisibility AnnouncerVisibility = AnnouncerPackEntries.Num() > 1
		? EVisibility::Visible
		: EVisibility::Collapsed;
	const int32 OverlayDistanceIndex = CharacterOverlayDistance < 3750.f ? 0
		: (CharacterOverlayDistance < 5500.f ? 1 : 2);
	// The UI intentionally exposes presets rather than an arbitrary number. Snap
	// a hand-edited in-range Mod.ini value to the preset we actually display so
	// pressing Save cannot preserve a hidden threshold under a misleading label.
	CharacterOverlayDistance = OverlayDistanceIndex == 0 ? 3000.f
		: (OverlayDistanceIndex == 1 ? 4500.f : 6500.f);
	const TSharedPtr<FString> InitialOverlayDistance =
		CharacterOverlayDistanceOptions.IsValidIndex(OverlayDistanceIndex)
			? CharacterOverlayDistanceOptions[OverlayDistanceIndex]
			: nullptr;
	const TSharedRef<SInputKeySelector> RestartKeySelector = SNew(SInputKeySelector)
		.SelectedKey_Lambda([this]() { return FInputChord(AimTrainerRestartKey); })
		.AllowModifierKeys(false)
		.EscapeCancelsSelection(true)
		.Font(RegularFont(14))
		.ColorAndOpacity(FLinearColor::White)
		.ToolTipText(FText::FromString(TEXT("Click, then press a key or extra mouse button. Escape cancels selection. Used only in the aim trainer.")))
		.OnKeySelected_Lambda([this](const FInputChord& Chord)
		{
			bAimTrainerRestartKeyRejected = !NCAimTrainerInputSettings::IsAllowedRestartKey(Chord.Key);
			if (!bAimTrainerRestartKeyRejected)
			{
				AimTrainerRestartKey = Chord.Key;
				bAimTrainerRestartKeyEdited = true;
			}
		});
	// UE4.15's Construct does not copy its KeySelectionText argument.
	RestartKeySelector->SetKeySelectionText(FText::FromString(TEXT("Press a key...")));

	return SNew(SBox)
		.WidthOverride(620.f)
		[
			SNew(SVerticalBox)

			// Heading
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 12, 0, 2)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("NETCODEPLUS")))
				.Font(BoldFont(22))
				.ColorAndOpacity(FLinearColor(1.f, 0.6f, 0.f, 1.f))
			]

			// Version
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 0, 0, 8)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(VersionLine))
				.Font(RegularFont(12))
				.ColorAndOpacity(FLinearColor(1.f, 0.6f, 0.f, 1.f))
			]

			// UTComp-style player ready-up. All attributes are live so a menu opened
			// before the state actor replicates updates without needing to be reopened.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 5, 0, 2)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return GetReadyModeText(); })
				.Font(BoldFont(15))
				.ColorAndOpacity(FLinearColor::White)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 0, 0, 8)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([this]() { return GetReadyCountText(); })
				.Font(RegularFont(13))
				.ColorAndOpacity(FLinearColor(0.85f, 0.85f, 0.85f, 1.f))
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(30, 0, 30, 10)
			.HAlign(HAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(520.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.Padding(0, 0, 8, 0)
					[
						SNew(SButton)
						.Text(FText::FromString(TEXT("Ready")))
						.HAlign(HAlign_Center)
						.ContentPadding(FMargin(28, 8))
						.IsEnabled_Lambda([this]() { return CanSetReady(true); })
						.OnClicked(this, &SUTNCPlusMenu::OnReadyClicked, true)
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.Padding(8, 0, 0, 0)
					[
						SNew(SButton)
						.Text(FText::FromString(TEXT("Not Ready")))
						.HAlign(HAlign_Center)
						.ContentPadding(FMargin(28, 8))
						.IsEnabled_Lambda([this]() { return CanSetReady(false); })
						.OnClicked(this, &SUTNCPlusMenu::OnReadyClicked, false)
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(24, 4, 24, 2)
			.HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bClickFrameAim ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bClickFrameAim = State == ECheckBoxState::Checked; })
				.ToolTipText(FText::FromString(TEXT("Use the last camera frame for eligible shots, including crouched shots and Shock combos. The Flak ball visual fix is always active.")))
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Click-frame aim")))
					.Font(RegularFont(14))
					.ColorAndOpacity(FLinearColor::White)
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(24, 0, 24, 8)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Off keeps original 329 timing. On uses the view you saw when you clicked.")))
				.Font(RegularFont(10))
				.ColorAndOpacity(FLinearColor(0.75f, 0.75f, 0.75f, 1.f))
				.AutoWrapText(true)
			]

			// Optional announcer packs are soft-discovered. With no optional pak,
			// Stock UT4 is used and this section does not take up menu space.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 5, 0, 5)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Visibility(AnnouncerVisibility)
				.Text(FText::FromString(TEXT("Announcer")))
				.Font(BoldFont(18))
				.ColorAndOpacity(FLinearColor::White)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(40, 0, 40, 8)
			.HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				.Visibility(AnnouncerVisibility)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 12, 0)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Voice")))
					.Font(RegularFont(14))
					.ColorAndOpacity(FLinearColor::White)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(220.f)
					[
						SNew(STextComboBox)
						.OptionsSource(&AnnouncerPackOptions)
						.InitiallySelectedItem(InitialAnnouncer)
						.ToolTipText(FText::FromString(TEXT("Optional voices appear only when their local content pak is installed. Stock UT4 is always available.")))
						.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewSelection, ESelectInfo::Type)
						{
							if (!NewSelection.IsValid())
							{
								return;
							}

							const int32 Index = AnnouncerPackOptions.IndexOfByPredicate(
								[&NewSelection](const TSharedPtr<FString>& Option)
								{
									return Option.IsValid() && *Option == *NewSelection;
								});
							if (AnnouncerPackEntries.IsValidIndex(Index))
							{
								SelectedAnnouncerPackId = AnnouncerPackEntries[Index].Id;
							}
						})
					]
				]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(0, 5, 0, 5).HAlign(HAlign_Center)
			[
				SNew(STextBlock).Text(FText::FromString(TEXT("Aim Trainer")))
				.Font(BoldFont(18)).ColorAndOpacity(FLinearColor::White)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(40, 0, 40, 3).HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 12, 0)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Restart run")))
					.Font(RegularFont(14)).ColorAndOpacity(FLinearColor::White)
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
				[
					SNew(SBox).MinDesiredWidth(110.f)
					[
						RestartKeySelector
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
				[
					SNew(SButton).Text(FText::FromString(TEXT("Unbind")))
					.OnClicked_Lambda([this]()
					{
						AimTrainerRestartKey = EKeys::Invalid;
						bAimTrainerRestartKeyEdited = true;
						bAimTrainerRestartKeyRejected = false;
						return FReply::Handled();
					})
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SButton).Text(FText::FromString(TEXT("Default (R)")))
					.IsEnabled_Lambda([]() { return NCAimTrainerInputSettings::IsAllowedRestartKey(EKeys::R); })
					.OnClicked_Lambda([this]()
					{
						AimTrainerRestartKey = EKeys::R;
						bAimTrainerRestartKeyEdited = true;
						bAimTrainerRestartKeyRejected = false;
						return FReply::Handled();
					})
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(24, 0, 24, 8).HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([this]()
				{
					return FText::FromString(bAimTrainerRestartKeyRejected
						? TEXT("That key is reserved. Choose another keyboard key or extra mouse button.")
						: (AimTrainerRestartKey.IsValid()
							? TEXT("Restart the current scenario. Click Save to apply the binding.")
							: TEXT("Restart is unbound. Click the empty box to choose a key. Save applies your changes.")));
				})
				.Font(RegularFont(10)).ColorAndOpacity(FLinearColor(0.7f, 0.7f, 0.7f, 1.f))
				.AutoWrapText(true)
			]

			// Client-local render-cost control. The underlying OverlayMesh can carry
			// armour, shield and other character effects, so describe the complete
			// visual tradeoff rather than presenting this as armour-only.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 5, 0, 5)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Performance")))
				.Font(BoldFont(18))
				.ColorAndOpacity(FLinearColor::White)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(40, 0, 40, 3)
			.HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 12, 0)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Character Overlay Distance")))
					.Font(RegularFont(14))
					.ColorAndOpacity(FLinearColor::White)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(190.f)
					[
						SNew(STextComboBox)
						.OptionsSource(&CharacterOverlayDistanceOptions)
						.InitiallySelectedItem(InitialOverlayDistance)
						.ToolTipText(FText::FromString(TEXT("Lower values improve performance but hide armour, shield, and other character overlay effects sooner.")))
						.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewSelection, ESelectInfo::Type)
						{
							const int32 Index = CharacterOverlayDistanceOptions.IndexOfByKey(NewSelection);
							if (Index == 0)      { CharacterOverlayDistance = 3000.f; }
							else if (Index == 1) { CharacterOverlayDistance = 4500.f; }
							else if (Index == 2) { CharacterOverlayDistance = 6500.f; }
						})
					]
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(24, 0, 24, 8)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Lower distances can improve frame-time consistency in busy scenes. Save applies the change immediately.")))
				.Font(RegularFont(10))
				.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f, 1.f))
				.AutoWrapText(true)
			]

			// Local spectator/caster presentation. The server replicates only sparse
			// clutch transitions; this controls whether this client draws the card.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 4, 0, 3)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Spectator & Caster")))
				.Font(BoldFont(18))
				.ColorAndOpacity(FLinearColor::White)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(40, 0, 40, 8)
			.HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]()
				{
					return bShowClutchOverlay
						? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([this](ECheckBoxState NewState)
				{
					bShowClutchOverlay = NewState == ECheckBoxState::Checked;
				})
				.ToolTipText(FText::FromString(TEXT("Show the 1vX clutch / last-alive card while you are a true spectator. It never changes your camera.")))
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Show clutch / last-alive overlay")))
					.Font(RegularFont(14))
					.ColorAndOpacity(FLinearColor::White)
				]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(40, 0, 40, 8).HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bExpandedSpectatorSlideout ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bExpandedSpectatorSlideout = State == ECheckBoxState::Checked; })
				.ToolTipText(FText::FromString(TEXT("Add CTF or Wipeout match statistics to the spectator slideout. True spectators only; camera controls stay available.")))
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Expanded spectator slideout")))
					.Font(RegularFont(14)).ColorAndOpacity(FLinearColor::White)
				]
			]

			// Opt-in HUD display toggles (client-only, default off). The same three
			// checkboxes live in the nchud HUD editor, which applies them immediately.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 4, 0, 3)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("HUD Display")))
				.Font(BoldFont(18))
				.ColorAndOpacity(FLinearColor::White)
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(40, 0, 40, 4).HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bHideFriendlyCrosshairSign ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bHideFriendlyCrosshairSign = State == ECheckBoxState::Checked; bHideFriendlyCrosshairSignEdited = true; })
				.ToolTipText(FText::FromString(TEXT("Don't draw the green 'forbidden' sign on your crosshair when aiming at a teammate. Teammate names still don't show under the crosshair; enemy names are unchanged. NetcodePlus weapons only.")))
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Hide teammate crosshair sign")))
					.Font(RegularFont(14)).ColorAndOpacity(FLinearColor::White)
				]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(40, 0, 40, 4).HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bHideTeammateOverheadTags ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bHideTeammateOverheadTags = State == ECheckBoxState::Checked; bHideTeammateOverheadTagsEdited = true; })
				.ToolTipText(FText::FromString(TEXT("Hide the name and health/armor bars above teammates while you play. Line-ups, match end, spectating and out-of-lives views are unchanged. Enemy names under the crosshair still show.")))
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Hide teammate overhead tags (name and health bars)")))
					.Font(RegularFont(14)).ColorAndOpacity(FLinearColor::White)
				]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(40, 0, 40, 8).HAlign(HAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bCollapseRepeatedKillNames ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bCollapseRepeatedKillNames = State == ECheckBoxState::Checked; bCollapseRepeatedKillNamesEdited = true; })
				.ToolTipText(FText::FromString(TEXT("When you kill the same player again within a few seconds, show 'You killed ToX' instead of 'You killed ToX & ToX'. Different victims are still listed.")))
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Show each victim once in kill messages")))
					.Font(RegularFont(14)).ColorAndOpacity(FLinearColor::White)
				]
			]

			// About/link information stays on the landing page, like UTComp.
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(24, 2, 24, 5)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("A community client and server enhancement plugin for UT4: improved netcode and hit registration, extra game modes (Elimination+, Wipeout, Duel, Shaft Arena, Shock Domination), a configurable HUD, weapon skins, and team-model overrides. Unofficial and community-maintained.")))
				.Font(RegularFont(12))
				.ColorAndOpacity(FLinearColor(0.8f, 0.8f, 0.8f, 1.f))
				.Justification(ETextJustify::Center)
				.AutoWrapText(true)
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 1, 0, 8)
			.HAlign(HAlign_Center)
			[
				SNew(SButton)
				.ContentPadding(FMargin(12, 4))
				.ToolTipText(FText::FromString(TEXT("Open the NetcodePlusUT4 project on GitHub")))
				.OnClicked(this, &SUTNCPlusMenu::OnGitHubClicked)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("https://github.com/jmortley/NetcodePlusUT4")))
					.Font(RegularFont(12))
					.ColorAndOpacity(FLinearColor(0.2f, 0.75f, 1.f, 1.f))
				]
			]

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(24, 2, 24, 6)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("F5 / ncpmenu opens Home. Use the tabs above for iCTF, Force Models, and Hitsounds settings.")))
				.Font(RegularFont(11))
				.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f, 1.f))
				.AutoWrapText(true)
			]
		];
}

AUTPlayerController* SUTNCPlusMenu::GetUTPlayerController() const
{
	return PlayerOwner.IsValid()
		? Cast<AUTPlayerController>(PlayerOwner->PlayerController)
		: nullptr;
}

AUTPlayerState* SUTNCPlusMenu::GetUTPlayerState() const
{
	AUTPlayerController* PC = GetUTPlayerController();
	return PC != nullptr ? Cast<AUTPlayerState>(PC->PlayerState) : nullptr;
}

ANCReadyUpState* SUTNCPlusMenu::GetReadyUpState() const
{
	if (ReadyUpState.IsValid())
	{
		return ReadyUpState.Get();
	}

	AUTPlayerController* PC = GetUTPlayerController();
	if (PC != nullptr)
	{
		ReadyUpState = ANCReadyUpState::Find(PC->GetWorld());
	}
	return ReadyUpState.Get();
}

bool SUTNCPlusMenu::CanSetReady(bool bReady) const
{
	AUTPlayerController* PC = GetUTPlayerController();
	AUTPlayerState* PS = GetUTPlayerState();
	ANCReadyUpState* State = GetReadyUpState();
	AUTGameState* GS = (PC != nullptr && PC->GetWorld() != nullptr)
		? PC->GetWorld()->GetGameState<AUTGameState>()
		: nullptr;

	if (PC == nullptr || PS == nullptr || State == nullptr || GS == nullptr
		|| State->bCountdownLocked || GS->GetMatchState() != MatchState::WaitingToStart
		|| PS->bOnlySpectator || PS->bIsInactive || PS->bIsABot)
	{
		return false;
	}

	// Each button is an idempotent Set action from the user's perspective: the
	// already-selected state is disabled, avoiding a double-toggle RPC race.
	return State->IsPlayerReady(PS) != bReady;
}

FText SUTNCPlusMenu::GetReadyModeText() const
{
	const ANCReadyUpState* State = GetReadyUpState();
	if (State == nullptr)
	{
		return FText::FromString(TEXT("Match Start: Host Controlled"));
	}
	return FText::FromString(State->bCountdownLocked
		? TEXT("Match Start: Player Ready-Up (Countdown Locked)")
		: TEXT("Match Start: Player Ready-Up"));
}

FText SUTNCPlusMenu::GetReadyCountText() const
{
	ANCReadyUpState* State = GetReadyUpState();
	if (State == nullptr)
	{
		return FText::FromString(TEXT("Ready-up is disabled on this server."));
	}

	AUTPlayerController* PC = GetUTPlayerController();
	AUTGameState* GS = (PC != nullptr && PC->GetWorld() != nullptr)
		? PC->GetWorld()->GetGameState<AUTGameState>()
		: nullptr;
	if (GS == nullptr || GS->GetMatchState() != MatchState::WaitingToStart)
	{
		return FText::FromString(TEXT("Ready-up is available during pre-match warmup."));
	}

	if (State->bCountdownLocked)
	{
		return FText::FromString(FString::Printf(TEXT("%d / %d players ready - match starting"),
			State->ReadyCount, State->EligibleCount));
	}

	AUTPlayerState* PS = GetUTPlayerState();
	const TCHAR* LocalStatus = (PS == nullptr || PS->bOnlySpectator || PS->bIsInactive || PS->bIsABot)
		? TEXT(" - Spectating")
		: (State->IsPlayerReady(PS) ? TEXT(" - You are READY") : TEXT(" - You are NOT READY"));
	return FText::FromString(FString::Printf(TEXT("%d / %d players ready%s"),
		State->ReadyCount, State->EligibleCount, LocalStatus));
}

FReply SUTNCPlusMenu::OnReadyClicked(bool bReady)
{
	AUTPlayerController* PC = GetUTPlayerController();
	if (PC != nullptr && CanSetReady(bReady))
	{
		// Ready-up is a match action, not a settings save. Close exactly like the
		// UTComp menu and leave every unsaved working-copy setting untouched.
		ClosePanel();
		PC->Mutate(bReady ? TEXT("nc_ready") : TEXT("nc_notready"));
	}
	return FReply::Handled();
}

FReply SUTNCPlusMenu::OnGitHubClicked()
{
	FPlatformProcess::LaunchURL(TEXT("https://github.com/jmortley/NetcodePlusUT4"), nullptr, nullptr);
	return FReply::Handled();
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildICTFTab()
{
	const FText DeathBloodTooltip = FText::FromString(TEXT("Show new blood stains when players die or their bodies hit surfaces. Existing stains are unaffected."));
	return SNew(SVerticalBox)

		// ── Gore Settings ──
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 10, 0, 5)
		.HAlign(HAlign_Center)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Gore Settings")))
			.Font(BoldFont(18))
			.ColorAndOpacity(FLinearColor::White)
		]

		// Allow Gib
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bAllowGib ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnAllowGibChanged)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Allow Gib")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
			]
		]

		// Show Death Blood
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bShowDeathBlood ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnShowDeathBloodChanged)
				.ToolTipText(DeathBloodTooltip)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Show Death Blood")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
				.ToolTipText(DeathBloodTooltip)
			]
		]

		// Show Ragdoll
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bShowRagdoll ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnShowRagdollChanged)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Show Ragdoll")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
			]
		]

		// Ragdoll Time
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Ragdoll Time")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(12, 0, 0, 0)
			[
				SNew(SSpinBox<float>)
				.MinValue(0.f)
				.MaxValue(10.f)
				.Value(RagdollTime)
				.OnValueCommitted(this, &SUTNCPlusMenu::OnRagdollTimeChanged)
				.MinDesiredWidth(80.f)
				.ToolTipText(FText::FromString(TEXT("Seconds before the body hides in iCTF. 0 = hide as soon as possible. Hidden bodies are cleaned up when death cameras, sounds and carried flags no longer need them. Max 10.")))
			]
		]

		// ── Weapon Effects ──
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 15, 0, 5)
		.HAlign(HAlign_Center)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Weapon Effects")))
			.Font(BoldFont(18))
			.ColorAndOpacity(FLinearColor::White)
		]

		// Show Own Beam
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bShowOwnBeam ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnShowOwnBeamChanged)
				.ToolTipText(FText::FromString(TEXT("Show the beam for your own iCTF shots. Turning this off keeps the muzzle flash, impact effect, sound, and other players' beams.")))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Show Own Beam")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
				.ToolTipText(FText::FromString(TEXT("Show the beam for your own iCTF shots. Turning this off keeps the muzzle flash, impact effect, sound, and other players' beams.")))
			]
		]

		// ── Audio Settings ──
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 15, 0, 5)
		.HAlign(HAlign_Center)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Audio Settings")))
			.Font(BoldFont(18))
			.ColorAndOpacity(FLinearColor::White)
		]

		// Own Footstep Volume
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Own Footstep Volume")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(12, 0, 0, 0)
			[
				SNew(SSpinBox<float>)
				.MinValue(0.f)
				.MaxValue(1.f)
				.Delta(0.1f)
				.Value(OwnFootstepVolume)
				.OnValueCommitted(this, &SUTNCPlusMenu::OnFootstepVolumeChanged)
				.MinDesiredWidth(80.f)
			]
		]

		// Local flag-carrier ambient loop
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 4, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bPlayFlagCarrierSound ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnPlayFlagCarrierSoundChanged)
				.ToolTipText(FText::FromString(TEXT("Play the looping cloth/flapping sound while you carry the enemy flag in iCTF. Client-side only; pickup, drop, capture, announcer, and other players' sounds are unchanged.")))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Play Flag-Carrying Flap Sound")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
				.ToolTipText(FText::FromString(TEXT("Play the looping cloth/flapping sound while you carry the enemy flag in iCTF. Client-side only; pickup, drop, capture, announcer, and other players' sounds are unchanged.")))
			]
		]

		// ── Screenshot ──
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(40, 15, 40, 4)
		.HAlign(HAlign_Center)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked(bHighResScreenshotPostMatch ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged(this, &SUTNCPlusMenu::OnScreenshotChanged)
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8, 0, 0, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("High Res Screenshot PostMatch")))
				.Font(RegularFont(14))
				.ColorAndOpacity(FLinearColor::White)
			]
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::MakeFlagCheck(const FString& Label, bool* Flag)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([Flag] { return (*Flag) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([Flag](ECheckBoxState S) { *Flag = (S == ECheckBoxState::Checked); })
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(6, 0, 0, 0)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(RegularFont(12))
			.ColorAndOpacity(FLinearColor::White)
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::MakeLabeledSpin(const FString& Label, float* Value, float Min, float Max, float Delta)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0, 0, 4, 0)
		[
			SNew(SBox)
			.MinDesiredWidth(34.f)
			[
				SNew(STextBlock)
				.Text(FText::FromString(Label))
				.Font(RegularFont(12))
				.ColorAndOpacity(FLinearColor(0.8f, 0.8f, 0.8f, 1.f))
			]
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(SSpinBox<float>)
			.MinValue(Min)
			.MaxValue(Max)
			.Delta(Delta)
			.MinDesiredWidth(64.f)
			.Value_Lambda([Value] { return *Value; })
			.OnValueChanged_Lambda([Value](float V) { *Value = V; })
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildSideRow(const FString& Label, FNCPlusModelSettings* Side, bool bFixedColour)
{
	// Resolve the model combo's initial selection from the stored class path ("(none)" if empty).
	// Match against VariantPaths too, so a saved variant that got coalesced (e.g. SkaarjMale03 -> the
	// "SkaarjMale" entry, which applies SkaarjMale01) still shows its family as the current selection
	// even though the stored path isn't the representative. (The model itself still applies regardless,
	// since the applier loads by path; this only fixes what the dropdown displays.)
	TSharedPtr<FString> InitialModel = (FMModelOptions.Num() > 0) ? FMModelOptions[0] : nullptr;
	if (!Side->ContentPath.IsEmpty())
	{
		for (int32 i = 0; i < FMContentEntries.Num(); ++i)
		{
			const NCPlusForceModels::FContentEntry& E = FMContentEntries[i];
			const bool bMatch = (E.ClassPath == Side->ContentPath) || E.VariantPaths.Contains(Side->ContentPath);
			if (bMatch && FMModelOptions.IsValidIndex(i + 1))
			{
				InitialModel = FMModelOptions[i + 1];
				break;
			}
		}
	}

	return SNew(SVerticalBox)

		// Side label
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 6, 0, 2)
		[
			SNew(STextBlock)
			.Text(FText::FromString(Label))
			.Font(BoldFont(13))
			.ColorAndOpacity(FLinearColor(1.f, 0.6f, 0.f, 1.f))
		]

		// Every side can choose a model independently, including the fixed-colour Red/Blue rows.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 2, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0, 0, 8, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Model")))
				.Font(RegularFont(12))
				// Preview editable colours only; Red/Blue ignores the side's stored H/S/V.
				.ColorAndOpacity_Lambda([Side, bFixedColour] { return FSlateColor(bFixedColour ? FLinearColor::White : NCPlusForceModels::GetSkinColour(*Side)); })
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			[
				SNew(STextComboBox)
				.OptionsSource(&FMModelOptions)
				.InitiallySelectedItem(InitialModel)
				.ToolTipText(bFixedColour
					? FText::FromString(TEXT("Choose a model for this team. With (none), Tint skin keeps players' own models; otherwise the Team model is used, then Enemy."))
					: FText::GetEmpty())
				.OnSelectionChanged_Lambda([this, Side](TSharedPtr<FString> NewSel, ESelectInfo::Type)
				{
					if (!NewSel.IsValid()) { return; }
					const FString Sel = *NewSel;
					if (Sel == TEXT("(none)")) { Side->ContentPath.Empty(); return; }
					for (const NCPlusForceModels::FContentEntry& E : FMContentEntries)
					{
						if (E.DisplayName == Sel) { Side->ContentPath = E.ClassPath; return; }
					}
				})
			]
		]

		// Hue / Saturation / Value (collapsed on fixed-colour rows — the style forces the colour)
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 2, 0, 2)
		[
			SNew(SHorizontalBox)
			.Visibility(bFixedColour ? EVisibility::Collapsed : EVisibility::Visible)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 12, 0) [ MakeLabeledSpin(TEXT("H"), &Side->H, 0.f, 360.f, 1.f) ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 12, 0) [ MakeLabeledSpin(TEXT("S"), &Side->S, 0.f, 1.f, 0.02f) ]
			+ SHorizontalBox::Slot().AutoWidth()                      [ MakeLabeledSpin(TEXT("V"), &Side->V, 0.f, 1.f, 0.02f) ]
		]

		// Tint without a model — decouples "colour this side" from the model pick.
		// Checked: the colour above lands on whatever model each pawn really has
		// (body recolour where the materials support it, armour overlay, spawn glow).
		// Picking a model always tints regardless of this. Also shown on the
		// fixed-colour Red/Blue rows: there it means "tint real models red/blue".
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 2, 0, 2)
		[
			MakeFlagCheck(TEXT("Tint skin (no model needed)"), &Side->bTint)
		]

		// Glow + Armour mode
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0, 2, 0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeLabeledSpin(TEXT("Glow"), &Side->Brightness, 1.f, 3.5f, 0.25f) ]
			// "Armour Glow": dims the emissive armour/shield overlay so armoured pawns aren't radioactive.
			// 1 = stock full-bright (current), 0 = no glow. Consumed in TeamArenaCharacter::UpdateArmorOverlay.
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeLabeledSpin(TEXT("Armour Glow"), &Side->ArmourGlow, 0.f, 1.f, 0.05f) ]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0, 0, 6, 0)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Armour")))
				.Font(RegularFont(12))
				.ColorAndOpacity(FLinearColor(0.8f, 0.8f, 0.8f, 1.f))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(150.f)
				[
					SNew(STextComboBox)
					.OptionsSource(&FMArmourOptions)
					.InitiallySelectedItem(FMArmourOptions.IsValidIndex((int32)Side->ArmourMode) ? FMArmourOptions[(int32)Side->ArmourMode] : nullptr)
					.OnSelectionChanged_Lambda([this, Side](TSharedPtr<FString> NewSel, ESelectInfo::Type)
					{
						if (!NewSel.IsValid()) { return; }
						const int32 Idx = FMArmourOptions.IndexOfByPredicate([&](const TSharedPtr<FString>& P) { return P.IsValid() && *P == *NewSel; });
						if (Idx != INDEX_NONE) { Side->ArmourMode = (ENCPlusArmourMode)Idx; }
					})
				]
			]
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildForceModelsTab()
{
	EnsureForceModelData();

	return SNew(SBox)
		.WidthOverride(620.f)
		[
			SNew(SVerticalBox)

			// Header
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0, 10, 0, 4)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Force Team Models")))
				.Font(BoldFont(18))
				.ColorAndOpacity(FLinearColor::White)
			]

			// Master enable
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20, 4, 20, 8)
			.HAlign(HAlign_Center)
			[
				MakeFlagCheck(TEXT("Enable Force Models"), &FMConfig.bEnabled)
			]

			// Feature flags (two rows of three)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20, 2, 20, 2)
			.HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeFlagCheck(TEXT("Models"), &FMConfig.bModels) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeFlagCheck(TEXT("HUD"),    &FMConfig.bHUD) ]
				+ SHorizontalBox::Slot().AutoWidth()                      [ MakeFlagCheck(TEXT("Armour"), &FMConfig.bArmour) ]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20, 2, 20, 8)
			.HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeFlagCheck(TEXT("Flags"),     &FMConfig.bFlags) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 16, 0) [ MakeFlagCheck(TEXT("Darken Bodies"), &FMConfig.bDarkenBodies) ]
				// "Outline" checkbox intentionally NOT exposed — parked again 2026-07-01 (the stock
				// M_OutlinePP rim is fixed screen-space width and reads too big on distant players;
				// needs the material-edit width fix). Code stays live: dogfood via Mod.ini
				// [ForceModels] Outline=true; re-expose by restoring the MakeFlagCheck slot.
				// Label says what CHECKED does — the bare "Cosmetics" read as "show
				// cosmetics" when checked actually STRIPS hats/eyewear/leader crown
				// from force-modeled players (field confusion 2026-07-05: "crown not
				// removed" = box unchecked, plus the separate Cosmetics launcher
				// button in this same menu). Ini key [ForceModels] Cosmetics unchanged.
				+ SHorizontalBox::Slot().AutoWidth()                      [ MakeFlagCheck(TEXT("Remove Cosmetics"), &FMConfig.bCosmetics) ]
			]

			+ SVerticalBox::Slot().AutoHeight().Padding(20, 2, 20, 8).HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 12, 0)
				[
					SNew(STextBlock).Text(FText::FromString(TEXT("Flag brightness")))
					.Font(RegularFont(13)).ColorAndOpacity(FLinearColor::White)
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SBox).WidthOverride(100.f)
					[
						SNew(SSpinBox<float>).MinValue(1.f).MaxValue(5.f).Delta(0.1f)
						.Value_Lambda([this]() { return FMConfig.FlagBrightness; })
						.OnValueChanged_Lambda([this](float Value) { FMConfig.FlagBrightness = FMath::Clamp(Value, 1.f, 5.f); })
						.ToolTipText(FText::FromString(TEXT("Brightness of recoloured CTF flags. 1 = original intensity; 2 = brighter default. Requires Force Models and Flags. Save applies live.")))
					]
				]
			]

			// Style selector
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20, 4, 20, 8)
			.HAlign(HAlign_Center)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0, 0, 8, 0)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Style")))
					.Font(RegularFont(13))
					.ColorAndOpacity(FLinearColor::White)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(160.f)
					[
						SNew(STextComboBox)
						.OptionsSource(&FMStyleOptions)
						.InitiallySelectedItem(FMStyleOptions.IsValidIndex((int32)FMConfig.Style) ? FMStyleOptions[(int32)FMConfig.Style] : nullptr)
						.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewSel, ESelectInfo::Type)
						{
							if (!NewSel.IsValid()) { return; }
							const int32 Idx = FMStyleOptions.IndexOfByPredicate([&](const TSharedPtr<FString>& P) { return P.IsValid() && *P == *NewSel; });
							if (Idx != INDEX_NONE) { FMConfig.Style = (ENCPlusSkinStyle)Idx; }
						})
					]
				]
			]

			// Per-side rows (scrollable: all four sides always shown; Style decides which apply)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(10, 0, 10, 4)
			.HAlign(HAlign_Center)
			[
				SNew(SBox)
				.HeightOverride(300.f)
				.WidthOverride(600.f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot().Padding(8, 0) [ BuildSideRow(TEXT("Enemy"),           &FMConfig.Enemy) ]
					+ SScrollBox::Slot().Padding(8, 0) [ BuildSideRow(TEXT("Team (friendly)"), &FMConfig.Team) ]
					+ SScrollBox::Slot().Padding(8, 0) [ BuildSideRow(TEXT("Red team"),        &FMConfig.Red,  /*bFixedColour*/ true) ]
					+ SScrollBox::Slot().Padding(8, 0) [ BuildSideRow(TEXT("Blue team"),       &FMConfig.Blue, /*bFixedColour*/ true) ]
				]
			]

			// Footnote
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(20, 2, 20, 4)
			.HAlign(HAlign_Center)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("Which sides apply depends on Style. Recolour works on UT-material models; baked-texture models keep their own skin. Save applies live.")))
				.Font(RegularFont(10))
				.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f, 1.f))
				.AutoWrapText(true)
			]
		];
}

TSharedRef<SWidget> SUTNCPlusMenu::BuildHitsoundsTab()
{
	EnsureHitsoundData();

	// Preset picker for one side (enemy / friendly). Swapping preset keeps the
	// user's own volume + pitch — only the cues change.
	auto MakePresetRow = [this](const FString& Label, FHitsound* Side) -> TSharedRef<SWidget>
	{
		const int32 CurrentIndex = HSPresetOptions.IndexOfByPredicate(
			[Side](const TSharedPtr<FString>& P) { return P.IsValid() && P->Equals(Side->DisplayName, ESearchCase::IgnoreCase); });

		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0, 0, 10, 0)
			[
				SNew(SBox)
				.WidthOverride(120.f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(Label))
					.Font(RegularFont(12))
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(220.f)
				[
					SNew(STextComboBox)
					.OptionsSource(&HSPresetOptions)
					.InitiallySelectedItem(HSPresetOptions.IsValidIndex(CurrentIndex) ? HSPresetOptions[CurrentIndex] : nullptr)
					.OnSelectionChanged_Lambda([this, Side](TSharedPtr<FString> NewSel, ESelectInfo::Type)
					{
						if (!NewSel.IsValid()) { return; }
						// Adopt the preset's authored Volume/Pitch wholesale:
						// built-ins carry dc's defaults (2.0/1.9) and custom
						// packs carry their author's levels — which would be
						// silently discarded if we kept the previous slot's
						// values. The sliders are right below for re-tuning.
						*Side = AClientHitsounds::FindPreset(*NewSel);
					})
				]
			];
	};

	// Live preview — same call the real hit path makes, so what you hear here
	// is exactly what you will hear in a match.
	auto MakePreviewButton = [this](const FString& Label, bool bFriendly, int32 Damage) -> TSharedRef<SWidget>
	{
		return SNew(SButton)
			.ContentPadding(FMargin(12, 4))
			.OnClicked_Lambda([this, bFriendly, Damage]()
			{
				if (PlayerOwner.IsValid() && PlayerOwner->PlayerController)
				{
					AClientHitsounds::PlayPreview(PlayerOwner->PlayerController, HSConfig, bFriendly, Damage);
				}
				return FReply::Handled();
			})
			[
				SNew(STextBlock)
				.Text(FText::FromString(Label))
				.Font(RegularFont(11))
			];
	};

	const int32 StyleIndex = FMath::Clamp((int32)HSConfig.Style, 0, HSStyleOptions.Num() - 1);

	TSharedRef<SVerticalBox> Root = SNew(SVerticalBox);

	// Nothing loaded means dc's sound content is not installed on this client.
	if (!AClientHitsounds::IsCatalogReady())
	{
		Root->AddSlot()
			.AutoHeight()
			.Padding(0, 0, 0, 12)
			[
				SNew(STextBlock)
				.Text(FText::FromString(TEXT("No hitsound presets found. The hitsound content is missing from this install — hitsounds will stay silent.")))
				.Font(RegularFont(11))
				.ColorAndOpacity(FLinearColor(1.f, 0.55f, 0.25f, 1.f))
				.AutoWrapText(true)
			];
	}

	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 4)
		[ MakeFlagCheck(TEXT("Immediate hitsounds (client prediction)"), &HSConfig.bClientSideHitsounds) ];

	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 10)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Sniper and Lightning Gun headshots wait for server confirmation. Uncheck to wait for confirmation on all hits.")))
			.Font(RegularFont(10))
			.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f, 1.f))
			.AutoWrapText(true)
		];

	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 6)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Enemy hits")))
			.Font(BoldFont(13))
		];

	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 4)[ MakePresetRow(TEXT("Sound"), &HSConfig.Enemy) ];
	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 4)[ MakeLabeledSpin(TEXT("Volume"), &HSConfig.Enemy.Volume, 0.f, 3.f, 0.05f) ];
	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 10)[ MakeLabeledSpin(TEXT("Pitch (UTComp style only)"), &HSConfig.Enemy.Pitch, 0.1f, 4.f, 0.05f) ];

	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 6)
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Teammate hits")))
			.Font(BoldFont(13))
		];

	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 4)[ MakePresetRow(TEXT("Sound"), &HSConfig.Friendly) ];
	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 4)[ MakeLabeledSpin(TEXT("Volume"), &HSConfig.Friendly.Volume, 0.f, 3.f, 0.05f) ];
	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 4)[ MakeLabeledSpin(TEXT("Pitch (UTComp style only)"), &HSConfig.Friendly.Pitch, 0.1f, 4.f, 0.05f) ];
	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 10)
		[ MakeFlagCheck(TEXT("Cue teammate hits that did no damage"), &HSConfig.bPlayZeroFriendly) ];

	// Style
	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0, 0, 10, 0)
			[
				SNew(SBox)
				.WidthOverride(120.f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("Pitch style")))
					.Font(RegularFont(12))
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SBox)
				.WidthOverride(220.f)
				[
					SNew(STextComboBox)
					.OptionsSource(&HSStyleOptions)
					.InitiallySelectedItem(HSStyleOptions.IsValidIndex(StyleIndex) ? HSStyleOptions[StyleIndex] : nullptr)
					.OnSelectionChanged_Lambda([this](TSharedPtr<FString> NewSel, ESelectInfo::Type)
					{
						if (!NewSel.IsValid()) { return; }
						const int32 Idx = HSStyleOptions.IndexOfByPredicate(
							[&](const TSharedPtr<FString>& P) { return P.IsValid() && *P == *NewSel; });
						if (Idx != INDEX_NONE) { HSConfig.Style = (ENCPHitsoundStyle)Idx; }
					})
				]
			]
		];

	Root->AddSlot().AutoHeight().Padding(0, 0, 0, 10)
		[ MakeLabeledSpin(TEXT("Master volume"), &HSConfig.UserMultiplier, 0.f, 3.f, 0.05f) ];

	// Previews across the damage range, so the pitch curve is audible while tuning.
	Root->AddSlot()
		.AutoHeight()
		.Padding(0, 0, 0, 8)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)[ MakePreviewButton(TEXT("Test 15"), false, 15) ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)[ MakePreviewButton(TEXT("Test 45"), false, 45) ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)[ MakePreviewButton(TEXT("Test 100"), false, 100) ]
			+ SHorizontalBox::Slot().AutoWidth()[ MakePreviewButton(TEXT("Test teammate"), true, 45) ]
		];

	Root->AddSlot()
		.AutoHeight()
		[
			SNew(STextBlock)
			.Text(FText::FromString(TEXT("Absolute sweeps pitch continuously with damage (more damage = lower pitch). UTComp uses one cue on a hyperbolic curve. Flat ignores damage. Custom sound packs installed on this client appear in the Sound lists automatically.")))
			.Font(RegularFont(10))
			.ColorAndOpacity(FLinearColor(0.6f, 0.6f, 0.6f, 1.f))
			.AutoWrapText(true)
		];

	return Root;
}

void SUTNCPlusMenu::LoadSettings()
{
	FString ConfigPath = FPaths::GeneratedConfigDir() + TEXT("Mod.ini");

	bClickFrameAim = NCPlusPerformanceSettings::GetClickFrameAim();
	CharacterOverlayDistance = NCPlusPerformanceSettings::GetCharacterOverlayDistance();
	CharacterOverlayDistanceOptions.Reset();
	CharacterOverlayDistanceOptions.Add(MakeShareable(new FString(TEXT("Performance (3000)"))));
	CharacterOverlayDistanceOptions.Add(MakeShareable(new FString(TEXT("Balanced (4500)"))));
	CharacterOverlayDistanceOptions.Add(MakeShareable(new FString(TEXT("Full (6500)"))));
	bShowClutchOverlay = NCClutchOverlay::IsEnabled();
	bExpandedSpectatorSlideout = UNCPlusSpectatorSlideOut::IsMatchOverlayEnabled();
	AimTrainerRestartKey = NCAimTrainerInputSettings::GetRestartKey();
	bAimTrainerRestartKeyEdited = false;
	bAimTrainerRestartKeyRejected = false;
	bHideFriendlyCrosshairSign = NCPlusDisplaySettings::GetHideFriendlyCrosshairSign();
	bHideTeammateOverheadTags = NCPlusDisplaySettings::GetHideTeammateOverheadTags();
	bCollapseRepeatedKillNames = NCPlusDisplaySettings::GetCollapseRepeatedKillNames();
	bHideFriendlyCrosshairSignEdited = bHideTeammateOverheadTagsEdited = bCollapseRepeatedKillNamesEdited = false;

	FString Val;
	// Death gib/ragdoll settings: [InstagibCTF] with the iCTF damage type's exact keys (bAllowGib /
	// RagdollTime). bShowRagdoll is consumed by ATeamArenaCharacter::SpawnSkeletonDissolve since
	// 2026-07-01 (unticked = corpse-hide in every mode, ForceModels-independent).
	if (GConfig->GetString(IGCTFSection, TEXT("bAllowGib"), Val, ConfigPath))
		bAllowGib = Val.Equals(TEXT("True"), ESearchCase::IgnoreCase);
	else
		bAllowGib = false;

	bShowDeathBlood = NCPlusPerformanceSettings::GetShowDeathBlood();

	if (GConfig->GetString(IGCTFSection, TEXT("bShowRagdoll"), Val, ConfigPath))
		bShowRagdoll = Val.Equals(TEXT("True"), ESearchCase::IgnoreCase);
	else
		bShowRagdoll = true;

	if (GConfig->GetString(IGCTFSection, TEXT("RagdollTime"), Val, ConfigPath))
	{
		// Stored 0.01 is our "instant removal" sentinel — show it as 0 on the slider for a clean round-trip.
		const float Stored = FCString::Atof(*Val);
		RagdollTime = (Stored <= 0.011f) ? 0.f : FMath::Clamp(Stored, 0.f, 10.f);
	}
	else
		RagdollTime = 3.0f;

	if (GConfig->GetString(IGCTFSection, TEXT("bShowOwnBeam"), Val, ConfigPath))
		bShowOwnBeam = Val.Equals(TEXT("True"), ESearchCase::IgnoreCase);
	else
		bShowOwnBeam = true;   // preserve the current beam visuals for existing users

	bPlayFlagCarrierSound = NCPlusICTFAudioSettings::GetPlayFlagCarrierSound();

	if (GConfig->GetString(NCPSection, TEXT("OwnFootstepVolume"), Val, ConfigPath))
		OwnFootstepVolume = FMath::Clamp(FCString::Atof(*Val), 0.f, 1.f);
	else
		OwnFootstepVolume = 1.0f;   // default = stock (no change unless lowered); matches the consumer default

	if (GConfig->GetString(NCPSection, TEXT("HighResScreenshotPostMatch"), Val, ConfigPath))
		bHighResScreenshotPostMatch = Val.Equals(TEXT("True"), ESearchCase::IgnoreCase);
	else
		bHighResScreenshotPostMatch = true;

}

void SUTNCPlusMenu::EnsureAnnouncerData()
{
	if (bAnnouncerDataInitialized)
	{
		return;
	}
	bAnnouncerDataInitialized = true;

	// Only the Home tab needs optional announcer package discovery.
	NCPlusAnnouncerPacks::EnumerateAvailable(AnnouncerPackEntries);
	SelectedAnnouncerPackId = NCPlusAnnouncerPacks::GetConfiguredPackId();
	AnnouncerPackOptions.Reset();
	for (const FNCPlusAnnouncerPackOption& Pack : AnnouncerPackEntries)
	{
		AnnouncerPackOptions.Add(MakeShareable(new FString(Pack.DisplayName)));
	}
}

void SUTNCPlusMenu::EnsureForceModelData()
{
	if (bForceModelDataInitialized)
	{
		return;
	}
	bForceModelDataInitialized = true;

	// Load the working copy and discover installed characters only when this tab opens.
	FMConfig = NCPlusForceModels::Get();
	FMContentEntries.Reset();
	NCPlusForceModels::EnumerateContent(FMContentEntries);
	FMModelOptions.Reset();
	FMModelOptions.Add(MakeShareable(new FString(TEXT("(none)"))));
	for (const NCPlusForceModels::FContentEntry& E : FMContentEntries)
	{
		FMModelOptions.Add(MakeShareable(new FString(E.DisplayName)));
	}
	FMStyleOptions.Reset();
	FMStyleOptions.Add(MakeShareable(new FString(TEXT("Team / Enemy"))));
	FMStyleOptions.Add(MakeShareable(new FString(TEXT("Red / Blue"))));
	FMStyleOptions.Add(MakeShareable(new FString(TEXT("Enemy Only"))));
	FMArmourOptions.Reset();
	FMArmourOptions.Add(MakeShareable(new FString(TEXT("Match Skin"))));
	FMArmourOptions.Add(MakeShareable(new FString(TEXT("Complimentary"))));
}

void SUTNCPlusMenu::EnsureHitsoundData()
{
	if (bHitsoundDataInitialized)
	{
		return;
	}
	bHitsoundDataInitialized = true;

	// Build once on first use. A later menu instance retries only when an earlier
	// process-wide build was empty, preserving late-mounted PAK discovery without
	// the old same-open double refresh.
	const TArray<FHitsound>& Catalog = AClientHitsounds::GetCatalogForMenu();
	HSConfig = AClientHitsounds::LoadConfigFromIni();
	HSPresetOptions.Reset();
	for (const FHitsound& Preset : Catalog)
	{
		HSPresetOptions.Add(MakeShareable(new FString(Preset.DisplayName)));
	}
	HSStyleOptions.Reset();   // index order matches ENCPHitsoundStyle
	HSStyleOptions.Add(MakeShareable(new FString(TEXT("Absolute (pitch tracks damage)"))));
	HSStyleOptions.Add(MakeShareable(new FString(TEXT("UTComp"))));
	HSStyleOptions.Add(MakeShareable(new FString(TEXT("Flat pitch"))));
}

void SUTNCPlusMenu::SaveSettings()
{
	FString ConfigPath = FPaths::GeneratedConfigDir() + TEXT("Mod.ini");

	// Client-local only. Setter persists the clamped value and refreshes the
	// cached squared distance used by character ticks immediately.
	NCPlusPerformanceSettings::SetCharacterOverlayDistance(CharacterOverlayDistance);
	NCClutchOverlay::SetEnabled(bShowClutchOverlay);
	UNCPlusSpectatorSlideOut::SetMatchOverlayEnabled(bExpandedSpectatorSlideout);
	if (bAimTrainerRestartKeyEdited)
	{
		NCAimTrainerInputSettings::SetRestartKey(AimTrainerRestartKey);
	}
	// Client-local HUD display toggles; the setters persist and update the cached
	// values the crosshair, teammate beacon and kill-message paths read. Only toggles
	// clicked in this panel are written: nchud applies the same settings immediately
	// and can be opened from the console while F5 is still up.
	if (bHideFriendlyCrosshairSignEdited)
	{
		NCPlusDisplaySettings::SetHideFriendlyCrosshairSign(bHideFriendlyCrosshairSign);
	}
	if (bHideTeammateOverheadTagsEdited)
	{
		NCPlusDisplaySettings::SetHideTeammateOverheadTags(bHideTeammateOverheadTags);
	}
	if (bCollapseRepeatedKillNamesEdited)
	{
		NCPlusDisplaySettings::SetCollapseRepeatedKillNames(bCollapseRepeatedKillNames);
	}

	// [InstagibCTF] so the iCTF damage type (NCPlusUTDmg_Instagib) actually reads them — was wrongly under
	// [NetcodePlus] with key "AllowGib" (vs the BP's "bAllowGib"), so the menu never drove the damage type.
	GConfig->SetString(IGCTFSection, TEXT("bAllowGib"), bAllowGib ? TEXT("True") : TEXT("False"), ConfigPath);
	GConfig->SetBool(NCPSection, TEXT("bClickFrameAim"), bClickFrameAim, ConfigPath);
	GConfig->SetBool(IGCTFSection, TEXT("bShowDeathBlood"), bShowDeathBlood, ConfigPath);
	GConfig->SetString(IGCTFSection, TEXT("bShowRagdoll"), bShowRagdoll ? TEXT("True") : TEXT("False"), ConfigPath);
	// Slider 0 -> retain the positive timer sentinel used by the legacy BP and C++ hide path.
	GConfig->SetString(IGCTFSection, TEXT("RagdollTime"),
		*FString::SanitizeFloat(RagdollTime <= 0.f ? 0.01f : RagdollTime), ConfigPath);
	GConfig->SetString(IGCTFSection, TEXT("bShowOwnBeam"), bShowOwnBeam ? TEXT("True") : TEXT("False"), ConfigPath);
	GConfig->SetString(IGCTFSection, TEXT("bPlayFlagCarrierSound"), bPlayFlagCarrierSound ? TEXT("True") : TEXT("False"), ConfigPath);
	GConfig->SetString(NCPSection, TEXT("OwnFootstepVolume"), *FString::SanitizeFloat(OwnFootstepVolume), ConfigPath);
	GConfig->SetString(NCPSection, TEXT("HighResScreenshotPostMatch"), bHighResScreenshotPostMatch ? TEXT("True") : TEXT("False"), ConfigPath);

	GConfig->Flush(false, ConfigPath);
	NCPlusPerformanceSettings::Reload();
	// Publish the newly saved value to the character's lazy cache so muting or
	// restoring the loop takes effect on the next stock character tick.
	NCPlusICTFAudioSettings::Reload();

	if (bAnnouncerDataInitialized)
	{
		NCPlusAnnouncerPacks::SaveAndApply(SelectedAnnouncerPackId,
			(PlayerOwner.IsValid() && PlayerOwner->PlayerController)
				? Cast<AUTPlayerController>(PlayerOwner->PlayerController)
				: nullptr);
	}

	// Only write subsystem working copies for tabs that were actually opened.
	if (bForceModelDataInitialized)
	{
		NCPlusForceModels::Mutable() = FMConfig;
		NCPlusForceModels::Save();
	}

	if (bHitsoundDataInitialized)
	{
		// Persist and push to a live mutator instance so the change is audible immediately.
		AClientHitsounds::SaveConfigToIni(HSConfig,
			(PlayerOwner.IsValid() && PlayerOwner->PlayerController) ? (UObject*)PlayerOwner->PlayerController : nullptr);
	}

	// Live re-apply so changes show immediately without a respawn / rejoin.
	if (bForceModelDataInitialized && PlayerOwner.IsValid() && PlayerOwner->PlayerController)
	{
		NCPlusForceModels::ReapplyAll(PlayerOwner->PlayerController->GetWorld());
	}

	UE_LOG(LogTemp, Log, TEXT("NCPlus settings saved to Mod.ini"));
}

SUTNCPlusMenu::~SUTNCPlusMenu()
{
	// Map load drops the viewport widget without calling ClosePanel — release the
	// refcount here so the HUD's GetInputMode poll re-captures the mouse next map.
	if (bHeldDragMode) { NCPlusHUDDragMode::SetActive(false); bHeldDragMode = false; }
}

void SUTNCPlusMenu::ClosePanel()
{
	// Release the mouse capture taken in Construct (see NCPlusHUDDragMode).
	if (bHeldDragMode) { NCPlusHUDDragMode::SetActive(false); bHeldDragMode = false; }
	if (PlayerOwner.IsValid() && PlayerOwner->PlayerController)
	{
		APlayerController* MenuPC = PlayerOwner->PlayerController;
		MenuPC->bShowMouseCursor = false;
		FInputModeGameOnly InputMode;
		MenuPC->SetInputMode(InputMode);
	}

	if (PlayerOwner.IsValid())
	{
		UGameViewportClient* ViewportClient = PlayerOwner->ViewportClient;
		if (ViewportClient)
		{
			ViewportClient->RemoveViewportWidgetContent(SharedThis(this));
		}
	}

	// Return focus to game
	if (FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().SetAllUserFocusToGameViewport();
	}
}

FReply SUTNCPlusMenu::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape || InKeyEvent.GetKey() == EKeys::F5)
	{
		ClosePanel();
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

void SUTNCPlusMenu::OnAllowGibChanged(ECheckBoxState NewState)
{
	bAllowGib = (NewState == ECheckBoxState::Checked);
}

void SUTNCPlusMenu::OnShowDeathBloodChanged(ECheckBoxState NewState)
{
	bShowDeathBlood = (NewState == ECheckBoxState::Checked);
}

void SUTNCPlusMenu::OnShowRagdollChanged(ECheckBoxState NewState)
{
	bShowRagdoll = (NewState == ECheckBoxState::Checked);
}

void SUTNCPlusMenu::OnRagdollTimeChanged(float NewValue, ETextCommit::Type CommitType)
{
	// Slider value is the body visibility duration; zero is saved as the legacy 0.01 timer sentinel.
	RagdollTime = FMath::Clamp(NewValue, 0.f, 10.f);
}

void SUTNCPlusMenu::OnShowOwnBeamChanged(ECheckBoxState NewState)
{
	bShowOwnBeam = (NewState == ECheckBoxState::Checked);
}

void SUTNCPlusMenu::OnFootstepVolumeChanged(float NewValue, ETextCommit::Type CommitType)
{
	OwnFootstepVolume = FMath::Clamp(NewValue, 0.f, 1.f);
}

void SUTNCPlusMenu::OnPlayFlagCarrierSoundChanged(ECheckBoxState NewState)
{
	bPlayFlagCarrierSound = (NewState == ECheckBoxState::Checked);
}

void SUTNCPlusMenu::OnScreenshotChanged(ECheckBoxState NewState)
{
	bHighResScreenshotPostMatch = (NewState == ECheckBoxState::Checked);
}

FReply SUTNCPlusMenu::OnSaveClicked()
{
	SaveSettings();
	ClosePanel();
	return FReply::Handled();
}

FReply SUTNCPlusMenu::OnCloseClicked()
{
	ClosePanel();
	return FReply::Handled();
}
