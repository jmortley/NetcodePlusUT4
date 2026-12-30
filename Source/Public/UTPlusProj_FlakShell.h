#pragma once
#include "NetcodePlus.h"
#include "CoreMinimal.h"
#include "UTProj_FlakShell.h"
#include "UTPlusProj_FlakShell.generated.h"

/**
 * Enhanced flak shell (alt-fire ball) for NetcodePlus.
 *
 * Adds client-notify projectile rewind: when the shooter's replicated real
 * shell hits an enemy, claims its exact server-assigned identity for validation.
 *
 * Reparent your flak shell Blueprint to this class to enable projectile
 * lag compensation. No behavioral change until reparented.
 */
UCLASS(Abstract, meta = (ChildCanTick))
class NETCODEPLUS_API AUTPlusProj_FlakShell : public AUTProj_FlakShell
{
	GENERATED_BODY()

public:
	AUTPlusProj_FlakShell(const FObjectInitializer& ObjectInitializer);

	// 329 identity is assigned by authority before catchup and sent once with the
	// real shell. Cosmetic fakes never submit claims or allocate a server identity.
	UPROPERTY(Replicated)
	uint32 ShotId = 0;
	UPROPERTY(Replicated)
	class AUTWeaponFix* FiringWeapon = nullptr;
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;

	// Local prediction bookkeeping only. Never use the client's fire sequence as a ShotId.
	void MarkPrediction(AUTWeaponFix* Weapon, int32 Event);
	void AcknowledgePrediction(AUTWeaponFix* Weapon, int32 Event);
	virtual void BeginPlay() override;
	virtual void PostNetReceiveLocationAndRotation() override;
	virtual void TickActor(float DeltaTime, ELevelTick TickType, FActorTickFunction& TickFunction) override;

	/** Stock accepts every gravity projectile candidate. Flak shells instead require an
	 * unpaired live fake from the same instigator and a compatible ballistic phase. */
	virtual bool CanMatchFake(AUTProjectile* InFakeProjectile, const FVector& VelDir) const override;

	virtual void ProcessHit_Implementation(AActor* OtherActor, UPrimitiveComponent* OtherComp,
		const FVector& HitLocation, const FVector& HitNormal) override;

	// Server-first explosion visual (mirrors AUTPlusProj_Rocket): when the replicated real
	// resolves before its visible fake, drive the fake to play the authoritative explosion at
	// truth instead of vanishing mid-air. Visual correction never steers the real shell.
	virtual void Explode_Implementation(const FVector& HitLocation, const FVector& HitNormal,
		UPrimitiveComponent* HitComp = nullptr) override;
	virtual void ShutDown() override;

private:
	bool EvaluateFake(AUTProjectile* Fake, bool* bVisualDuplicate) const;
	void RetireDuplicate();
	void ApplyVisualOffset(const FVector& WorldOffset, USceneComponent* StockUpdated);

	TWeakObjectPtr<AUTWeaponFix> PredictionWeapon;
	int32 PredictionEvent = INDEX_NONE;
	bool bAcknowledged = false;
	TWeakObjectPtr<AUTPlusProj_FlakShell> RejectedPrediction;
	FVector InitialCorrection = FVector::ZeroVector;
	FVector AppliedCorrection = FVector::ZeroVector;
	float CorrectionStart = 0.f;
	float CorrectionDuration = 0.f;

	// Re-entrancy guard for the ShutDown->Explode fallback (see .cpp).
	bool bForcingShutdownExplosion;
};
