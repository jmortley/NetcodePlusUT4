// NCPCandyLiftGuard.cpp — see NCPCandyLiftGuard.h for the why.
#include "NCPCandyLiftGuard.h"
#include "UTLift.h"
#include "UTPickupHealth.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/WorldSettings.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SCS_Node.h"
#include "EngineUtils.h"

DEFINE_LOG_CATEGORY_STATIC(LogNCPCandyGuard, Log, All);

namespace
{
	const TCHAR* const NCPCandyPaths[] =
	{
		TEXT("/Game/Blueprints/ElimPlusStuff/CandyPlaceholder.CandyPlaceholder_C"),
		TEXT("/Game/Blueprints/ElimPlusStuff/WipeCandyPlaceholder.WipeCandyPlaceholder_C")
	};

	bool IsLiveCandyPickup(const AUTPickupHealth* Pickup)
	{
		return IsValid(Pickup) && !Pickup->IsPendingKillPending() && Pickup->State.bActive;
	}

	// Spawn handlers make collision safe immediately. The slower sweep handles
	// post-construction components, streamed platforms and placement.
	const float SweepInterval = 0.25f;
	// Slop around platform bounds that counts as "the lift interacts here".
	const float LiftMarginXY = 86.f;
	const float LiftMarginZ = 120.f;
	// How far past a hull face an evicted candy is pushed before floor-tracing.
	const float EvictExitPad = 96.f;
	// A candy slower than this (squared) counts as at rest for Home updates.
	const float RestSpeedSq = 25.f;

	FBox ExpandByMargins(const FBox& Box)
	{
		return Box.ExpandBy(FVector(LiftMarginXY, LiftMarginXY, LiftMarginZ));
	}
}

ANCPCandyLiftGuard::ANCPCandyLiftGuard(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryActorTick.bCanEverTick = true;
	// Each peer owns its guard. No new actor channel or protocol for older 329s.
	bReplicates = false;
	bAllowTickBeforeBeginPlay = false;
}

ANCPCandyLiftGuard* ANCPCandyLiftGuard::EnsureSpawned(UWorld* World)
{
	if (World == nullptr || World->bIsTearingDown)
	{
		return nullptr;
	}
	for (TActorIterator<ANCPCandyLiftGuard> It(World); It; ++It)
	{
		return *It;
	}
	FActorSpawnParameters SpawnParams;
	SpawnParams.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	return World->SpawnActor<ANCPCandyLiftGuard>(SpawnParams);
}

bool ANCPCandyLiftGuard::IsCandy(const AActor* Actor)
{
	if (!IsValid(Actor) || Actor->IsPendingKillPending() || !Actor->IsA(AUTPickupHealth::StaticClass()))
	{
		return false;
	}
	static const FName ElimName(TEXT("CandyPlaceholder_C"));
	static const FName WipeName(TEXT("WipeCandyPlaceholder_C"));
	const FName ClassName = Actor->GetClass()->GetFName();
	if (ClassName != ElimName && ClassName != WipeName)
	{
		return false;
	}
	const FString ClassPath = Actor->GetClass()->GetPathName();
	for (const TCHAR* Path : NCPCandyPaths)
	{
		if (ClassPath == Path)
		{
			return true;
		}
	}
	return false;
}

void ANCPCandyLiftGuard::HardenPrim(UPrimitiveComponent* Prim)
{
	if (!IsValid(Prim))
	{
		return;
	}
	// Preserve pawn overlaps. Neither the pickup nor its mesh should block a lift.
	Prim->SetCollisionResponseToChannel(ECC_WorldDynamic, ECR_Ignore);
	// Not shootable, not splash-shovable (Jeremy 2026-08-06).
	Prim->SetCollisionResponseToChannel(COLLISION_PROJECTILE, ECR_Ignore);
	Prim->SetCollisionResponseToChannel(COLLISION_TRACE_WEAPON, ECR_Ignore);
	Prim->SetCollisionResponseToChannel(COLLISION_TRACE_WEAPONNOCHARACTER, ECR_Ignore);
	Prim->bIgnoreRadialImpulse = true;
	Prim->bIgnoreRadialForce = true;
}

void ANCPCandyLiftGuard::HardenCandy(AActor* Candy)
{
	if (!IsValid(Candy))
	{
		return;
	}
	// AUTPickup creates a static capsule. Both server teleports and replicated
	// movement go through MoveComponent, which rejects initialized static roots.
	USceneComponent* Root = Candy->GetRootComponent();
	if (!Candy->IsTemplate() && IsValid(Root) && Root->Mobility != EComponentMobility::Movable)
	{
		Root->SetMobility(EComponentMobility::Movable);
		if (!IsValid(Candy) || Candy->IsPendingKillPending())
		{
			return;
		}
	}
	TInlineComponentArray<UPrimitiveComponent*> Prims(Candy);
	for (UPrimitiveComponent* Prim : Prims)
	{
		if (!IsValid(Candy) || Candy->IsPendingKillPending())
		{
			return;
		}
		if (IsValid(Prim))
		{
			HardenPrim(Prim);
		}
	}
}

void ANCPCandyLiftGuard::HardenClassTemplates(UClass* CandyClass)
{
	if (CandyClass == nullptr)
	{
		return;
	}
	// Cover the inherited capsule, SCS mesh and AddComponent templates.
	// Mobility is changed on live roots only.
	HardenCandy(Cast<AActor>(CandyClass->GetDefaultObject()));

	for (UClass* C = CandyClass; C != nullptr; C = C->GetSuperClass())
	{
		UBlueprintGeneratedClass* BPClass = Cast<UBlueprintGeneratedClass>(C);
		if (BPClass == nullptr)
		{
			break;
		}
		for (UActorComponent* Template : BPClass->ComponentTemplates)
		{
			HardenPrim(Cast<UPrimitiveComponent>(Template));
		}
		if (BPClass->SimpleConstructionScript != nullptr)
		{
			for (USCS_Node* Node : BPClass->SimpleConstructionScript->GetAllNodes())
			{
				if (Node != nullptr)
				{
					HardenPrim(Cast<UPrimitiveComponent>(Node->ComponentTemplate));
				}
			}
		}
	}
}

void ANCPCandyLiftGuard::MakeLiftIgnoreCandy(AUTLift* Lift, AActor* Candy)
{
	if (IsValid(Lift) && IsValid(Candy) && !Candy->IsPendingKillPending())
	{
		if (UPrimitiveComponent* LiftComp = Lift->GetEncroachComponent())
		{
			// Do not assume every map's lift uses ECC_WorldDynamic. This is a
			// directional mover ignore, so the candy keeps its floor collision.
			LiftComp->IgnoreActorWhenMoving(Candy, true);
		}
	}
}

void ANCPCandyLiftGuard::OnActorSpawned(AActor* Actor)
{
	if (!IsValid(Actor))
	{
		return;
	}

	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	if (IsCandy(Actor))
	{
		// Broadcast is synchronous before SpawnActor returns to PreventDeath.
		// Deferred BP construction may not have created every component yet,
		// which is why class templates are also hardened; the directional lift
		// ignore below needs only the actor pointer and closes the race now.
		HardenCandy(Actor);
		if (!IsValid(Actor) || Actor->IsPendingKillPending())
		{
			return;
		}
		for (TActorIterator<AUTLift> It(World); It; ++It)
		{
			MakeLiftIgnoreCandy(*It, Actor);
		}
		UE_LOG(LogNCPCandyGuard, Verbose,
			TEXT("[CandyGuard] hardened spawned candy %s"), *Actor->GetName());
	}
	else if (AUTLift* Lift = Cast<AUTLift>(Actor))
	{
		// Streaming/dynamically spawned lifts must ignore existing candies too.
		for (TActorIterator<AUTPickupHealth> It(World); It; ++It)
		{
			if (IsCandy(*It))
			{
				MakeLiftIgnoreCandy(Lift, *It);
			}
		}
	}
}

void ANCPCandyLiftGuard::HandleClientPickup(AActor* Actor)
{
	// Run during initial replication, before the first correction. A locally
	// spawned guard has ROLE_Authority even on a remote client, so use net mode.
	if (IsCandy(Actor) && Actor->GetNetMode() == NM_Client)
	{
		if (ANCPCandyLiftGuard* Guard = EnsureSpawned(Actor->GetWorld()))
		{
			Guard->OnActorSpawned(Actor);
		}
	}
}

void ANCPCandyLiftGuard::BeginPlay()
{
	Super::BeginPlay();
	if (GetNetMode() != NM_Client)
	{
		// Only the authority loads the mode assets. Clients use live instances.
		for (const TCHAR* CandyClassPath : NCPCandyPaths)
		{
			UClass* CandyClass = LoadClass<AUTPickupHealth>(nullptr, CandyClassPath);
			if (CandyClass != nullptr)
			{
				HardenClassTemplates(CandyClass);
				UE_LOG(LogNCPCandyGuard, Log, TEXT("[CandyGuard] Hardened class templates for %s"), *CandyClass->GetName());
			}
			else
			{
				UE_LOG(LogNCPCandyGuard, Log, TEXT("[CandyGuard] Candy class %s not found — relying on instance hardening"), CandyClassPath);
			}
		}
		ActorSpawnedDelegateHandle = GetWorld()->AddOnActorSpawnedHandler(
			FOnActorSpawned::FDelegate::CreateUObject(
				this, &ANCPCandyLiftGuard::OnActorSpawned));
	}
}

void ANCPCandyLiftGuard::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (UWorld* World = GetWorld())
	{
		if (ActorSpawnedDelegateHandle.IsValid())
		{
			World->RemoveOnActorSpawnedHandler(ActorSpawnedDelegateHandle);
			ActorSpawnedDelegateHandle.Reset();
		}
	}
	Super::EndPlay(EndPlayReason);
}

void ANCPCandyLiftGuard::RelocateCandy(AActor* Candy, const FVector& Target)
{
	AUTPickupHealth* Pickup = Cast<AUTPickupHealth>(Candy);
	if (!IsLiveCandyPickup(Pickup) || !Pickup->HasAuthority() || Pickup->GetNetMode() == NM_Client
		|| Target.ContainsNaN()
		|| Target.Equals(Pickup->GetActorLocation(), 0.1f))
	{
		return;
	}

	// A move can synchronously deliver OnOverlapBegin, consume the candy or
	// destroy it. Never move a detached visual after a rejected root move.
	const bool bMoved = Pickup->SetActorLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
	if (!IsLiveCandyPickup(Pickup))
	{
		return;
	}
	if (!bMoved || !Pickup->GetActorLocation().Equals(Target, 0.1f))
	{
		UE_LOG(LogNCPCandyGuard, Warning, TEXT("[CandyGuard] %s relocation failed: wanted %s, got %s"),
			*Pickup->GetName(), *Target.ToString(), *Pickup->GetActorLocation().ToString());
		return;
	}

	TInlineComponentArray<UPrimitiveComponent*> Prims(Pickup);
	for (UPrimitiveComponent* Prim : Prims)
	{
		if (IsValid(Prim) && Prim->IsSimulatingPhysics())
		{
			if (Prim != Pickup->GetRootComponent())
			{
				Prim->SetWorldLocation(Target, false, nullptr, ETeleportType::TeleportPhysics);
				if (!IsLiveCandyPickup(Pickup) || !IsValid(Prim))
				{
					return;
				}
			}
			Prim->SetPhysicsLinearVelocity(FVector::ZeroVector);
			Prim->SetPhysicsAngularVelocity(FVector::ZeroVector);
		}
	}

	Pickup->FlushNetDormancy();
	Pickup->ForceNetUpdate();
	UE_LOG(LogNCPCandyGuard, Log, TEXT("[CandyGuard] %s relocated to %s"),
		*Pickup->GetName(), *Pickup->GetActorLocation().ToString());
}

bool ANCPCandyLiftGuard::InsideAnyHull(const FVector& Loc, const TArray<FLiftInfo>& Lifts)
{
	for (const FLiftInfo& Info : Lifts)
	{
		if (Info.Hull.IsInside(Loc))
		{
			return true;
		}
	}
	return false;
}

FVector ANCPCandyLiftGuard::PickEvictionTarget(UWorld* World, const FVector& Seed,
	const FVector* Home, const TArray<FLiftInfo>& Lifts) const
{
	if (Home != nullptr && !InsideAnyHull(*Home, Lifts))
	{
		return *Home;
	}

	FCollisionQueryParams Params(FName(TEXT("CandyEvict")), false);
	for (const FLiftInfo& Info : Lifts)
	{
		Params.AddIgnoredActor(Info.Lift);
	}

	const FVector Base = (Home != nullptr) ? *Home : Seed;
	const FLiftInfo* Container = nullptr;
	for (const FLiftInfo& Info : Lifts)
	{
		if (Info.Hull.IsInside(Base))
		{
			Container = &Info;
			break;
		}
	}

	if (Container != nullptr)
	{
		// Candidate exits out each vertical face of the hull, nearest first —
		// the orb should land on the floor BESIDE the lift, not in its shaft.
		struct FExit { float Dist; FVector Spot; };
		TArray<FExit> Exits;
		Exits.Add({ Base.X - Container->Hull.Min.X, FVector(Container->Hull.Min.X - EvictExitPad, Base.Y, Base.Z) });
		Exits.Add({ Container->Hull.Max.X - Base.X, FVector(Container->Hull.Max.X + EvictExitPad, Base.Y, Base.Z) });
		Exits.Add({ Base.Y - Container->Hull.Min.Y, FVector(Base.X, Container->Hull.Min.Y - EvictExitPad, Base.Z) });
		Exits.Add({ Container->Hull.Max.Y - Base.Y, FVector(Base.X, Container->Hull.Max.Y + EvictExitPad, Base.Z) });
		Exits.Sort([](const FExit& A, const FExit& B) { return A.Dist < B.Dist; });

		// Check clearance for the standing UT capsule (40 x 108), with
		// a small margin. The floor below a drop can be the top of trim.
		// Prefer the entrance beside the lower stop before looking higher.
		const FCollisionObjectQueryParams Floors(ECC_WorldStatic);
		const FCollisionShape Room = FCollisionShape::MakeCapsule(42.f, 110.f);
		const float Entrance = Container->Lift->GetActorLocation().Z;
		const auto FindFloor = [&](const FVector& Spot, float Depth, FVector& Landing)
		{
			FHitResult Floor;
			if (!World->LineTraceSingleByObjectType(Floor, Spot + FVector(0, 0, 150.f),
				Spot - FVector(0, 0, Depth), Floors, Params) ||
				Floor.bStartPenetrating || Floor.ImpactNormal.Z < 0.7f)
			{
				return false;
			}
			Landing = Floor.ImpactPoint + FVector(0, 0, 60.f);
			const FVector Standing = Floor.ImpactPoint + FVector(0, 0, 112.f);
			return !InsideAnyHull(Landing, Lifts) &&
				!World->OverlapBlockingTestByChannel(Standing, FQuat::Identity, ECC_Pawn, Room, Params);
		};
		for (float Extra : { 0.f, 96.f, 192.f })
		{
			for (const FExit& Exit : Exits)
			{
				const FVector Spot = Exit.Spot + (Exit.Spot - Base).GetSafeNormal2D() * Extra;
				FVector Landing;
				if (FindFloor(FVector(Spot.X, Spot.Y, Entrance), 150.f, Landing) ||
					FindFloor(Spot, 4000.f, Landing))
				{
					return Landing;
				}
			}
		}
	}

	// Keep a collectible candy in place if the shaft has no verified exit.
	// Lift sweeps still ignore it. Never teleport it blindly down the shaft.
	return Seed;
}

void ANCPCandyLiftGuard::Tick(float DeltaTime)
{
	Super::Tick(DeltaTime);
	SweepAccumulator += DeltaTime;
	if (SweepAccumulator >= SweepInterval)
	{
		SweepAccumulator = 0.f;
		Sweep();
	}
}

void ANCPCandyLiftGuard::Sweep()
{
	UWorld* World = GetWorld();
	if (World == nullptr)
	{
		return;
	}

	// Client sweeps only maintain local collision relationships. They do not
	// invoke lift Blueprint logic, choose destinations or move pickups.
	const bool bMayRelocate = World->GetNetMode() != NM_Client;
	TArray<AUTLift*> Platforms;
	TArray<FLiftInfo> Lifts;
	for (TActorIterator<AUTLift> It(World); It; ++It)
	{
		UPrimitiveComponent* Comp = It->GetEncroachComponent();
		if (Comp == nullptr)
		{
			continue;
		}
		Platforms.Add(*It);
		if (!bMayRelocate)
		{
			continue;
		}

		const FVector CompLoc = Comp->GetComponentLocation();
		FVector* LastLoc = LiftCompLastPos.Find(Comp);
		const bool bMoving = LastLoc != nullptr && !CompLoc.Equals(*LastLoc, 2.f);
		LiftCompLastPos.Add(Comp, CompLoc);

		FLiftInfo Info;
		Info.Lift = *It;
		Info.Box = Comp->Bounds.GetBox();
		Info.Detect = ExpandByMargins(Info.Box);

		// GetStops gives absolute stops. Anchor the box to the moving
		// component (including its mesh pivot offset), not the nearest stop.
		// Otherwise the shaft estimate jumps midway through every ride.
		FBox Hull = Info.Box;
		// Generic_Lift reports the moving Mesh and the fixed Top Preview.
		// Include Scene1, its fixed bottom stop, even if the first sweep
		// happens after the deck has already passed the dropped pickup.
		static const FName GenericLiftName(TEXT("Generic_Lift_C"));
		if (It->GetClass()->GetFName() == GenericLiftName)
		{
			Hull += Info.Box.ShiftBy(It->GetActorLocation() - CompLoc);
		}
		for (const FVector& Stop : It->GetStops())
		{
			if (!Stop.ContainsNaN())
			{
				Hull += Info.Box.ShiftBy(Stop - CompLoc);
			}
		}
		Info.Hull = ExpandByMargins(Hull);
		Info.bMoving = bMoving;
		Lifts.Add(Info);
	}

	const float KillZ = World->GetWorldSettings() ? World->GetWorldSettings()->KillZ : -HALF_WORLD_MAX;

	// --- Candies ---
	for (TActorIterator<AUTPickupHealth> It(World); It; ++It)
	{
		AUTPickupHealth* Candy = *It;
		if (!IsCandy(Candy))
		{
			continue;
		}

		const bool bFirstSight = !HardenedCandies.Contains(Candy);
		if (bFirstSight)
		{
			HardenedCandies.Add(Candy);
			// Also covers deferred Blueprint construction: OnActorSpawned may run
			// before every BP component exists, while first sight happens afterward.
			HardenCandy(Candy);
			if (!IsValid(Candy) || Candy->IsPendingKillPending())
			{
				continue;
			}
		}

		// Catch-all for pre-existing actors, streaming lifts, or a missed spawn
		// notification. Reapplying an existing move-ignore relationship is cheap.
		for (AUTLift* Lift : Platforms)
		{
			MakeLiftIgnoreCandy(Lift, Candy);
		}
		if (!bMayRelocate || !IsLiveCandyPickup(Candy))
		{
			continue;
		}

		const FVector Loc = Candy->GetActorLocation();
		FVector* Home = CandyHome.Find(Candy);

		// Fell out of the world: bring it back rather than losing the orb.
		if (Loc.Z < KillZ + 100.f)
		{
			const FVector Target = PickEvictionTarget(World, Loc, Home, Lifts);
			if (!Target.Equals(Loc))
			{
				UE_LOG(LogNCPCandyGuard, Verbose, TEXT("[CandyGuard] %s below KillZ — restoring to %s"),
					*Candy->GetName(), *Target.ToString());
				RelocateCandy(Candy, Target);
			}
			continue;
		}

		// Eviction: near the current platform while it moves or with the orb
		// embedded in it, or freshly spawned anywhere in a lift's swept path
		// (the died-mid-lift case — evict BEFORE the lift is next triggered).
		bool bEvict = false;
		const TCHAR* Why = TEXT("");
		for (const FLiftInfo& Info : Lifts)
		{
			if (Info.Detect.IsInside(Loc) && (Info.bMoving || Info.Box.IsInside(Loc)))
			{
				bEvict = true;
				Why = Info.bMoving ? TEXT("moving platform") : TEXT("embedded in platform");
				break;
			}
		}
		if (!bEvict && bFirstSight && InsideAnyHull(Loc, Lifts))
		{
			bEvict = true;
			Why = TEXT("spawned in lift path");
		}
		if (bEvict)
		{
			const FVector Target = PickEvictionTarget(World, Loc, Home, Lifts);
			UE_LOG(LogNCPCandyGuard, Verbose, TEXT("[CandyGuard] %s: %s — relocating to %s"),
				*Candy->GetName(), Why, *Target.ToString());
			RelocateCandy(Candy, Target);
			continue;
		}

		// Home upkeep: at rest, grounded, and clear of every lift's swept
		// path — so a lift platform or shaft spot can never become Home.
		if (!InsideAnyHull(Loc, Lifts) && Candy->GetVelocity().SizeSquared() < RestSpeedSq)
		{
			FCollisionQueryParams Params(FName(TEXT("CandyGround")), false, Candy);
			FHitResult Ground;
			if (World->LineTraceSingleByChannel(Ground, Loc, Loc - FVector(0, 0, 150.f), ECC_WorldStatic, Params))
			{
				CandyHome.Add(Candy, Loc);
			}
		}
		else if (Home == nullptr && !InsideAnyHull(Loc, Lifts))
		{
			// Provisional home for a brand-new orb still settling; refined by
			// the rest-update above. In-hull spawns get no Home until evicted.
			CandyHome.Add(Candy, Loc);
		}
	}

	// Drop entries for consumed/destroyed candies and removed lifts.
	for (auto It = CandyHome.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid())
		{
			It.RemoveCurrent();
		}
	}
	for (auto It = HardenedCandies.CreateIterator(); It; ++It)
	{
		if (!It->IsValid())
		{
			It.RemoveCurrent();
		}
	}
	for (auto It = LiftCompLastPos.CreateIterator(); It; ++It)
	{
		if (!It->Key.IsValid())
		{
			It.RemoveCurrent();
		}
	}
}
