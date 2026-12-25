// No reflected fields. Negotiated metadata never advances the firing sequence.
// The token identifies a change in quantized movement, not a trusted position.
#pragma once
#include "Misc/Crc.h"
#include "Engine/ActorChannel.h"
#include "Engine/NetDriver.h"
#include "Net/DataReplication.h"
#include "Components/CapsuleComponent.h"

namespace NCB6
{
    static TAutoConsoleVariable<int32> Enable(TEXT("ncp.FrameReconstruction"),1,
        TEXT("329 negotiated body reconstruction. 0 keeps B5. Requires both peers and OrderPolicy 5."), ECVF_Default);
    static TAutoConsoleVariable<int32> Relevance(TEXT("ncp.FrameRelevance"),1,
        TEXT("Server-only 329 reconstruction retry for proven off-lane bodies. 0 keeps strict B6."), ECVF_Default);
    static const int32 Advert=-42041506;
    static const float Transport=-1000006.f;
    static const int32 MaxBodies=12;
    struct FMark
    {
        uint32 Key=0;
        uint8 Age=0;
    };
    struct FBatch
    {
        FMark Marks[MaxBodies];
        int32 Event=INDEX_NONE;
        uint8 Count=0, Mode=255, Cadence=0;
        float Timestamp=0.f, Stamp=0.f;
        double At=0.;
    };
    struct FShape
    {
        TWeakObjectPtr<AUTCharacter> Pawn;
        FVector Center=FVector::ZeroVector;
        float Radius=0.f, Height=0.f;
        float SampleMs=-1.f;
        bool bSlide=false;
    };
    struct FScene
    {
        TArray<FShape,TInlineAllocator<4>> Shapes;
        // Only an explicitly proven exclusion can bypass the normal order checks.
        // A missing FShape alone must never allow a shot through another player.
        TArray<TWeakObjectPtr<AUTCharacter>,TInlineAllocator<4>> Excluded;
        bool bRetried=false;
        const TCHAR* Prior=TEXT("none");
        const TCHAR* Retry=TEXT("none");
        int32 SpreadIgnored=0;
        float MinClearance=BIG_NUMBER;
        bool Excludes(AUTCharacter* P) const
        {
            return bUse && P && Excluded.Contains(TWeakObjectPtr<AUTCharacter>(P));
        }
        bool bUse=false;
        const TCHAR* Why=TEXT("not_offered");
        float Pad=0.f;
        float SpanMs=0.f;
        float StampMs=0.f;
        const FShape* Find(AUTCharacter* P) const
        {
            if (bUse) for (const FShape& S:Shapes) if(S.Pawn.Get()==P) return &S;
            return nullptr;
        }
    };
    static uint32 Token(AUTCharacter* P)
    {
        const auto& R=P->UTReplicatedMovement;
        if(!P->PlayerState || R.Location.ContainsNaN() || R.LinearVelocity.ContainsNaN()) return 0;
        const int32 V[]={P->PlayerState->PlayerId,
            FMath::RoundToInt(R.Location.X),FMath::RoundToInt(R.Location.Y),FMath::RoundToInt(R.Location.Z),
            FMath::RoundToInt(R.LinearVelocity.X),FMath::RoundToInt(R.LinearVelocity.Y),FMath::RoundToInt(R.LinearVelocity.Z),
            int32(R.AccelDir)};
        const uint32 K=FCrc::MemCrc32(V,sizeof(V))&0xffffffu;
        return K?K:1u;
    }
#if !UE_SERVER
    struct FReceipt { uint32 Key=0; double At=0.; };
    static TMap<TWeakObjectPtr<AUTCharacter>,FReceipt> Receipts;
    static FMark Observe(AUTCharacter* P,double Now)
    {
        static uint64 LastSweep=0;
        if (Receipts.Num()>64 && LastSweep+256<GFrameCounter)
        {
            for(auto It=Receipts.CreateIterator();It;++It)
                if(!It.Key().IsValid()) It.RemoveCurrent();
            LastSweep=GFrameCounter;
        }
        FReceipt& Last=Receipts.FindOrAdd(P);
        FMark Mark;
        Mark.Key=Token(P);
        if (Last.Key!=Mark.Key || Now<Last.At) {Last.Key=Mark.Key; Last.At=Now;}
        Mark.Age=uint8(FMath::Min(121,FMath::RoundToInt(float((Now-Last.At)*1000.))));
        return Mark;
    }
#endif
}
