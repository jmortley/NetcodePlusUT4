// NCPlusHUDWidget_Spectator.cpp - see header.
#include "NCPlusHUDWidget_Spectator.h"

#include "NCReadyUp.h"
#include "UTCharacter.h"
#include "UTDemoRecSpectator.h"
#include "UTHUD.h"
#include "UTGameState.h"
#include "UTPlayerController.h"
#include "UTPlayerState.h"

UNCPlusHUDWidget_Spectator::UNCPlusHUDWidget_Spectator(const FObjectInitializer& OI)
	: Super(OI)
{
}

bool UNCPlusHUDWidget_Spectator::ShouldDraw_Implementation(bool bShowScores)
{
	// Stock checks AreMenusOpen() before !HasMatchStarted(), enumerating all
	// UMG widgets even when the menu result cannot change this decision.
	AUTPlayerController* PC = UTHUDOwner ? UTHUDOwner->UTPlayerOwner : nullptr;
	if (!PC || !UTGameState || !UTGameState->HasMatchStarted() || PC->IsA<AUTDemoRecSpectator>())
	{
		return Super::ShouldDraw_Implementation(bShowScores);
	}

	AUTPlayerState* PS = PC->UTPlayerState;
	if (!PS || UTGameState->GetMatchState() == MatchState::PlayerIntro)
	{
		return false;
	}
	return UTGameState->IsMatchIntermission() || UTGameState->HasMatchEnded()
		|| PS->bOnlySpectator || PS->bOutOfLives
		|| (UTCharacterOwner ? UTCharacterOwner->IsDead() : PC->GetPawn() == nullptr);
}

FText UNCPlusHUDWidget_Spectator::GetSpectatorMessageText(FText& ShortMessage)
{
	AUTPlayerState* PS = UTHUDOwner && UTHUDOwner->UTPlayerOwner
		? UTHUDOwner->UTPlayerOwner->UTPlayerState
		: nullptr;
	ANCReadyUpState* ReadyState = ANCReadyUpState::Find(GetWorld());
	if (ReadyState != nullptr && UTGameState != nullptr
		&& UTGameState->GetMatchState() == MatchState::WaitingToStart
		&& PS != nullptr && (PS->bCaster || PS->bOnlySpectator))
	{
		// Do not retain stock's "Press Enter" secondary text: ready-up has no
		// caster/host bypass, and the countdown is irreversible once locked.
		ShortMessage = FText::GetEmpty();
		if (ReadyState->bCountdownLocked)
		{
			return NSLOCTEXT("NCPlusReadyUp", "SpectatorMatchStarting",
				"Match is about to start");
		}

		FFormatNamedArguments Args;
		Args.Add(TEXT("ReadyCount"), FText::AsNumber(ReadyState->ReadyCount));
		Args.Add(TEXT("EligibleCount"), FText::AsNumber(ReadyState->EligibleCount));
		return FText::Format(NSLOCTEXT("NCPlusReadyUp", "SpectatorReadyCount",
			"{ReadyCount} / {EligibleCount} players ready"), Args);
	}

	return Super::GetSpectatorMessageText(ShortMessage);
}
