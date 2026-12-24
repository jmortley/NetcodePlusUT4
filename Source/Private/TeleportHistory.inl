// Included by TeamArenaCharacter.cpp after the NCP and UT declarations.
// A warp is a left and a right endpoint at one instant of server world time.
// Do not drive movement, fire-anchor recording or shot flags from these samples.
namespace NCTeleportHistory
{
    static FNCSavedCapsulePosture ReadPosture(ATeamArenaCharacter* Pawn, float Time, bool Jump)
    {
        UUTCharacterMovement* Move = Pawn->UTCharacterMovement;
        FNCSavedCapsulePosture P;
        P.Time = Time;
        P.HalfHeight = Pawn->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        P.bFloorSliding = Move->bIsFloorSliding;
        P.bTeleported = Jump;
        if (P.bFloorSliding)
        {
            // Keep the authoritative movement clock conversion used by PositionUpdated.
            P.SlideStartTime = Time - FMath::Max(0.f,
                Move->GetCurrentMovementTime() - Move->FloorSlideTapTime);
        }
        return P;
    }

    template<class T> static void Trim(TArray<T>& Samples, float Cutoff)
    {
        // Multiple records in one tick require draining more than one expired item.
        int32 Drop = 0;
        while (Drop + 1 < Samples.Num() && Samples[Drop + 1].Time < Cutoff) ++Drop;
        if (Drop) Samples.RemoveAt(0, Drop, false);
    }

    static bool IsPair(const TArray<FSavedPosition>& S, int32 I)
    {
        return I > 0 && S[I].bTeleported && S[I].Time == S[I-1].Time
            && S[I].TimeStamp == S[I-1].TimeStamp
            && !S[I-1].bTeleported && !S[I].Position.Equals(S[I-1].Position, KINDA_SMALL_NUMBER);
    }

    // Several moves can run in one server tick. A later floor correction
    // can also set bJustTeleported. Only the event pair shares both clocks
    // and changes from an unmarked source to a marked destination. Walk
    // newest first for multiple teleports in the same epoch. If no pair
    // survives, retain the existing unpaired discontinuity behavior.
    static int32 ExactArrival(const TArray<FSavedPosition>& S, int32 Marked)
    {
        for (int32 I = Marked; I > 0 && S[I].Time == S[Marked].Time; --I)
        {
            if (IsPair(S,I)) return I;
        }
        return Marked;
    }

}

bool ATeamArenaCharacter::TeleportTo(const FVector& DestLocation, const FRotator& DestRotation,
    bool bIsATest, bool bNoCheck)
{
    UWorld* const World = GetWorld();
    if (bIsATest || Role != ROLE_Authority || !World || !UTCharacterMovement || !GetCapsuleComponent())
        return Super::TeleportTo(DestLocation,DestRotation,bIsATest,bNoCheck);

    const float T = World->GetTimeSeconds();
    const FSavedPosition Pre(GetActorLocation(), GetViewRotation(), UTCharacterMovement->Velocity,
        false, false, T, UTCharacterMovement->GetCurrentSynchTime());
    const FNCSavedCapsulePosture Before = NCTeleportHistory::ReadPosture(this,T,false);
    const bool Moved = Super::TeleportTo(DestLocation,DestRotation,bIsATest,bNoCheck);
    if (!Moved || IsPendingKill() || GetWorld()!=World || !UTCharacterMovement || !GetCapsuleComponent())
        return Moved;
    // The engine can resolve the requested destination to a different actual point.
    const FSavedPosition Post(GetActorLocation(), GetViewRotation(), UTCharacterMovement->Velocity,
        true, false, T, Pre.TimeStamp);
    if (Pre.Position.Equals(Post.Position,KINDA_SMALL_NUMBER)) return Moved;
    const FNCSavedCapsulePosture After = NCTeleportHistory::ReadPosture(this,T,true);
    SavedPositions.Add(Pre);
    SavedPositions.Add(Post);
    SavedCapsulePostures.Add(Before);
    SavedCapsulePostures.Add(After);
    NCTeleportHistory::Trim(SavedPositions,T-MaxSavedPositionAge);
    NCTeleportHistory::Trim(SavedCapsulePostures,T-MaxSavedPositionAge);
    return Moved;
}
