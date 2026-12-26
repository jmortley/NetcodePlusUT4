// All networking and frame decisions run synchronously on the game thread.
// A B packet is an optional, non-firing offer. A plain 329 start is always
// the commit. The ordered reliable RPCs allow exact fallback including the
// original body/head claims and unchanged retry packet.
#pragma once
namespace NCFrameShot
{
    static TAutoConsoleVariable<int32> Enable(TEXT("ncp.FrameShot"), 1,
        TEXT("Allow negotiated frame shots for the instagib rifle, sniper and Shock primary. Requires anchor shadow mode on the server."), ECVF_Default);
    static bool Enabled() { return Enable.GetValueOnGameThread() == 1; }
    static bool Debug() { return NCShotTelemetry::CVarAgreement.GetValueOnGameThread() >= 2; }
    static const int32 Advert = -42041501;
    static const uint8 AdvertMode = 255;

    struct FPacket
    {
        TWeakObjectPtr<AUTCharacter> Claim;
        FVector Head = FVector::ZeroVector, Origin = FVector::ZeroVector;
        FRotator Aim = FRotator::ZeroRotator;
        uint8 Mode = 255;
        int32 Event = INDEX_NONE;
        float Stamp = 0.f, ClientTime = 0.f, At = 0.f;
        bool bClaim = false;
        NCB6::FBatch Batch;
    };
    struct FPeer
    {
        TWeakObjectPtr<AUTCharacter> Owner;
        TWeakObjectPtr<UWorld> World;
        TWeakObjectPtr<AController> Controller;
        TWeakObjectPtr<UNetConnection> Connection;
        FPacket Pending;
        bool bSix=false;
        NCB6::FBatch Incoming;
        bool bAvailable = false;
        bool Same(AUTCharacter* P) const
        {
            const APlayerController* PC = P ? Cast<APlayerController>(P->Controller) : nullptr;
            return PC && Owner.Get() == P && P->GetWorld() == World.Get() &&
                Controller.Get() == PC && PC->GetNetConnection() == Connection.Get();
        }
    };
    static TMap<TWeakObjectPtr<AUTWeaponFix>, FPeer> Peers;
    static void Grant(AUTWeaponFix* W, AUTCharacter* P)
    {
        for(auto It = Peers.CreateIterator(); It; ++It)
            if (!It.Key().IsValid() || !It.Value().Owner.IsValid()) It.RemoveCurrent();
        APlayerController* PC = P ? Cast<APlayerController>(P->Controller) : nullptr;
        if (!PC) return;
        FPeer& Peer = Peers.FindOrAdd(W);
        Peer = FPeer();
        Peer.Owner = P;
        Peer.World = P->GetWorld();
        Peer.Controller = PC;
        Peer.Connection = PC->GetNetConnection();
        Peer.bAvailable = true;
    }
    static FPeer* PeerFor(AUTWeaponFix* W, AUTCharacter* P)
    {
        FPeer* Peer = Peers.Find(W);
        return Peer && Peer->bAvailable && Peer->Same(P) ? Peer : nullptr;
    }

    struct FDecision
    {
        FPacket Offer;
        // Set only for an immediate ordinary shot with no pending frame.
        FVector OrdinaryHead = FVector::ZeroVector;
        FVector ServerEye = FVector::ZeroVector;
        FVector Eye = FVector::ZeroVector;
        FVector Start = FVector::ZeroVector;
        const TCHAR* Reason = TEXT("ordinary");
        int32 Earlier = 0;
        bool bCanApply = false;
        bool bApplied = false;
    };
    static TAutoConsoleVariable<int32> OrderPolicy(TEXT("ncp.OrderPolicy"),5,
        TEXT("Frame shot ordering on the server. 0=legacy, 2=solid world, 3=solid world and full RTT player depth, 4=static endpoints, 5=verified movement and posture endpoints with historical slide validation."),ECVF_Default);
    struct FOrder
    {
        int32 Mode=0, Missing=0, Checked=0, Mask=0;
        int32 SameMoving=0, SameSlide=0, GapChanged=0, GapRejected=0;
        int32 Still=0, MissingTarget=0, MissingOther=0, Culled=0, MovingShadow=0, MovingBlocked=0;
        int32 MissingOlder=0, MissingNewer=0, BadPosture=0, Discontinuous=0, StillTarget=0;
        bool bClock=false, bTeam=true;
        float Age=0.f, Ack=0.f, Miss=99999.f, TraceRadius=0.f;
        FVector From=FVector::ZeroVector, To=FVector::ZeroVector;
        TWeakObjectPtr<AUTCharacter> Target, Blocker;
        // Only the directly struck practice dummy can use this head-only limit.
        TWeakObjectPtr<AUTCharacter> WarmupContact;
        float WarmupHeadRange=0.f;
        const TCHAR* Path=TEXT("none");
        const TCHAR* Reason=TEXT("ordinary");
    };
    struct FScope
    {
        AUTWeaponFix* Weapon = nullptr;
        uint8 Mode = 255;
        FVector Start = FVector::ZeroVector;
        const FDecision* Decision = nullptr;
        int32 Event = INDEX_NONE;
        bool bView = false, bLogged = false, bClaim = false;
        bool bIncomplete = false, bBlocked = false;
        int32 BodiesRead = 0;
        FOrder Order;
        NCB6::FScene Six;
        TWeakObjectPtr<AUTCharacter> Result;
        TWeakObjectPtr<AUTCharacter> Claim;
    };
    static FScope* Trace = nullptr;
    static bool IsFrameTrace(const AUTWeaponFix* W)
    {
        return Trace && Trace->Weapon == W && Trace->bView;
    }
    static bool ApplyBody(AUTCharacter* P, FVector& Position, float& Radius, float& Height)
    {
        return Trace && Trace->bView && !Trace->Decision && NCFrameView::Visual(P, Position, Radius, Height);
    }
    static bool ClearRay(AUTCharacter* Shooter, AUTCharacter* Target, FVector Eye, FVector Point)
    {
        if (!Shooter || !Shooter->GetWorld() || Eye.ContainsNaN() || Point.ContainsNaN()) return false;
        FCollisionQueryParams Params(FName(TEXT("NCFrameCover")),true,Shooter);
        Params.AddIgnoredActor(Target);
        UWorld* World = Shooter->GetWorld();
        const bool bWeapon = World->LineTraceTestByChannel(Eye, Point, COLLISION_TRACE_WEAPON, Params);
        const bool bClear = !bWeapon && !World->LineTraceTestByChannel(Eye, Point, ECC_Visibility, Params);
        return bClear;
    }
}
