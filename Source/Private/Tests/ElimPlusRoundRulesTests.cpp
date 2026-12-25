#include "NetcodePlus.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ElimPlusGame.h"
#include "TeamArenaCharacter.h"
#include "UTWeapon.h"
#include "UTGameState.h"
#include "UTPlayerState.h"
#include "UTTeamInfo.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Misc/ConfigCacheIni.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElimPlusRoundRulesTest, "NetcodePlus.ElimPlus.RoundRules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FElimPlusRoundRulesTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	TestNotNull(TEXT("Transient world"), World);
	if (!World) return false;
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	AElimPlusGame* Game = World->SpawnActor<AElimPlusGame>();
	AUTGameState* GS = World->SpawnActor<AUTGameState>();
	Game->GameState = GS;
	World->SetGameState(GS);

	// Use an in-memory filename unique to this run. Never edit the server's Mod.ini.
	const FString Ini = FPaths::GameSavedDir() / (FGuid::NewGuid().ToString() + TEXT(".ini"));
	const FString Link = TEXT("/Game/Blueprints/Netcode/NCPLinkGun.NCPLinkGun_C");
	const FString StockLink = TEXT("/Game/RestrictedAssets/Weapons/LinkGun/BP_LinkGun.BP_LinkGun_C");
	Game->LoadRoundStartAmmo(Ini);
	TestEqual(TEXT("Issued classes from the two presets"), Game->RoundStartAmmoByClass.Num(), 15);
	TestEqual(TEXT("Competitive Link default"), Game->RoundStartAmmoByClass.FindRef(Link), 75);
	TestEqual(TEXT("Stock Link default"), Game->RoundStartAmmoByClass.FindRef(StockLink), 100);
	auto NetcodeDefault = [&](const FString& Asset)
	{
		return Game->RoundStartAmmoByClass.FindRef(TEXT("/Game/Blueprints/Netcode/") + Asset + TEXT(".") + Asset + TEXT("_C"));
	};
	TestEqual(TEXT("Competitive Rockets gain a volley"), NetcodeDefault(TEXT("UTNPRocketLauncher")), 14);
	TestEqual(TEXT("Stock Rockets gain a volley"), NetcodeDefault(TEXT("UTNPRocketLauncherStock")), 12);
	TestEqual(TEXT("Competitive Flak gains three shells"), NetcodeDefault(TEXT("NPFlakCannon")), 14);
	TestEqual(TEXT("Stock Flak gains three shells"), NetcodeDefault(TEXT("BP_FlakCannonNC")), 19);
	TestEqual(TEXT("Competitive Sniper gains two shots"), NetcodeDefault(TEXT("UTNPSniper")), 12);
	TestEqual(TEXT("Stock Sniper gains two shots"), NetcodeDefault(TEXT("BP_SniperNC")), 12);
	TestEqual(TEXT("Replacement Lightning gains two shots"), NetcodeDefault(TEXT("UTNPLightningGun")), 12);
	auto SetLink = [&](const TCHAR* Value)
	{
		GConfig->SetString(TEXT("NetcodePlus"), TEXT("ElimLinkStartAmmo"), Value, Ini);
		Game->LoadRoundStartAmmo(Ini);
	};
	SetLink(TEXT(" 87 "));
	TestEqual(TEXT("Override reaches both class paths"), Game->RoundStartAmmoByClass.FindRef(StockLink), 87);
	SetLink(TEXT("0"));
	TestTrue(TEXT("Zero is an explicit empty weapon"), Game->RoundStartAmmoByClass.Contains(Link)
		&& Game->RoundStartAmmoByClass.FindRef(Link) == 0);
	SetLink(TEXT("-1"));
	TestFalse(TEXT("Competitive rollback skips the write"), Game->RoundStartAmmoByClass.Contains(Link));
	TestFalse(TEXT("Stock rollback skips the write"), Game->RoundStartAmmoByClass.Contains(StockLink));
	for (const TCHAR* Invalid : { TEXT(""), TEXT("9junk"), TEXT("-2"), TEXT("2147483648") })
	{
		SetLink(Invalid);
		TestEqual(TEXT("Invalid setting falls back to the class default"), Game->RoundStartAmmoByClass.FindRef(StockLink), 100);
	}
	// Use an actual stock-preset weapon in the character's inventory. This
	// exercises UT's AddAmmo clamp and confirms round grants leave the CDO alone.
	UClass* LinkClass = LoadClass<AUTWeapon>(nullptr, *StockLink);
	TestNotNull(TEXT("Stock Link Blueprint"), LinkClass);
	ATeamArenaCharacter* Pawn = World->SpawnActor<ATeamArenaCharacter>();
	AUTWeapon* Weapon = Pawn && LinkClass ? Cast<AUTWeapon>(Pawn->K2_CreateInventory(LinkClass, false)) : nullptr;
	TestNotNull(TEXT("Issued stock Link"), Weapon);
	if (Weapon)
	{
		const int32 Previous = Weapon->Ammo;
		const int32 Default = LinkClass->GetDefaultObject<AUTWeapon>()->Ammo;
		SetLink(TEXT("2147483647"));
		Game->ApplyRoundStartAmmo(Pawn);
		TestEqual(TEXT("Outside the queue, no grant"), Weapon->Ammo, Previous);
		Game->bAllowPlayerRespawns = true;
		Game->ApplyRoundStartAmmo(Pawn);
		TestEqual(TEXT("Clamp to this weapon's capacity"), Weapon->Ammo, Weapon->MaxAmmo);
		SetLink(TEXT("0"));
		Game->ApplyRoundStartAmmo(Pawn);
		TestEqual(TEXT("Weapon stays in inventory empty"), Weapon->Ammo, 0);
		SetLink(TEXT("-1"));
		Weapon->AddAmmo(7);
		Game->ApplyRoundStartAmmo(Pawn);
		TestEqual(TEXT("Rollback preserves the previous grant"), Weapon->Ammo, 7);
		TestEqual(TEXT("Pickup class defaults preserved"), LinkClass->GetDefaultObject<AUTWeapon>()->Ammo, Default);
		Game->bAllowPlayerRespawns = false;
	}
	GConfig->UnloadFile(Ini);

	// Exercise the real ChangeTeam, solver and team membership on an isolated roster.
	Game->bBalanceTeams = true;
	Game->RatingSystem = MakeUnique<FElimPlusRatingSystem>();
	Game->Teams.Empty();
	for (uint8 Index = 0; Index < 2; ++Index)
	{
		AUTTeamInfo* Team = World->SpawnActor<AUTTeamInfo>();
		Team->TeamIndex = Index;
		Game->Teams.Add(Team);
	}
	auto NewPlayer = [&](int32 Index)
	{
		APlayerController* PC = World->SpawnActor<APlayerController>();
		// This transient world has not run PostInitializeComponents.
		World->AddController(PC);
		AUTPlayerState* PS = World->SpawnActor<AUTPlayerState>();
		PS->SetOwner(PC);
		PS->PlayerName = FString::Printf(TEXT("Roster%d"), Index);
		PC->PlayerState = PS;
		GS->PlayerArray.AddUnique(PS);
		return PC;
	};
	TArray<APlayerController*> Players;
	for (int32 Index = 0; Index < 8; ++Index)
	{
		APlayerController* PC = NewPlayer(Index);
		Game->Teams[Index % 2]->AddToTeam(PC);
		CastChecked<AUTPlayerState>(PC->PlayerState)->bPendingTeamSwitch = true;
		Players.Add(PC);
	}
	if (Weapon)
	{
		Game->bAllowPlayerRespawns = true;
		Players[0]->SetPawn(Pawn);
		Weapon->AddAmmo(-Weapon->Ammo);
		Game->LoadRoundStartAmmo(Ini);
		Game->RestartPlayer(Players[0]);
		TestEqual(TEXT("Restart on a living pawn cannot refill its Link"), Weapon->Ammo, 0);
		Players[0]->SetPawn(nullptr);
		Game->bAllowPlayerRespawns = false;
	}
	// Equal ratings tie toward team zero with raw headcounts. Team one's member
	// must still be seated back on team one, otherwise a 4v4 becomes a 5v3.
	TestEqual(TEXT("Picker counts departure first"),
		Game->PickBalancedTeam(CastChecked<AUTPlayerState>(Players[1]->PlayerState), 0), uint8(1));
	Game->RebalanceTeamsForMatchStart();
	TestTrue(TEXT("Successful assignment locks the opening roster"), Game->bOpeningTeamsLocked);
	for (APlayerController* PC : Players)
	{
		AUTPlayerState* PS = CastChecked<AUTPlayerState>(PC->PlayerState);
		TestFalse(TEXT("Pending pre-balance request cleared"), !!PS->bPendingTeamSwitch);
		TestFalse(TEXT("Assigned player cannot switch during opening"), Game->ChangeTeam(PC, 1 - PS->Team->TeamIndex, true));
		TestFalse(TEXT("Blocked request is not queued"), !!PS->bPendingTeamSwitch);
	}
	TestEqual(TEXT("Red stays at four"), Game->Teams[0]->GetSize(), uint32(4));
	TestEqual(TEXT("Blue stays at four"), Game->Teams[1]->GetSize(), uint32(4));

	// Deck regression. The opening roster is full even if the session's
	// counter is low and a spectator disconnects during the preview.
	const FString SavedOptions = Game->OptionsString;
	const int32 SavedCount = Game->NumPlayers;
	Game->OptionsString = TEXT("?MaxPlayers=8?MaxSpectators=2");
	Game->NumPlayers = 7;
	APlayerController* Viewer = NewPlayer(100);
	Viewer->PlayerState->bOnlySpectator = true;
	TestTrue(TEXT("Eight humans plus a viewer block a ninth player"), Game->IsPlayerLoginFull(TEXT("?SpectatorOnly=0")));
	TestFalse(TEXT("Viewer requests still go to stock spectator approval"), Game->IsPlayerLoginFull(TEXT("?SpectatorOnly=1")));
	Viewer->Destroy();
	TestTrue(TEXT("A spectator departure cannot open a player slot"), Game->IsPlayerLoginFull(TEXT("")));
	TestTrue(TEXT("Client options cannot raise the cap"), Game->IsPlayerLoginFull(TEXT("?MaxPlayers=16")));

	AUTPlayerState* Member = CastChecked<AUTPlayerState>(Players[0]->PlayerState);
	const bool bWasSpectating = Member->bIsSpectator;
	Member->bIsSpectator = true;
	TestTrue(TEXT("Eliminated players keep their slot"), Game->IsPlayerLoginFull(TEXT("")));
	Member->bOnlySpectator = true;
	TestFalse(TEXT("Seven humans and a spectator leave a player slot"), Game->IsPlayerLoginFull(TEXT("")));
	Member->bOnlySpectator = false;
	Member->bIsSpectator = bWasSpectating;
	Member->bIsInactive = true;
	TestFalse(TEXT("Inactive records do not block a replacement"), Game->IsPlayerLoginFull(TEXT("")));
	Member->bIsInactive = false;
	Member->bIsABot = true;
	TestFalse(TEXT("Fill bots leave room for humans"), Game->IsPlayerLoginFull(TEXT("")));
	Member->bIsABot = false;
	Member->bIsDemoRecording = true;
	TestFalse(TEXT("The demo recorder does not occupy a slot"), Game->IsPlayerLoginFull(TEXT("")));
	Member->bIsDemoRecording = false;

	Game->OptionsString = TEXT("?MaxPlayers=10");
	TestFalse(TEXT("Five per side allows a ninth player"), Game->IsPlayerLoginFull(TEXT("")));
	Game->OptionsString = TEXT("?MaxPlayers=6");
	TestTrue(TEXT("Already over capacity blocks further joins"), Game->IsPlayerLoginFull(TEXT("")));
	Game->OptionsString = TEXT("?MaxPlayers=0");
	TestFalse(TEXT("Zero retains stock unlimited semantics"), Game->IsPlayerLoginFull(TEXT("")));
	Game->OptionsString = SavedOptions;
	Game->NumPlayers = SavedCount;

	AUTTeamInfo* ShortTeam = CastChecked<AUTPlayerState>(Players[0]->PlayerState)->Team;
	ShortTeam->RemoveFromTeam(Players[0]);
	APlayerController* Arrival = NewPlayer(8);
	TestTrue(TEXT("Unassigned arrival is admitted"), Game->ChangeTeam(Arrival, 1 - ShortTeam->TeamIndex, false));
	TestTrue(TEXT("The smaller side receives the arrival"), CastChecked<AUTPlayerState>(Arrival->PlayerState)->Team == ShortTeam);

	Game->OnAllPlayersSpawned();
	TestFalse(TEXT("Opening lock expires after the spawn queue"), Game->bOpeningTeamsLocked);
	Game->bBalanceTeams = false;
	Game->bOpeningTeamsLocked = true;
	TestTrue(TEXT("Disabled balance preserves team choice"), Game->ChangeTeam(Arrival, 1 - ShortTeam->TeamIndex, true));

	GEngine->DestroyWorldContext(World);
	World->DestroyWorld(false);
	return true;
}

#endif
