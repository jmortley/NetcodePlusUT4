// Include once in UTWeaponFix.cpp. Game thread only. No actor ownership, RPCs or trace queries.
#include "GameFramework/GameModeBase.h"

namespace NCShotTelemetry
{
    static TAutoConsoleVariable<int32> CVarAgreement(
        TEXT("ncp.ShotAgreement"), 1,
        TEXT("Authority hitscan agreement. 0=off, 1=cumulative summaries every 64 resolutions and on world cleanup, 2=also log each resolution. Diagnostic only."),
        ECVF_Default);

    // Each resolution occupies exactly one of five cells. Hit means the resolved player
    // hit, not HP removed. Keep the original wire claim even when a fallback discards it.
    struct FBucket
    {
        TWeakObjectPtr<UWorld> World;
        uint32 WorldId = 0;
        FString Map;
        FString Game;
        FName WeaponClass;
        uint8 Mode = 0;
        uint32 Shots = 0;
        uint32 SameTarget = 0;
        uint32 BothMiss = 0;
        uint32 ClaimOnly = 0;
        uint32 ServerOnly = 0;
        uint32 DifferentTarget = 0;
        uint32 FrameApplied = 0;
        uint32 ConfirmedMiss = 0;
        uint32 WouldVeto = 0;
        TMap<FName, uint32> Reasons;

        void Summary(const TCHAR* Stage) const
        {
            FString Breakdown;
            for (const auto& Pair : Reasons)
            {
                if (!Breakdown.IsEmpty()) Breakdown += TEXT(",");
                Breakdown += FString::Printf(TEXT("%s:%u"), *Pair.Key.ToString(), Pair.Value);
            }
            UE_LOG(LogUTWeaponFix, Log,
                TEXT("[NCShotAgreement] SUMMARY stage=%s world=%u map=%s game=%s weapon=%s mode=%u shots=%u claims=%u hits=%u agree=%u disagree=%u sameTarget=%u bothMiss=%u claimOnly=%u serverOnly=%u differentTarget=%u frameApplied=%u other=%u confirmedMiss=%u wouldVeto=%u reasons=%s"),
                Stage, WorldId, *Map, *Game, *WeaponClass.ToString(), uint32(Mode), Shots,
                SameTarget + DifferentTarget + ClaimOnly, SameTarget + DifferentTarget + ServerOnly,
                SameTarget + BothMiss, ClaimOnly + ServerOnly + DifferentTarget,
                SameTarget, BothMiss, ClaimOnly, ServerOnly, DifferentTarget,
                FrameApplied, Shots - FrameApplied, ConfirmedMiss, WouldVeto, *Breakdown);
        }
    };

    struct FCollector
    {
        TArray<FBucket> Buckets;
        FDelegateHandle CleanupHandle;

        FCollector()
        {
            CleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(this, &FCollector::Cleanup);
        }

        ~FCollector()
        {
            FWorldDelegates::OnWorldCleanup.Remove(CleanupHandle);
        }

        void Cleanup(UWorld* World, bool, bool)
        {
            for (int32 Index = Buckets.Num() - 1; Index >= 0; --Index)
            {
                const FBucket& Bucket = Buckets[Index];
                if (Bucket.World.IsValid() && Bucket.World.Get() != World) continue;
                if (CVarAgreement.GetValueOnGameThread() > 0) Bucket.Summary(TEXT("cleanup"));
                Buckets.RemoveAtSwap(Index);
            }
        }

        FBucket& GetBucket(UWorld* World, FName WeaponClass, uint8 Mode)
        {
            for (FBucket& Bucket : Buckets)
            {
                if (Bucket.Mode == Mode && Bucket.WeaponClass == WeaponClass && Bucket.World.Get() == World)
                    return Bucket;
            }
            FBucket& Bucket = Buckets[Buckets.AddDefaulted()];
            Bucket.World = World;
            Bucket.WorldId = World->GetUniqueID();
            Bucket.Map = World->GetMapName();
            const AGameModeBase* Game = World->GetAuthGameMode();
            Bucket.Game = Game ? Game->GetClass()->GetName() : TEXT("None");
            Bucket.WeaponClass = WeaponClass;
            Bucket.Mode = Mode;
            return Bucket;
        }
    };

    // Call once after final target selection. Reason must be a fixed local label,
    // never a network string, actor name, event id or formatted per-shot message.
    static void Observe(AUTWeaponFix* Weapon, int32 EventId, uint8 Mode, bool bClaim, bool bHit,
        bool bSameTarget, bool bConfirmedMiss, bool bFrameApplied, const TCHAR* Reason)
    {
        const int32 Level = CVarAgreement.GetValueOnGameThread();
        if (Level <= 0 || !Weapon || !Weapon->HasAuthority()) return;
        UWorld* World = Weapon->GetWorld();
        if (!World || World->GetNetMode() == NM_Client) return;

        static FCollector Collector;
        FBucket& Bucket = Collector.GetBucket(World, Weapon->GetClass()->GetFName(), Mode);
        const TCHAR* Label = Reason && *Reason ? Reason : TEXT("Unspecified");
        ++Bucket.Reasons.FindOrAdd(FName(Label));
        ++Bucket.Shots;
        if (bClaim && bHit)
        {
            if (bSameTarget) ++Bucket.SameTarget;
            else ++Bucket.DifferentTarget;
        }
        else if (bClaim) ++Bucket.ClaimOnly;
        else if (bHit) ++Bucket.ServerOnly;
        else ++Bucket.BothMiss;
        if (bFrameApplied) ++Bucket.FrameApplied;
        if (bConfirmedMiss) ++Bucket.ConfirmedMiss;
        const bool bWouldVeto = bConfirmedMiss && !bClaim && bHit;
        if (bWouldVeto) ++Bucket.WouldVeto;

        if (Level >= 2)
        {
            UE_LOG(LogUTWeaponFix, Log,
                TEXT("[NCShotAgreement] SHOT world=%u map=%s game=%s weapon=%s mode=%u seq=%u event=%d claim=%d hit=%d sameTarget=%d confirmedMiss=%d wouldVeto=%d frameApplied=%d reason=%s"),
                Bucket.WorldId, *Bucket.Map, *Bucket.Game, *Bucket.WeaponClass.ToString(), uint32(Mode),
                Bucket.Shots, EventId, int32(bClaim), int32(bHit), int32(bClaim && bHit && bSameTarget),
                int32(bConfirmedMiss), int32(bWouldVeto), int32(bFrameApplied), Label);
        }
        if (Bucket.Shots % 64u == 0) Bucket.Summary(TEXT("periodic"));
    }
}
