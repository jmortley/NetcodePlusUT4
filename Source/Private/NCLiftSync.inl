#pragma once

#include "Components/TimelineComponent.h"
#include "Engine/DemoNetDriver.h"

namespace NCLiftSync
{
    static TAutoConsoleVariable<int32> Enabled(
        TEXT("ncp.LiftSync"), 1,
        TEXT("Retry a missed lift stop or a client-only ledge obstruction. 0 disables retries."),
        ECVF_Default);

    struct FLiftRequest
    {
        FVector Here, Start, Target;
        float Position, Length, DeltaTime;
        bool bPlaying, bLooping;

        // A simulated pawn standing on a separate ledge can overhang a lift.
        // Require its center outside the deck and contact near its feet.
        static bool Overhang(FVector Offset, FVector Extent, float Radius, float HalfHeight)
        {
            if (Offset.ContainsNaN() || Extent.ContainsNaN() || !FMath::IsFinite(Radius) ||
                !FMath::IsFinite(HalfHeight) || Radius <= 0.f || HalfHeight < Radius ||
                Extent.X <= 0.f || Extent.Y <= 0.f || Extent.Z <= 0.f)
            {
                return false;
            }
            const float DX = FMath::Max(0.f, FMath::Abs(Offset.X) - Extent.X);
            const float DY = FMath::Max(0.f, FMath::Abs(Offset.Y) - Extent.Y);
            const float OutsideSq = DX * DX + DY * DY;
            return OutsideSq > 0.f && OutsideSq < Radius * Radius &&
                Offset.Z > Extent.Z && FMath::Abs(Offset.Z - HalfHeight - Extent.Z) <= 0.5f * HalfHeight;
        }

        float Step(bool bOverhang = false) const
        {
            if (bLooping || !FMath::IsFinite(DeltaTime) || DeltaTime <= 0.f ||
                !FMath::IsFinite(Length) || Length <= 0.f || !FMath::IsFinite(Position) ||
                (bPlaying ? (!bOverhang || Position < 0.f || Position > Length) :
                    (FMath::Abs(Position) > 0.0001f && FMath::Abs(Position - Length) > 0.0001f)) ||
                Here.ContainsNaN() || Start.ContainsNaN() || Target.ContainsNaN() ||
                (Start - Here).SizeSquared2D() > 0.01f || (Target - Here).SizeSquared2D() > 0.01f ||
                Here.Z < FMath::Min(Start.Z, Target.Z) || Here.Z > FMath::Max(Start.Z, Target.Z))
            {
                return 0.f;
            }
            const float Gap = Target.Z - Here.Z;
            const float Limit = FMath::Min(32.f, 1200.f * DeltaTime);
            return FMath::Abs(Gap) <= 0.01f ? 0.f : FMath::Clamp(Gap, -Limit, Limit);
        }
    };

    // These protected fields belong to the native UT class. Check the reflected
    // type so an incompatible engine build leaves the lift alone.
    static UStructProperty* VectorField(const TCHAR* Name)
    {
        UStructProperty* Field = FindField<UStructProperty>(AUTLift::StaticClass(), Name);
        return Field && Field->Struct == TBaseStructure<FVector>::Get() ? Field : nullptr;
    }

    // Never change pawn collision. Only the deck's own swept retry can
    // disregard the capsule of a stationary simulated proxy on another floor.
    static UCapsuleComponent* LedgeContact(const FHitResult& Hit, UPrimitiveComponent* Deck)
    {
        AUTCharacter* Pawn = Cast<AUTCharacter>(Hit.GetActor());
        if (!IsValid(Pawn) || Pawn->Role != ROLE_SimulatedProxy || Pawn->IsLocallyControlled() ||
            Pawn->IsDead() || Pawn->IsRagdoll() || !Pawn->GetVelocity().IsNearlyZero() ||
            Pawn->GetReplicatedBasedMovement().MovementBase == Deck)
        {
            return nullptr;
        }
        UPrimitiveComponent* Floor = Pawn->GetMovementBase();
        UCapsuleComponent* Capsule = Pawn->GetCapsuleComponent();
        if (!IsValid(Floor) || Floor == Deck || Floor->Mobility != EComponentMobility::Static ||
            !IsValid(Capsule) || Hit.GetComponent() != Capsule || Deck->GetMoveIgnoreComponents().Contains(Capsule))
        {
            return nullptr;
        }
        return FLiftRequest::Overhang(Capsule->GetComponentLocation() - Deck->Bounds.Origin,
            Deck->Bounds.BoxExtent, Capsule->GetScaledCapsuleRadius(), Capsule->GetScaledCapsuleHalfHeight())
            ? Capsule : nullptr;
    }

    static bool ClearPath(UWorld* World, AUTLift* Lift, UPrimitiveComponent* Deck,
                          const FVector& Here, const FVector& Target, UCapsuleComponent*& Ledge)
    {
        FComponentQueryParams Query(FName(TEXT("NCLiftSync")), Lift);
        FCollisionResponseParams Response;
        Deck->InitSweepCollisionParams(Query, Response);
        TArray<FHitResult> Hits;
        // A sweep can stop at the first blocking hit. Recheck the whole
        // path without that one capsule so it cannot hide a second blocker.
        for (int32 Pass = 0; Pass < 2; ++Pass)
        {
            Hits.Reset();
            World->ComponentSweepMulti(Hits, Deck, Here, Target, Deck->GetComponentQuat(), Query);
            for (const FHitResult& Hit : Hits)
            {
                AActor* Other = Hit.GetActor();
                if (!Hit.bBlockingHit || (Other && (Other->IsBasedOnActor(Lift) || Lift->IsBasedOnActor(Other))))
                {
                    continue;
                }
                if (Ledge)
                {
                    return false;
                }
                Ledge = LedgeContact(Hit, Deck);
                if (!Ledge) return false;
                Query.AddIgnoredComponent(Ledge);
            }
            if (!Ledge) break;
        }
        return true;
    }

    // MoveLiftTo records its requested transform before sweeping the mesh.
    // A blocked last update has no next timeline tick to retry it. Run before
    // based movement so the usual base delta carries the rider on this frame.
    static void RetryMove(UPrimitiveComponent* Deck, float DeltaTime)
    {
        AUTLift* Lift = IsValid(Deck) ? Cast<AUTLift>(Deck->GetOwner()) : nullptr;
        if (!IsValid(Lift) || Lift->Role != ROLE_SimulatedProxy || Lift->GetEncroachComponent() != Deck ||
            !Enabled.GetValueOnGameThread() || !Deck->IsRegistered() || !Deck->IsQueryCollisionEnabled() ||
            Deck->IsSimulatingPhysics())
        {
            return;
        }

        static const FName GenericLift(TEXT("Generic_Lift_C"));
        static UStructProperty* const EndField = VectorField(TEXT("LiftEndLocation"));
        const FVector Here = Deck->GetComponentLocation();
        if (!EndField || Lift->GetClass()->GetFName() != GenericLift)
        {
            return;
        }
        const FVector Target = *EndField->ContainerPtrToValuePtr<FVector>(Lift);
        if (FMath::Abs(Target.Z - Here.Z) <= 0.01f)
        {
            return;
        }

        UWorld* World = Lift->GetWorld();
        static UStructProperty* const StartField = VectorField(TEXT("LiftStartLocation"));
        static UStructProperty* const TickField = VectorField(TEXT("TickLocation"));
        if (!World || World->GetNetMode() != NM_Client || (World->DemoNetDriver && World->DemoNetDriver->IsPlaying()) ||
            !StartField || !TickField || !Deck->ComponentVelocity.IsNearlyZero())
        {
            return;
        }

        FVector* TickLocation = TickField->ContainerPtrToValuePtr<FVector>(Lift);
        if (!TickLocation->Equals(Here, 0.01f))
        {
            return;
        }
        static const FName LiftMove(TEXT("Lift Move"));
        TInlineComponentArray<UTimelineComponent*> Timelines(Lift);
        for (UTimelineComponent* Timeline : Timelines)
        {
            if (!IsValid(Timeline) || Timeline->GetFName() != LiftMove || !Timeline->GetIsReplicated())
            {
                continue;
            }
            const FLiftRequest Request = { Here, *StartField->ContainerPtrToValuePtr<FVector>(Lift), Target,
                Timeline->GetPlaybackPosition(), Timeline->GetTimelineLength(), DeltaTime,
                Timeline->IsPlaying(), Timeline->IsLooping() };
            // Validate the segment before any query. A playing timeline
            // needs positive evidence of a ledge contact below.
            if (Request.Step(true) == 0.f)
            {
                return;
            }

            UCapsuleComponent* Ledge = nullptr;
            if (!ClearPath(World, Lift, Deck, Here, Target, Ledge))
            {
                return;
            }
            const float Step = Request.Step(Ledge != nullptr);
            if (Step == 0.f) return;
            if (Ledge) Deck->IgnoreComponentWhenMoving(Ledge, true);
            // Still sweep. Update the physics pose without adding a
            // kinematic velocity for the next physics step.
            Deck->MoveComponent(FVector(0.f, 0.f, Step), Deck->GetComponentQuat(), true, nullptr,
                MOVECOMP_IgnoreBases, ETeleportType::TeleportPhysics);
            if (Ledge && IsValid(Deck)) Deck->IgnoreComponentWhenMoving(Ledge, false);
            if (IsValid(Lift) && IsValid(Deck) && Lift->GetEncroachComponent() == Deck)
            {
                // AUTLift::Tick differences this point to compute jump velocity.
                // A stop correction must not turn into an extra lift jump impulse.
                *TickLocation = Deck->GetComponentLocation();
            }
            return;
        }
    }

    // The empty return can stick after the rider jumps off. Remember only
    // decks observed as movement bases. Weak references expire on unload.
    static void TickClient(ACharacter* Character, float DeltaTime)
    {
        struct FWatched
        {
            TWeakObjectPtr<UPrimitiveComponent> Deck;
            uint64 Frame;
        };
        static TArray<FWatched> Watched;
        UPrimitiveComponent* Base = Character->GetMovementBase();
        bool bRegister = IsValid(Base) && Base->GetOwner() && Base->GetOwner()->IsA<AUTLift>();
        if (!bRegister && !Watched.Num()) return;
        UWorld* World = Character->GetWorld();
        for (int32 Index = Watched.Num() - 1; Index >= 0; --Index)
        {
            UPrimitiveComponent* Deck = Watched[Index].Deck.Get();
            if (!Deck)
            {
                Watched.RemoveAtSwap(Index);
                continue;
            }
            if (Deck == Base) bRegister = false;
            if (Watched[Index].Frame != GFrameCounter && Deck->GetWorld() == World)
            {
                // Multiple riders share one attempt, including during callbacks.
                Watched[Index].Frame = GFrameCounter;
                RetryMove(Deck, DeltaTime);
            }
        }
        if (bRegister && IsValid(Base))
        {
            Watched.Add(FWatched{Base, GFrameCounter});
            RetryMove(Base, DeltaTime);
        }
    }
}
