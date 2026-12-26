// Health drops on moving platforms (ElimPlus and Wipeout).
//
// These two pickups inherit a static capsule from AUTPickup. The ordinary
// health pickups placed in maps should keep that default. For a death drop,
// however, a registered static root rejects both SetActorLocation on the
// server and movement corrections on a remote client. Shipping still rejects
// these moves even though it omits the mobility warning.
//
// Platform collision
// ------------------
// AUTLift::MoveLiftTo sweeps the encroach component on each peer. Its ignore
// list belongs to the component and is not part of movement replication.
// A candy left in that sweep on just one machine can separate the platform
// from the timeline that drives it. A rider using relative movement can then
// appear at a different height on that machine.
//
// Install the directional ignore immediately when the pickup appears. The
// sweep covers deferred Blueprint construction, later components and streamed
// platforms. The map retains full control of its timeline and rider handling.
//
// Ownership
// ---------
// ElimPlusGame and WipeoutGame create the authority guard at match start.
// A remote client creates a local guard when it receives its first supported
// pickup, including when joining an existing round. The guard does not use
// an actor channel. Older 329 builds can still join without a new RPC.
//
// A local guard can have authority over itself even on a client. Gate all
// gameplay decisions by world net mode. Clients only apply local collision
// rules and make the pickup root movable for replicated transforms.
//
// Placement
// ---------
// Only the server may select a new location. Use a saved resting spot or
// check the space beside the entire shaft, including the platform endpoints.
// A mesh pivot may be hundreds of units away from the center of its bounds.
// A moving deck is never a valid reference for the next stationary stop.
//
// A teleport can enter a pawn overlap and consume a pickup synchronously.
// Recheck activity, lifetime and the actual position before replicating a
// successful move. All pickup eligibility and healing stay with the Blueprint.
//
// Mobility permits explicit relocation. It does not enable physics. Preserve
// pawn overlaps and ignore projectile, weapon and radial impulse interactions
// on both sides. Test both the visual mesh and the pickup collision capsule
// after relocation, splash damage and a subsequent lift cycle.
//
// See NCPCandyLiftGuard.cpp for the server and client paths.

#pragma once

#include "NetcodePlus.h"
#include "CoreMinimal.h"
#include "GameFramework/Info.h"
#include "NCPCandyLiftGuard.generated.h"

class AUTLift;
class AUTPickupHealth;

UCLASS(NotPlaceable)
class NETCODEPLUS_API ANCPCandyLiftGuard : public AInfo
{
	GENERATED_UCLASS_BODY()

public:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void Tick(float DeltaTime) override;

	/** Find-or-spawn the world's guard. The guard itself is local. */
	static ANCPCandyLiftGuard* EnsureSpawned(UWorld* World);

	/** Called by the shared pickup spawn hook on remote clients. */
	static void HandleClientPickup(AActor* Actor);

private:
	struct FLiftInfo
	{
		AUTLift* Lift;
		FBox Box;      // current platform bounds
		FBox Detect;   // Box + interaction margins
		FBox Hull;     // full swept path (Box replayed across GetStops()) + margins
		bool bMoving;
	};

	void Sweep();

	/** Restrict mobility changes to the two supported pickup Blueprints. */
	static bool IsCandy(const AActor* Actor);

	/** Collision hardening for one primitive: normal lifts can't block on it,
	 *  weapons can't hit it, splash can't shove it. Deliberately does not require
	 *  a live physics body, so it works on class templates and non-simulating
	 *  collision primitives as well as live simulated bodies. */
	static void HardenPrim(class UPrimitiveComponent* Prim);

	/** Instance-level hardening: every primitive component of a candy or CDO. */
	static void HardenCandy(AActor* Candy);

	/** Archetype-level hardening: fix the candy class's SCS + AddComponent
	 *  templates so every future spawn is born hardened. */
	static void HardenClassTemplates(UClass* CandyClass);

	/** Directional mover relationship: the lift ignores this candy during its
	 *  own swept movement without changing the candy's floor collision. */
	static void MakeLiftIgnoreCandy(AUTLift* Lift, AActor* Candy);

	/** Synchronous post-spawn hook. Candies are hardened before SpawnActor
	 *  returns; dynamically spawned lifts immediately ignore existing candies. */
	void OnActorSpawned(AActor* Actor);

	/** Teleport the candy (actor + every simulating component) to Target with
	 *  velocities zeroed, and flush dormancy so the move replicates. */
	static void RelocateCandy(AActor* Candy, const FVector& Target);

	/** Use a safe home or walkable side exit. Keep Seed if none is available. */
	FVector PickEvictionTarget(UWorld* World, const FVector& Seed,
		const FVector* Home, const TArray<FLiftInfo>& Lifts) const;

	static bool InsideAnyHull(const FVector& Loc, const TArray<FLiftInfo>& Lifts);

	/** Last known-good resting spot per candy. */
	TMap<TWeakObjectPtr<AActor>, FVector> CandyHome;

	/** Candies already run through HardenCandy. */
	TSet<TWeakObjectPtr<AActor>> HardenedCandies;

	/** Last sweep's platform-component location per lift, for movement detection. */
	TMap<TWeakObjectPtr<UPrimitiveComponent>, FVector> LiftCompLastPos;

	FDelegateHandle ActorSpawnedDelegateHandle;

	float SweepAccumulator = 0.f;
};
