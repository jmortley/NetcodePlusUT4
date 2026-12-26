#include "UTPlusSniper.h"
#include "NCFireDiagnostics.h"
#include "UnrealTournament.h"
#include "UTProj_Sniper.h"
#include "UTWeaponStateZooming.h"
#include "UTBot.h"
#include "StatNames.h"
#include "Net/UnrealNetwork.h"
#include "HAL/IConsoleManager.h"
#include "NCWeaponColorSettings.h"
#include "Engine/DemoNetDriver.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Particles/ParticleSystemComponent.h"

// ── Headshot calibration (server-side validation; live-tunable for dogfood) ──
// The secure client-informed head check below places a NORMAL sphere at the client's
// rendered-head offset, clamped into [HeadBandHigh..HeadBandLow] below the rewound
// capsule top (ncp.DebugHeads visualises it). HeadSlack widens that sphere by ~(target
// speed x rewind time) so an honest headshot still regs when the under-rewind error
// exceeds the head radius at high ping — velocity-gated (stationary -> 0, no torso
// upgrade) and hard-capped. Server-side only; no client sync needed.
static TAutoConsoleVariable<float> CVarHeadBandLow(   TEXT("ncp.HeadBandLow"),   45.f, TEXT("Head-sphere centre lower bound: capsule top minus this many uu."));
static TAutoConsoleVariable<float> CVarHeadBandHigh(  TEXT("ncp.HeadBandHigh"),   5.f, TEXT("Head-sphere centre upper bound: capsule top minus this many uu."));
static TAutoConsoleVariable<float> CVarHeadBandXY(    TEXT("ncp.HeadBandXY"),    22.f, TEXT("Max head-sphere centre offset off the capsule axis (uu)."));

// A hub can tighten the allowed band. A wider first pass must never widen
// the final correction's safety limits.
bool NCGetHeadCorrectionBand(float& Low, float& High, float& XY)
{
    Low=CVarHeadBandLow.GetValueOnGameThread();
    High=CVarHeadBandHigh.GetValueOnGameThread();
    XY=CVarHeadBandXY.GetValueOnGameThread();
    if (!FMath::IsFinite(Low) || !FMath::IsFinite(High) || !FMath::IsFinite(XY)) return false;
    Low=FMath::Min(Low,45.f);
    High=FMath::Max(High,5.f);
    XY=FMath::Min(XY,22.f);
    return High<=Low && XY>=0.f;
}
static TAutoConsoleVariable<float> CVarHeadSlackScale(TEXT("ncp.HeadSlackScale"), 1.f, TEXT("High-ping head slack = targetSpeed * rewindTime * this (0 disables)."));
static TAutoConsoleVariable<float> CVarHeadSlackMax(  TEXT("ncp.HeadSlackMax"),  25.f, TEXT("Hard cap (uu) on the high-ping head slack added to the sphere radius."));

static const FName NAME_NCSniperBeamColor(TEXT("Beam1"));
static const FName NAME_NCLightningDissipationColor(TEXT("DissipationColor"));
static const FName NAME_NCLightningElectricColor(TEXT("Elec"));
static const FName NAME_NCLightningPlasmaHot(TEXT("Plasma_Hot"));
static const FName NAME_NCLightningPlasmaCold(TEXT("Plasma_Cold"));
static const FName NAME_NCLightningEmitterOne(TEXT("ParticleEmitter1"));
static const FName NAME_NCLightningEmitterTwo(TEXT("ParticleEmitter2"));


AUTPlusSniper::AUTPlusSniper(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer.SetDefaultSubobjectClass<UUTWeaponStateZooming>(TEXT("FiringState1")))
	, CachedLightningBeamMID(nullptr)
	, CachedLightningBeamSourceMaterial(nullptr)
	, CachedLightningBeamColorGeneration(0)
	, bDispatchingZoomStart(false)
{
	// Standard Sniper Properties (From UTWeap_Sniper)
	DefaultGroup = 9;
	BringUpTime = 0.45f;
	PutDownTime = 0.4f;
	
	StoppedHeadshotScale = 1.1f;
	SlowHeadshotScale = 1.1f;
	AimedHeadshotScale = 1.1f;
	RunningHeadshotScale = 1.1f;
	
	HeadshotDamage = 125;
	BlockedHeadshotDamage = 45;
	
	ProjClass.Insert(AUTProj_Sniper::StaticClass(), 0);
	FOVOffset = FVector(0.1f, 1.f, 1.7f);
	HUDIcon = MakeCanvasIcon(HUDIcon.Texture, 726, 532, 165, 51);
	
	bPrioritizeAccuracy = true;
	BaseAISelectRating = 0.7f;
	BasePickupDesireability = 0.63f;
	
	FiringViewKickback = 0.f;
	FiringViewKickbackY = 0.f;
	bSniping = true;
	HUDViewKickback = FVector2D(0.f, 0.2f);

	KillStatsName = NAME_SniperKills;
	AltKillStatsName = NAME_SniperHeadshotKills;
	DeathStatsName = NAME_SniperDeaths;
	AltDeathStatsName = NAME_SniperHeadshotDeaths;
	HitsStatsName = NAME_SniperHits;
	ShotsStatsName = NAME_SniperShots;
	
	bCheckHeadSphere = true;
	bCheckMovingHeadSphere = true;
	bIgnoreShockballs = true;
	bTrackHitScanReplication = true;

	WeaponCustomizationTag = EpicWeaponCustomizationTags::Sniper;
	WeaponSkinCustomizationTag = EpicWeaponSkinCustomizationTags::Sniper;
	
	TutorialAnnouncements.Add(TEXT("PriSniper"));
	TutorialAnnouncements.Add(TEXT("SecSniper"));
	HighlightText = NSLOCTEXT("Weapon", "SniperHighlightText", "One Man One Bullet");
	
	LowMeshOffset = FVector(0.f, 0.f, -5.f);
	VeryLowMeshOffset = FVector(0.f, 0.f, -11.f);
}

void AUTPlusSniper::StartFire(uint8 FireModeNum)
{
    NCFireDiagnostics::FInputScope TraceInput(this, FireModeNum, true);
	UUTWeaponStateFiring* const RequestedState = FiringState.IsValidIndex(FireModeNum)
		? FiringState[FireModeNum] : nullptr;
	const bool bExplicitZoomStart = RequestedState != nullptr
		&& RequestedState->IsA(UUTWeaponStateZooming::StaticClass());
	const bool bWasDispatchingZoomStart = bDispatchingZoomStart;
	bDispatchingZoomStart = bDispatchingZoomStart || bExplicitZoomStart;
	Super::StartFire(FireModeNum);
	bDispatchingZoomStart = bWasDispatchingZoomStart;
}

void AUTPlusSniper::StateChanged()
{
	Super::StateChanged();

	if (bDispatchingZoomStart || UTOwner == nullptr
		|| !UTOwner->IsLocallyControlled() || UTOwner->GetWeapon() != this)
	{
		return;
	}

	const uint8 FireModeNum = CurrentFireMode;
	UUTWeaponStateFiring* const EnteredState = FiringState.IsValidIndex(FireModeNum)
		? FiringState[FireModeNum] : nullptr;
	if (EnteredState == nullptr || CurrentState != EnteredState
		|| !EnteredState->IsA(UUTWeaponStateZooming::StaticClass())
		|| !UTOwner->IsPendingFire(FireModeNum)
		|| ZoomState != EZoomState::EZS_NotZoomed)
	{
		return;
	}

	// Stock ActiveState carries a held button across equip by entering the
	// pending firing state directly. Ordinary firing states act in BeginState,
	// but Zooming requires this edge callback and otherwise leaves the FOV alone.
	EnteredState->PendingFireStarted();
}

void AUTPlusSniper::ApplyHitscanBeamColor(UParticleSystemComponent* Effect, ENCHitscanBeamColorProfile Profile)
{
	UWorld* World = GetWorld();
	if (Effect == nullptr || Effect->IsPendingKill() || World == nullptr || GetNetMode() == NM_DedicatedServer
		|| UTOwner == nullptr || !UTOwner->IsLocallyControlled() || !UTOwner->IsPlayerControlled()
		|| !ShouldPlay1PVisuals())
	{
		return;
	}
	// IsPlayerControlled keeps locally simulated listen-server bots from
	// inheriting the host player's process-local preference.

	// Player preferences are intentionally local-only. Do not recolor replay
	// playback from the viewer's current config; live demo recording is fine.
	UDemoNetDriver* DemoNetDriver = World->DemoNetDriver;
	if (DemoNetDriver != nullptr && DemoNetDriver->IsPlaying())
	{
		return;
	}

	const FNCWeaponColorSnapshot& Snapshot = NCWeaponColors::GetSnapshot();
	if (!Snapshot.bHasHitscanColor)
	{
		return;
	}
	FLinearColor BeamColor = Snapshot.HitscanColor;
	const bool bNearlyBlack = BeamColor.R <= 0.01f && BeamColor.G <= 0.01f && BeamColor.B <= 0.01f;

	switch (Profile)
	{
	case ENCHitscanBeamColorProfile::Sniper:
		if (bNearlyBlack)
		{
			BeamColor = FLinearColor(0.945f, 0.067977f, 0.f, 1.f);
		}
		Effect->SetColorParameter(NAME_NCSniperBeamColor, BeamColor);
		return;

	case ENCHitscanBeamColorProfile::LightningGun:
		if (bNearlyBlack)
		{
			BeamColor = FLinearColor(0.f, 0.918349f, 1.f, 1.f);
		}
		break;

	default:
		return;
	}

	Effect->SetColorParameter(NAME_NCLightningDissipationColor, BeamColor);
	Effect->SetColorParameter(NAME_NCLightningElectricColor, BeamColor);

	UMaterialInterface* SourceMaterial = Effect->GetMaterial(1);
	if (SourceMaterial == CachedLightningBeamMID)
	{
		SourceMaterial = CachedLightningBeamSourceMaterial;
	}
	if (SourceMaterial == nullptr)
	{
		return;
	}

	if (CachedLightningBeamMID == nullptr
		|| CachedLightningBeamSourceMaterial != SourceMaterial
		|| CachedLightningBeamColorGeneration != Snapshot.Generation)
	{
		UMaterialInstanceDynamic* NewMID = UMaterialInstanceDynamic::Create(SourceMaterial, this);
		if (NewMID == nullptr)
		{
			CachedLightningBeamMID = nullptr;
			CachedLightningBeamSourceMaterial = nullptr;
			return;
		}

		NewMID->SetVectorParameterValue(NAME_NCLightningPlasmaHot, BeamColor);
		NewMID->SetVectorParameterValue(NAME_NCLightningPlasmaCold, BeamColor);
		NewMID->SetVectorParameterValue(NAME_NCLightningEmitterOne, BeamColor);
		NewMID->SetVectorParameterValue(NAME_NCLightningEmitterTwo, BeamColor);

		CachedLightningBeamMID = NewMID;
		CachedLightningBeamSourceMaterial = SourceMaterial;
		CachedLightningBeamColorGeneration = Snapshot.Generation;
	}

	Effect->SetMaterial(1, CachedLightningBeamMID);
}


void AUTPlusSniper::ClientNotifyImpressive_Implementation()
{
	OnImpressive();
}

void AUTPlusSniper::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(AUTPlusSniper, ImpressiveStreak);
}


float AUTPlusSniper::GetHeadshotScale(AUTCharacter* HeadshotTarget) const
{
	if (HeadshotTarget && HeadshotTarget->UTCharacterMovement && HeadshotTarget->UTCharacterMovement->bIsFloorSliding)
	{
		return RunningHeadshotScale;
	}
	if ((GetUTOwner()->GetVelocity().Size() <= GetUTOwner()->GetCharacterMovement()->MaxWalkSpeedCrouched + 1.0f) &&
		(GetUTOwner()->bIsCrouched || GetUTOwner()->GetCharacterMovement() == NULL || GetUTOwner()->GetCharacterMovement()->GetCurrentAcceleration().Size() < GetUTOwner()->GetCharacterMovement()->MaxWalkSpeedCrouched + 1.0f))
	{
		return (GetUTOwner()->GetVelocity().Size() < 10.f) ? StoppedHeadshotScale : SlowHeadshotScale;
	}
	else if (GetUTOwner()->GetCharacterMovement()->GetCurrentAcceleration().IsZero())
	{
		return AimedHeadshotScale;
	}
	else
	{
		return RunningHeadshotScale;
	}
}

AUTProjectile* AUTPlusSniper::FireProjectile()
{
	AUTProj_Sniper* SniperProj = Cast<AUTProj_Sniper>(Super::FireProjectile());
	if (SniperProj != NULL)
	{
		SniperProj->HeadScaling *= GetHeadshotScale(nullptr);
	}
	return SniperProj;
}

void AUTPlusSniper::FireInstantHit(bool bDealDamage, FHitResult* OutHit)
{
	bool bHitEnemyPawn = false;
	// ----------------------------------------------------------------------
	// PART 1: TRACE SETUP (Matches UTWeaponFix)
	// ----------------------------------------------------------------------
	checkSlow(InstantHitInfo.IsValidIndex(CurrentFireMode));

	const FVector SpawnLocation = GetFireStartLoc();
	const FRotator SpawnRotation = GetAdjustedAim(SpawnLocation);
	const FVector FireDir = SpawnRotation.Vector();
	const FVector EndTrace = SpawnLocation + FireDir * InstantHitInfo[CurrentFireMode].TraceRange;

	FHitResult Hit;
	AUTPlayerController* UTPC = UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : NULL;
	AUTPlayerState* PS = (UTOwner && UTOwner->Controller) ? Cast<AUTPlayerState>(UTOwner->Controller->PlayerState) : NULL;

	// Critical: Use the Fix's Hit Validation time (120ms rewind limit)
	float PredictionTime = GetHitValidationPredictionTime();

	// A head-radius pad can touch the firing line around a wall even though the
	// unpadded head sphere is not reachable. Match stock's padded-body safeguard:
	// only padding-only rescues pay this extra query, and the endpoint is the
	// surface of the unpadded validation sphere rather than the expanded one.
	auto HasClearPathToHeadSphereSurface = [&](const FVector& LineEnd,
		const FVector& HeadCentre, float UnpaddedHeadRadius)
	{
		const FVector ClosestPoint = FMath::ClosestPointOnSegment(
			HeadCentre, SpawnLocation, LineEnd);
		const FVector SurfaceDirection =
			(ClosestPoint - HeadCentre).GetSafeNormal();
		if (UnpaddedHeadRadius <= 0.f || SurfaceDirection.IsNearlyZero())
		{
			return false;
		}

		const FVector PointToCheck = HeadCentre +
			UnpaddedHeadRadius * SurfaceDirection;
		FCollisionQueryParams QueryParams(GetClass()->GetFName(), true, UTOwner);
		FHitResult OutsideHeadHit;
		return !GetWorld()->LineTraceSingleByChannel(OutsideHeadHit,
			SpawnLocation, PointToCheck, COLLISION_TRACE_WEAPONNOCHARACTER,
			QueryParams);
	};

	// This calls UTWeaponFix::HitScanTrace, which now handles the detailed rewinding
	HitScanTrace(SpawnLocation, EndTrace, InstantHitInfo[CurrentFireMode].TraceHalfSize, Hit, PredictionTime);
	extern bool NCFrameValidateUpgrade(AUTWeaponFix*, AUTCharacter*, bool, float, bool, FVector*);
	extern FVector NCFrameHeadBody(AUTWeaponFix*, AUTCharacter*, float, float&);
	extern bool NCFrameSlideContact(AUTPlusSniper*, AUTCharacter*, AUTCharacter*&, FVector&);
	AUTCharacter* VerifiedSlideHead = nullptr;
	AUTCharacter* Primary = Cast<AUTCharacter>(Hit.Actor.Get());
	FVector SlideEntry = FVector::ZeroVector;
	const bool bSlideResolved = UTOwner && Role == ROLE_Authority && bDealDamage &&
		!Hit.bStartPenetrating && !bLastUnclaimedRenderDemoted &&
		(Primary || !Cast<APawn>(Hit.Actor.Get())) && CanHeadShot() &&
		NCFrameSlideContact(this, Primary, VerifiedSlideHead, SlideEntry);
	if (bSlideResolved)
	{
		// A blocked contact consumes the shot without assigning a damage actor.
		if (VerifiedSlideHead)
			Hit = FHitResult(VerifiedSlideHead, VerifiedSlideHead->GetCapsuleComponent(), SlideEntry, -FireDir);
		else
		{
			Hit = FHitResult();
			Hit.Location = Hit.ImpactPoint = SlideEntry;
		}
	}

	// ----------------------------------------------------------------------
	// PART 3: SNIPER SPECIFIC HEAD SEARCH (Standard UT Sniper logic)
	// ----------------------------------------------------------------------
	// Do a second search specifically for the Head Sphere if the capsule miss was close
	/* stock code
	if (UTOwner && Cast<AUTCharacter>(Hit.Actor.Get()) == NULL)
	{
		AUTCharacter* AltTarget = Cast<AUTCharacter>(UUTGameplayStatics::ChooseBestAimTarget(GetUTOwner()->Controller, SpawnLocation, FireDir, 0.7f, (Hit.Location - SpawnLocation).Size(), 150.0f, AUTCharacter::StaticClass()));
		if (AltTarget != NULL && AltTarget->IsHeadShot(SpawnLocation, FireDir, GetHeadshotScale(AltTarget), UTOwner, PredictionTime))
		{
			Hit = FHitResult(AltTarget, AltTarget->GetCapsuleComponent(), SpawnLocation + FireDir * ((AltTarget->GetHeadLocation() - SpawnLocation).Size() - AltTarget->GetCapsuleComponent()->GetUnscaledCapsuleRadius()), -FireDir);
		}
	}
	*/
	// bLastUnclaimedRenderDemoted: the base HitScanTrace demoted this ray's
	// unclaimed pawn hit at the render-time check (ncp.UnclaimedRenderGate).
	// The secondary head search must not resurrect it — the same ray would be
	// re-tested against the head sphere at the PRIMARY rewind time, undoing
	// the demotion (Codex audit blocker, 2026-07-26).
	if (!bSlideResolved && UTOwner && Cast<AUTCharacter>(Hit.Actor.Get()) == NULL && !bLastUnclaimedRenderDemoted)
	{
		// Find potential head targets using Epic's ChooseBestAimTarget
		AUTCharacter* AltTarget = Cast<AUTCharacter>(UUTGameplayStatics::ChooseBestAimTarget(
			GetUTOwner()->Controller, SpawnLocation, FireDir, 0.7f,
			(Hit.Location - SpawnLocation).Size(), 150.0f, AUTCharacter::StaticClass()));

		if (IsLiveHitscanTarget(AltTarget) && IsServerRateTargetHistoryValid(AltTarget, PredictionTime))
		{
			// Calculate effective head scale
			const float UnpaddedHeadScale = GetHeadshotScale(AltTarget);
			float EffectiveHeadScale = UnpaddedHeadScale;

			// Apply padding for client-claimed targets
			if (AltTarget == ReceivedHitScanHitChar)
			{
				bool bTargetMoving = !AltTarget->GetVelocity().IsNearlyZero(10.0f);
				float HeadPadding = bTargetMoving ? HeadSphereHitPadding : HeadSphereHitPaddingStationary;

				// Convert padding to scale factor: NewRadius = OldRadius * NewScale
				// OldRadius + Padding = OldRadius * NewScale
				// NewScale = (OldRadius + Padding) / OldRadius = 1 + Padding/OldRadius
				// Extra padding for vertical movement (falling/dodging)
				bool bVerticalMovement = FMath::Abs(AltTarget->GetVelocity().Z) > 300.f;
				if (bVerticalMovement)
				{
					HeadPadding *= 1.2f;  // 20% more padding during vertical movement
				}
				if (AltTarget->HeadRadius > 0.f)
				{
					float PaddingAsScale = HeadPadding / (AltTarget->HeadRadius * AltTarget->HeadScale);
					EffectiveHeadScale += PaddingAsScale;
				}
			}

			// NOW IsHeadShot will properly rewind (with our TeamArenaCharacter fix).
			// Preserve ordinary headshots exactly; only a hit introduced by the
			// extra radius must have clear world LOS to the unpadded head surface.
			const bool bEffectiveHeadHit = AltTarget->IsHeadShot(SpawnLocation,
				FireDir, EffectiveHeadScale, UTOwner, PredictionTime);
			const bool bUnpaddedHeadHit = bEffectiveHeadHit &&
				AltTarget->IsHeadShot(SpawnLocation, FireDir, UnpaddedHeadScale,
					UTOwner, PredictionTime);
			const FVector RewoundHeadLoc = AltTarget->GetHeadLocation(PredictionTime);
			const float UnpaddedHeadRadius = AltTarget->HeadRadius *
				AltTarget->HeadScale * UnpaddedHeadScale;
			extern bool NCFrameAllowHead(AUTWeaponFix*, AUTCharacter*, const FVector&, float);
			const bool bSecondaryCandidate = bEffectiveHeadHit && (bUnpaddedHeadHit ||
				HasClearPathToHeadSphereSurface(Hit.Location, RewoundHeadLoc,
					UnpaddedHeadRadius));
			// The historical slide search has already run once. The ordinary
			// selector cannot create a second attempt at another time.
			if (NCFrameValidateUpgrade(this, AltTarget, bSecondaryCandidate, UnpaddedHeadRadius,
				true, nullptr)
				&& NCFrameAllowHead(this, AltTarget, RewoundHeadLoc, UnpaddedHeadRadius))
			{
				float HitDist = (RewoundHeadLoc - SpawnLocation).Size()
					- AltTarget->GetCapsuleComponent()->GetUnscaledCapsuleRadius();
				Hit = FHitResult(AltTarget, AltTarget->GetCapsuleComponent(),
					SpawnLocation + FireDir * FMath::Max(0.f, HitDist), -FireDir);

#if !UE_BUILD_SHIPPING
				if (Role == ROLE_Authority)
				{
					UE_LOG(LogTemp, Verbose, TEXT("[Sniper] Secondary head hit on %s, Scale=%.2f (base %.2f + padding)"),
						*AltTarget->GetName(), EffectiveHeadScale, GetHeadshotScale(AltTarget));
				}
#endif
			}
		}
	}

	// ----------------------------------------------------------------------
	// PART 4: SERVER SIDE VISUALS & WARNINGS
	// ----------------------------------------------------------------------
	if (Role == ROLE_Authority)
	{
		if (PS && (ShotsStatsName != NAME_None))
		{
			PS->ModifyStatsValue(ShotsStatsName, 1);
		}
		uint8 FlashExtra = 0;
		if (Hit.Actor.Get() != nullptr && Cast<APawn>(Hit.Actor.Get()) != nullptr)
		{
			FlashExtra = 1;
		}

		UTOwner->SetFlashLocation(Hit.Location, CurrentFireMode);
		UTOwner->SetFlashExtra(FlashExtra, CurrentFireMode);
		UTOwner->ForceNetUpdate();

		// Warn Bots
		if (UTPC != NULL)
		{
			APawn* PawnTarget = Cast<APawn>(Hit.Actor.Get());
			if (bDealDamage && PawnTarget != NULL)
			{
				AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
				if (EnemyBot != NULL) EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
			}
		}
		else if (bDealDamage)
		{
			AUTBot* B = UTOwner ? Cast<AUTBot>(UTOwner->Controller) : nullptr;
			if (B != NULL)
			{
				APawn* PawnTarget = Cast<APawn>(Hit.Actor.Get());
				if (PawnTarget == NULL) PawnTarget = Cast<APawn>(B->GetTarget());
				if (PawnTarget != NULL)
				{
					AUTBot* EnemyBot = Cast<AUTBot>(PawnTarget->Controller);
					if (EnemyBot != NULL) EnemyBot->ReceiveInstantWarning(UTOwner, FireDir);
				}
			}
		}
	}
	else 
	{
		// CLIENT SIDE VISUALS
		if (PredictionTime > 0.f)
		{
			PlayPredictedImpactEffects(Hit.Location);
		}
		else
		{
			// Ensure 0ms prediction (Instant Hit) still draws the beam locally!
			UTOwner->SetFlashLocation(Hit.Location, CurrentFireMode);
		}
	}


	// ----------------------------------------------------------------------
	// PART 5: DAMAGE CALCULATION (Sniper Specific Logic)
	// ----------------------------------------------------------------------
	AUTCharacter* DamageCharacter = Cast<AUTCharacter>(Hit.Actor.Get());
	if (Hit.Actor != NULL && Hit.Actor->bCanBeDamaged && bDealDamage &&
		(DamageCharacter == nullptr || IsLiveHitscanTarget(DamageCharacter)))
	{
		int32 Damage = GetHitScanDamage();
		TSubclassOf<UDamageType> DamageType = InstantHitInfo[CurrentFireMode].DamageType;
		bool bIsHeadShot = false;
		bool bBlockedHeadshot = false;
		AUTCharacter* C = DamageCharacter;
		const bool bHitPawn = Cast<APawn>(Hit.Actor.Get()) != nullptr; // before TakeDamage can gib it

		if (C != NULL && CanHeadShot())
		{
			// Calculate effective head scale with padding (same as Part 3)
			const float UnpaddedHeadScale = GetHeadshotScale(C);
			float EffectiveHeadScale = UnpaddedHeadScale;

			if (C == ReceivedHitScanHitChar)
			{
				bool bTargetMoving = !C->GetVelocity().IsNearlyZero(10.0f);
				float HeadPadding = bTargetMoving ? HeadSphereHitPadding : HeadSphereHitPaddingStationary;

				bool bVerticalMovement = FMath::Abs(C->GetVelocity().Z) > 300.f;
				if (bVerticalMovement)
				{
					HeadPadding *= 1.2f;
				}

				if (C->HeadRadius > 0.f)
				{
					float PaddingAsScale = HeadPadding / (C->HeadRadius * C->HeadScale);
					EffectiveHeadScale += PaddingAsScale;
				}
			}

			// 327 client-informed headshot (SECURE): when the client reported WHERE it rendered the head
			// (an offset from the target body, from its rendered mesh head bone), validate a NORMAL-size
			// head sphere placed at that client-informed centre — but CLAMP the centre into the plausible
			// head band of the REWOUND capsule first. Precise (the sphere sits at the forced model's actual
			// rendered head, not a fixed capsule point) AND safe (normal radius + clamped centre => a torso
			// hit can't be upgraded; a chest/feet claim is clamped back to the real head region). NO 2.5x
			// inflation. Unclaimed / resent shots fall back to the stock capsule-relative head check.
			// Calibrate the band with ncp.DebugHeads.
			// A server-only historical slide contact already passed the unpadded
			// head and ordering checks. Retain the same helmet and damage handling.
			bool bHead = (C == VerifiedSlideHead);
			if (!bHead && C == ReceivedHitScanHitChar && !ReceivedHeadOffset.IsZero())
			{
				const float kHeadBandLow  = CVarHeadBandLow.GetValueOnGameThread();   // centre within top [High..Low]u of capsule
				const float kHeadBandHigh = CVarHeadBandHigh.GetValueOnGameThread();
				const float kHeadBandXY   = CVarHeadBandXY.GetValueOnGameThread();    // ~head radius off the capsule axis
				float HH = C->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
				const FVector BodyCentre = NCFrameHeadBody(this, C, PredictionTime, HH);
				FVector Off = ReceivedHeadOffset;
				Off.Z = FMath::Clamp(Off.Z, HH - kHeadBandLow, HH - kHeadBandHigh);
				Off.X = FMath::Clamp(Off.X, -kHeadBandXY, kHeadBandXY);
				Off.Y = FMath::Clamp(Off.Y, -kHeadBandXY, kHeadBandXY);
				const FVector HeadCentre = BodyCentre + Off;
				// High-ping slack: the rewound capsule can reconstruct ~(target speed x rewind time)
				// off from where the client saw the head; widen the sphere by that much so an honest
				// headshot regs, velocity-gated (stationary -> 0, so a still target can't upgrade a
				// torso hit) and hard-capped. ncp.HeadSlackScale / ncp.HeadSlackMax tune it live.
				const float HeadSlack = FMath::Clamp(
					C->GetVelocity().Size() * PredictionTime * CVarHeadSlackScale.GetValueOnGameThread(),
					0.f, CVarHeadSlackMax.GetValueOnGameThread());
				// EffectiveHeadScale already carries the moving-target padding; only the CENTRE moves
				// to the client-rendered head, plus the bounded high-ping slack on the radius. No 2.5x.
				const float HeadDistance =
					FMath::PointDistToLine(HeadCentre, FireDir, Hit.Location);
				const float UnpaddedHeadRadius = C->HeadRadius * C->HeadScale *
					UnpaddedHeadScale;
				const float EffectiveHeadRadius = C->HeadRadius * C->HeadScale *
					EffectiveHeadScale + HeadSlack;
				const bool bEffectiveHeadHit = HeadDistance < EffectiveHeadRadius;
				const bool bUnpaddedHeadHit = bEffectiveHeadHit &&
					HeadDistance < UnpaddedHeadRadius;
				bHead = bEffectiveHeadHit && (bUnpaddedHeadHit ||
					HasClearPathToHeadSphereSurface(Hit.Location, HeadCentre,
						UnpaddedHeadRadius));
			}
			else if (!bHead)
			{
				const bool bEffectiveHeadHit = C->IsHeadShot(Hit.Location,
					FireDir, EffectiveHeadScale, UTOwner, PredictionTime);
				const bool bUnpaddedHeadHit = bEffectiveHeadHit &&
					C->IsHeadShot(Hit.Location, FireDir, UnpaddedHeadScale,
						UTOwner, PredictionTime);
				const FVector RewoundHeadLoc = C->GetHeadLocation(PredictionTime);
				const float UnpaddedHeadRadius = C->HeadRadius * C->HeadScale *
					UnpaddedHeadScale;
				bHead = bEffectiveHeadHit && (bUnpaddedHeadHit ||
					HasClearPathToHeadSphereSurface(Hit.Location, RewoundHeadLoc,
						UnpaddedHeadRadius));
			}

			// A rejected bonus leaves the already accepted body, its damage and
			// the server's recorded shot result intact.
			if (C != VerifiedSlideHead)
			{
				bHead = NCFrameValidateUpgrade(this, C, bHead,
					C->HeadRadius * C->HeadScale * UnpaddedHeadScale, false, nullptr);
			}
			if (bHead)
			{
				bIsHeadShot = true;
				if (C->BlockedHeadShot(Hit.Location, FireDir, EffectiveHeadScale, true, UTOwner))
				{
					Damage = BlockedHeadshotDamage;
					bBlockedHeadshot = true;
				}
				else
				{
					AUTBot* B = UTOwner ? Cast<AUTBot>(UTOwner->Controller) : nullptr;
					if (!B || (B->Skill + B->Personality.Accuracy > 3.5f))
					{
						Damage = HeadshotDamage;
					}
				}
				if (HeadshotDamageType != NULL)
				{
					DamageType = HeadshotDamageType;
				}
			}
		}

		OnHitScanDamage(Hit, FireDir);
		Hit.Actor->TakeDamage(Damage, FUTPointDamageEvent(Damage, Hit, FireDir, DamageType, FireDir * InstantHitInfo[CurrentFireMode].Momentum), (UTOwner ? UTOwner->Controller : nullptr), this);

		if ((Role == ROLE_Authority) && bIsHeadShot && C && (C->Health > 0) && (bBlockedHeadshot || (Damage >= 100)))
		{
			C->NotifyBlockedHeadShot(UTOwner);
		}
		// Pawns only — same rule as UTWeaponFix::FireInstantHit.
		if ((Role == ROLE_Authority) && PS && (HitsStatsName != NAME_None) && bHitPawn)
		{
			PS->ModifyStatsValue(HitsStatsName, 1);
		}
		if (Role == ROLE_Authority && C && C != UTOwner)
		{
			bHitEnemyPawn = true;
		}
	}

	NCFireDiagnostics::Hitscan(this, CurrentFireMode, Hit, bDealDamage);
	if (OutHit != NULL)
	{
		*OutHit = Hit;
	}

	if (Role == ROLE_Authority && bTrackImpressive)
	{
		if (bHitEnemyPawn)
		{
			ImpressiveStreak++;

			if (ImpressiveStreak >= ImpressiveThreshold)
			{
				// Server to owning client; BP implements OnImpressive()
				ClientNotifyImpressive();
			}
		}
		else
		{
			ImpressiveStreak = 0;
		}
	}
	// Clean up caches from UTWeaponFix
	if (UTOwner)
	{
		TargetedCharacter = nullptr;
		if (UTPC) UTPC->LastShotTargetGuess = nullptr;
	}
}


void AUTPlusSniper::OnServerHitScanResult(const FHitResult& Hit, float PredictionTime)
{
	if (!bTrackImpressive || Role != ROLE_Authority)
	{
		return;
	}
	/*
	AUTCharacter* HitChar = Cast<AUTCharacter>(Hit.GetActor());
	const bool bHitEnemyPawn = (HitChar != nullptr && HitChar != UTOwner);

	if (bHitEnemyPawn)
	{
		ImpressiveStreak++;

		if (ImpressiveStreak >= ImpressiveThreshold)
		{
			AUTPlayerController* PC = UTOwner ? Cast<AUTPlayerController>(UTOwner->Controller) : nullptr;
			if (PC && PC->IsLocalController())
			{
				ClientNotifyImpressive();
			}
		}
	}
	else
	{
		ImpressiveStreak = 0;
	}
	*/
}



bool AUTPlusSniper::CanHeadShot()
{
	return true;
}

int32 AUTPlusSniper::GetPredictedHitsoundDamage(uint8 FireModeNum, bool bHeadshotClaimed)
{
	// Deliberately ignores helmets: a blocked headshot still HIT the head, and
	// over-predicting there is wanted (UT3 played a loud ding for exactly that).
	// The authoritative BlockedHeadshotDamage sound corrects through the dedup
	// window as a different tier.
	if (bHeadshotClaimed && CanHeadShot())
	{
		return HeadshotDamage;
	}
	return Super::GetPredictedHitsoundDamage(FireModeNum, bHeadshotClaimed);
}


int32 AUTPlusSniper::GetHitScanDamage()
{
	return InstantHitInfo[CurrentFireMode].Damage;;
}



void AUTPlusSniper::PlayPredictedImpactEffects(FVector ImpactLoc)
{
	// Clear the flash extra so we don't accidentally predict a "flesh hit" 
	/* on the client before the server confirms it.
	if (UTOwner)
	{
		UTOwner->SetFlashExtra(0, CurrentFireMode);
	}
	*/
	SetFlashExtra(nullptr);
	Super::PlayPredictedImpactEffects(ImpactLoc);
}


// Copied directly from UTWeap_Sniper to handle Zooming Vis/Audio
void AUTPlusSniper::OnRep_ZoomState_Implementation()
{
	// Note: We call Super (UTWeapon) but we want the Zoom specific logic here
	// UTWeaponFix doesn't override this, so it goes to UTWeapon's implementation which is fine
	//Super::OnRep_ZoomState_Implementation();
	if (GetNetMode() != NM_DedicatedServer && ZoomState == EZoomState::EZS_NotZoomed && GetUTOwner() && GetUTOwner()->GetPlayerCameraManager())
	{
		GetUTOwner()->GetPlayerCameraManager()->UnlockFOV();
	}

	if (GetNetMode() != NM_DedicatedServer)
	{
		UUTWeaponStateZooming* WeaponStateZooming = FiringState.IsValidIndex(1) ? Cast<UUTWeaponStateZooming>(FiringState[1]) : nullptr;
		if (WeaponStateZooming != nullptr)
		{
			if (ZoomState == EZoomState::EZS_NotZoomed)
			{
				SetActorHiddenInGame(false);
				WeaponStateZooming->ToggleZoomInSound(false);
				UUTGameplayStatics::UTPlaySound(GetWorld(), WeaponStateZooming->ZoomOutSound, GetUTOwner(), SRT_None, false, FVector::ZeroVector, NULL, NULL, false);
			}
			else
			{
				SetActorHiddenInGame(true);

				if (ZoomState == EZoomState::EZS_ZoomingIn)
				{
					WeaponStateZooming->ToggleZoomInSound(true);
					UUTGameplayStatics::UTPlaySound(GetWorld(), WeaponStateZooming->ZoomInSound, GetUTOwner(), SRT_None, false, FVector::ZeroVector, NULL, NULL, false);
				}
				else
				{
					WeaponStateZooming->ToggleZoomInSound(false);
				}
			}
		}
	}
}

// Copied directly from UTWeap_Sniper
float AUTPlusSniper::GetAISelectRating_Implementation()
{
	AUTBot* B = Cast<AUTBot>(UTOwner->Controller);
	if (B == NULL)
	{
		return BaseAISelectRating;
	}
	else if (Cast<APawn>(B->GetTarget()) == NULL)
	{
		return BaseAISelectRating - 0.15f;
	}
	else if (B->GetEnemy() == NULL)
	{
		return BaseAISelectRating;
	}
	else
	{
		float Result = B->IsStopped() ? (BaseAISelectRating + 0.1f) : (BaseAISelectRating - 0.1f);
		const FVector EnemyLoc = B->GetEnemyLocation(B->GetEnemy(), false);
		float ZDiff = UTOwner->GetActorLocation().Z - EnemyLoc.Z;
		if (ZDiff < -B->TacticalHeightAdvantage)
		{
			Result += 0.1;
		}
		float Dist = (EnemyLoc - UTOwner->GetActorLocation()).Size();
		if (Dist > 4500.0f)
		{
			if (!CanAttack(B->GetEnemy(), EnemyLoc, false))
			{
				Result -= 0.15f;
			}
			return FMath::Min<float>(2.0f, Result + (Dist - 4500.0f) * 0.0001);
		}
		else if (!CanAttack(B->GetEnemy(), EnemyLoc, false))
		{
			return BaseAISelectRating - 0.1f;
		}
		else
		{
			return Result;
		}
	}
}
