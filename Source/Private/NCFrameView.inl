// One local game viewport, game thread only. Sample the view submitted for
// rendering, not the current control rotation or a render-thread completion.
// No render fence, actor mutation, aim adjustment, or network side effects.
#pragma once
#include "NCShotPresentation.h"

#if !UE_SERVER
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "GameFramework/PlayerState.h"
#include "Misc/CoreDelegates.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "UnrealClient.h"
#endif

namespace NCFrameView
{
#if UE_SERVER
    static inline void Start() {}
    static inline bool SubmittedAim(AUTWeaponFix*, AUTCharacter*, FRotator&) { return false; }
    static int32 Count() { return 0; }
    static bool Head(AUTCharacter*, FVector&, FVector&) { return false; }
    static inline bool ReadyGeometry(AUTWeaponFix*, AUTCharacter*, FVector&) { return false; }
    static inline bool Visual(AUTCharacter*, FVector&, float&, float&) { return false; }
    static inline const TCHAR* Reason() { return TEXT("Dedicated"); }
#else
    struct FBody
    {
        TWeakObjectPtr<AUTCharacter> Pawn;
        TWeakObjectPtr<APlayerState> Player;
        TWeakObjectPtr<USkeletalMeshComponent> Mesh;
        TWeakObjectPtr<UCapsuleComponent> Capsule;
        FVector Actor;
        FVector Center;
        NCB6::FMark Mark;
        FVector HeadPoint;
        bool bHasHead = false;
        float Radius;
        float HalfHeight;
        float SlideHeight;
        bool bSliding;
        bool bCrouched;
    };

    struct FSnapshot
    {
        uint64 Frame = 0;
        float Time = 0.f;
        double RealTime = 0.;
        float Cadence=0.f;
        TWeakObjectPtr<UWorld> World;
        TWeakObjectPtr<AUTPlayerController> Controller;
        TWeakObjectPtr<APlayerCameraManager> Camera;
        TWeakObjectPtr<AUTCharacter> Shooter;
        TWeakObjectPtr<APlayerState> Player;
        TWeakObjectPtr<AUTWeaponFix> Weapon;
        TWeakObjectPtr<UGameViewportClient> Viewport;
        FVector Eye = FVector::ZeroVector;
        FRotator Aim = FRotator::ZeroRotator;
        FVector Position = FVector::ZeroVector;
        bool bCrouched = false;
        bool bSliding = false;
        TArray<FBody> Bodies;
        const TCHAR* Invalid = TEXT("NoView");
        const TCHAR* LastReason = TEXT("NoView");
        bool bReady = false;
        bool bHaveAim = false;

        const FBody* Find(const AUTCharacter* Pawn) const
        {
            for (const FBody& Body : Bodies)
                if (Body.Pawn.Get() == Pawn) return &Body;
            return nullptr;
        }

        bool Reject(const TCHAR* Label)
        {
            LastReason = Label;
            bReady = false;
            return false;
        }
    };

    static FSnapshot& Snapshot()
    {
        static FSnapshot Current;
        return Current;
    }

    static inline const TCHAR* Reason() { return Snapshot().LastReason; }

    static bool LocalView(AUTPlayerController* PC, AUTCharacter* Pawn, AUTWeaponFix* Weapon)
    {
        return IsValid(PC) && IsValid(Pawn) && IsValid(Weapon) &&
            PC->IsLocalController() && PC->GetPawn() == Pawn && Pawn->Controller == PC &&
            PC->GetViewTarget() == Pawn && !PC->IsBehindView() && IsValid(PC->PlayerCameraManager) &&
            IsValid(Pawn->PlayerState) && !Pawn->IsDead() && !Pawn->bHidden && !Pawn->IsRagdoll() &&
            !Pawn->IsPendingKillPending() && !Weapon->IsPendingKillPending() &&
            Pawn->GetWeapon() == Weapon && Weapon->GetWorld() == Pawn->GetWorld() &&
            Pawn->UTCharacterMovement && !Pawn->UTCharacterMovement->bJustTeleported;
    }

    // Match the weapon's primary trace, including same-team blockers. A hidden
    // spawn is ineligible. A reveal, death or roster change invalidates the shot.
    static bool Eligible(AUTCharacter* Pawn, AUTCharacter* Shooter, AUTWeaponFix* Weapon, AUTGameState* GS)
    {
        return Pawn != Shooter && AUTWeaponFix::IsLiveHitscanTarget(Pawn) &&
            (Weapon->bTeammatesBlockHitscan || !GS || !GS->OnSameTeam(Shooter, Pawn));
    }

    static bool ReadBody(AUTCharacter* Pawn, FBody& Out, bool bHead)
    {
        USkeletalMeshComponent* Mesh = Pawn->GetMesh();
        UCapsuleComponent* Capsule = Pawn->GetCapsuleComponent();
        if (!IsValid(Pawn->PlayerState) || !IsValid(Mesh) || !IsValid(Capsule) ||
            !Mesh->IsRegistered() || !Capsule->IsRegistered() || !Mesh->SceneProxy ||
            !Mesh->IsVisible() || Mesh->bHiddenInGame || Mesh->bOnlyOwnerSee ||
            !Pawn->UTCharacterMovement || Pawn->IsRagdoll()) return false;
        Out.Pawn = Pawn;
        Out.Player = Pawn->PlayerState;
        Out.Mesh = Mesh;
        Out.Capsule = Capsule;
        Out.Actor = Pawn->GetActorLocation();
        Out.bHasHead = bHead;
        Out.HeadPoint = bHead ? Mesh->GetSocketLocation(Pawn->HeadBone) + FVector(0.f,0.f,Pawn->HeadHeight) : FVector::ZeroVector;
        if (Out.HeadPoint.ContainsNaN()) return false;
        Out.Center = Mesh->GetComponentLocation() - Pawn->GetActorQuat().RotateVector(Pawn->GetBaseTranslationOffset());
        Out.Radius = Capsule->GetScaledCapsuleRadius();
        Out.HalfHeight = Capsule->GetScaledCapsuleHalfHeight();
        Out.bCrouched = Pawn->bIsCrouched;
        Out.bSliding = Pawn->UTCharacterMovement->bIsFloorSliding;
        Out.SlideHeight = Out.bSliding ? Pawn->SlideTargetHeight : 0.f;
        // Simulated proxies set bJustTeleported on ordinary replicated
        // position updates (TeamArenaCharacter.cpp). Bound displacement and
        // smoothing independently below instead of dropping every such packet.
        return (Pawn->Role == ROLE_SimulatedProxy || !Pawn->UTCharacterMovement->bJustTeleported) &&
            !Out.Actor.ContainsNaN() && !Out.Center.ContainsNaN() &&
            FVector::DistSquared(Out.Actor, Out.Center) <= FMath::Square(128.f) &&
            FMath::IsFinite(Out.Radius) && Out.Radius > 0.f &&
            FMath::IsFinite(Out.HalfHeight) && Out.HalfHeight > 0.f &&
            (!Out.bSliding || (FMath::IsFinite(Out.SlideHeight) && Out.SlideHeight > 0.f));
    }

    static const TCHAR* Capture(FSnapshot& S, UWorld* World, UGameViewportClient* Viewport, const FSceneView& View)
    {
        AUTPlayerController* PC = Cast<AUTPlayerController>(World->GetFirstPlayerController());
        AUTCharacter* Shooter = PC ? Cast<AUTCharacter>(PC->GetPawn()) : nullptr;
        AUTWeaponFix* Weapon = Shooter ? Cast<AUTWeaponFix>(Shooter->GetWeapon()) : nullptr;
        if (!Weapon) return TEXT("Inactive");
        const bool bBodies = NCShouldCapture(Weapon,Shooter);
        if (!bBodies && !NCProjectileViewWeapon(Weapon)) return TEXT("Inactive");
        const bool bHead = Weapon->IsA<AUTPlusSniper>();
        if (!LocalView(PC, Shooter, Weapon) || View.ViewActor != Shooter ||
            !PC->GetLocalPlayer() || PC->GetLocalPlayer()->ViewportClient != Viewport) return TEXT("ViewOwner");
        if (!View.bIsGameView || View.bIsSceneCapture || View.bIsReflectionCapture ||
            !View.IsPerspectiveProjection() || View.bCameraCut) return TEXT("ViewType");
        const FVector Dir = View.GetViewDirection();
        S.Eye = View.ViewMatrices.GetViewOrigin();
        const FVector PawnEye = Shooter->GetPawnViewLocation();
        if (S.Eye.ContainsNaN() || PawnEye.ContainsNaN() || Dir.ContainsNaN() || Dir.IsNearlyZero() ||
            FVector::DistSquared(S.Eye, PawnEye) > FMath::Square(1.5f)) return TEXT("ViewEye");
        S.Aim = Dir.Rotation().GetNormalized();
        S.Aim.Roll = 0.f;
        if (S.Aim.ContainsNaN()) return TEXT("ViewAim");
        const float Dt=World->GetDeltaSeconds();
        if (S.World.Get()!=World || S.Shooter.Get()!=Shooter || S.Weapon.Get()!=Weapon || S.Cadence<=0.f)
            S.Cadence=Dt;
        else S.Cadence+=FMath::Clamp(Dt/.16f,0.f,1.f)*(Dt-S.Cadence);
        S.World = World;
        S.Time = World->GetTimeSeconds();
        S.RealTime = FPlatformTime::Seconds();
        S.Controller = PC;
        S.Camera = PC->PlayerCameraManager;
        S.Shooter = Shooter;
        S.Weapon = Weapon;
        S.Player = Shooter->PlayerState;
        S.Viewport = Viewport;
        S.Position = Shooter->GetActorLocation();
        S.bCrouched = Shooter->bIsCrouched;
        S.bSliding = Shooter->UTCharacterMovement->bIsFloorSliding;
        // Capture rotation before validating historical bodies. Another pawn's
        // visibility or stance must not change the local firing direction.
        S.bHaveAim = true;
        if (!bBodies) return TEXT("AimOnly");
        AUTGameState* GS = World->GetGameState<AUTGameState>();
        for (FConstPawnIterator It = World->GetPawnIterator(); It; ++It)
        {
            AUTCharacter* Target = Cast<AUTCharacter>(*It);
            if (!Eligible(Target, Shooter, Weapon, GS)) continue;
            FBody Body;
            if (!ReadBody(Target, Body, bHead)) return TEXT("BodyUnavailable");
            const FPrimitiveComponentId Id = Target->GetMesh()->ComponentId;
            if (View.HiddenPrimitives.Contains(Id) ||
                (View.ShowOnlyPrimitives.Num() && !View.ShowOnlyPrimitives.Contains(Id))) return TEXT("BodyHidden");
            if(NCB6::Enable.GetValueOnGameThread()==1)Body.Mark=NCB6::Observe(Target,S.RealTime);
            S.Bodies.Add(Body);
        }
        return nullptr;
    }

    class FViewSampler final : public ISceneViewExtension
    {
    public:
        virtual void SetupViewFamily(FSceneViewFamily&) override {}
        virtual void SetupView(FSceneViewFamily&, FSceneView&) override {}
        virtual void PreRenderViewFamily_RenderThread(FRHICommandListImmediate&, FSceneViewFamily&) override {}
        virtual void PreRenderView_RenderThread(FRHICommandListImmediate&, FSceneView&) override {}
        virtual void BeginRenderViewFamily(FSceneViewFamily& Family) override
        {
            UWorld* World = Family.Scene ? Family.Scene->GetWorld() : nullptr;
            if (!World || World->GetNetMode() != NM_Client) return;
            UGameViewportClient* Viewport = World->GetGameViewport();
            if (!Viewport || !Viewport->Viewport || Family.RenderTarget != Viewport->Viewport) return;
            FSnapshot& S = Snapshot();
            S.bReady = false;
            S.bHaveAim = false;
            S.Bodies.Reset();
            S.Frame = GFrameCounter;
            S.Invalid = Family.Views.Num() == 1 && Family.Views[0] && !Viewport->bDisableWorldRendering
                ? Capture(S, World, Viewport, *Family.Views[0]) : TEXT("ViewCount");
        }
    };

    struct FRegistration
    {
        TSharedPtr<ISceneViewExtension, ESPMode::ThreadSafe> Extension;
        FDelegateHandle Exit;

        void Stop()
        {
            if (Exit.IsValid())
            {
                FCoreDelegates::OnPreExit.Remove(Exit);
                Exit.Reset();
            }
            if (Extension.IsValid() && GEngine) GEngine->ViewExtensions.Remove(Extension);
            Extension.Reset();
        }

        ~FRegistration() { Stop(); }
    };

    static void Start()
    {
        if (!GEngine || !IsInGameThread() || IsRunningDedicatedServer()) return;
        static FRegistration Registration;
        if (Registration.Extension.IsValid()) return;
        Registration.Extension = MakeShareable(new FViewSampler());
        GEngine->ViewExtensions.Add(Registration.Extension);
        Registration.Exit = FCoreDelegates::OnPreExit.AddRaw(&Registration, &FRegistration::Stop);
    }

    static bool FreshView(FSnapshot& S, AUTWeaponFix* Weapon, AUTCharacter* Shooter, bool bDirectionOnly)
    {
        if (S.Frame + 1u != GFrameCounter) return S.Reject(TEXT("ViewFrame"));
        UWorld* World = S.World.Get();
        AUTPlayerController* PC = S.Controller.Get();
        if (!World || S.Shooter.Get() != Shooter || S.Weapon.Get() != Weapon ||
            !LocalView(PC, Shooter, Weapon) || Shooter->GetWorld() != World ||
            PC->PlayerCameraManager != S.Camera.Get() || Shooter->PlayerState != S.Player.Get() ||
            !S.Viewport.IsValid() || World->GetGameViewport() != S.Viewport.Get() ||
            !PC->GetLocalPlayer() || PC->GetLocalPlayer()->ViewportClient != S.Viewport.Get())
            return S.Reject(TEXT("ViewIdentity"));
        const float Age = World->GetTimeSeconds() - S.Time;
        const double Elapsed = FPlatformTime::Seconds() - S.RealTime;
        if (!NCShotPresentation::FreshTime(Age, Elapsed, World->GetDeltaSeconds(), bDirectionOnly))
            return S.Reject(TEXT("ViewAge"));
        const FVector Position = Shooter->GetActorLocation();
        if (S.Position.ContainsNaN() || Position.ContainsNaN() ||
            FVector::DistSquared(Position, S.Position) > FMath::Square(96.f) ||
            S.bCrouched != !!Shooter->bIsCrouched ||
            S.bSliding != !!Shooter->UTCharacterMovement->bIsFloorSliding)
            return S.Reject(TEXT("ViewDiscontinuity"));

        return true;
    }

    static bool SubmittedAim(AUTWeaponFix* Weapon, AUTCharacter* Shooter, FRotator& OutAim)
    {
        FSnapshot& S = Snapshot();
        if (!S.bHaveAim) return S.Reject(S.Invalid ? S.Invalid : TEXT("NoView"));
        if (!FreshView(S, Weapon, Shooter, true)) return false;
        OutAim = S.Aim;
        return true;
    }

    // The selected shot direction is independent of eligibility for pose history.
    static bool ReadyGeometry(AUTWeaponFix* Weapon, AUTCharacter* Shooter, FVector& OutEye)
    {
        FSnapshot& S = Snapshot();
        S.bReady = false;
        if (S.Invalid) return S.Reject(S.Invalid);
        if (!FreshView(S, Weapon, Shooter, false)) return false;
        UWorld* World = S.World.Get();
        int32 Count = 0;
        AUTGameState* GS = World->GetGameState<AUTGameState>();
        for (FConstPawnIterator It = World->GetPawnIterator(); It; ++It)
        {
            AUTCharacter* Target = Cast<AUTCharacter>(*It);
            if (!Eligible(Target, Shooter, Weapon, GS)) continue;
            const FBody* Old = S.Find(Target);
            FBody Now;
            if (!Old || !ReadBody(Target, Now, false) || Old->Mesh != Now.Mesh ||
                Old->Capsule != Now.Capsule || Old->Player != Now.Player)
                return S.Reject(TEXT("BodyIdentity"));
            if (Old->bCrouched != Now.bCrouched || Old->bSliding != Now.bSliding ||
                Old->Radius != Now.Radius || Old->HalfHeight != Now.HalfHeight ||
                Old->SlideHeight != Now.SlideHeight) return S.Reject(TEXT("BodyStance"));
            if (FVector::DistSquared(Old->Actor, Now.Actor) > FMath::Square(96.f) ||
                FVector::DistSquared(Old->Center, Now.Center) > FMath::Square(96.f))
                return S.Reject(TEXT("BodyDiscontinuity"));
            ++Count;
        }
        if (Count == 0 || Count != S.Bodies.Num()) return S.Reject(TEXT("BodyRoster"));
        OutEye = S.Eye;
        S.LastReason = TEXT("Ready");
        S.bReady = true;
        return true;
    }

    static int32 Count() { return Snapshot().Bodies.Num(); }
    static bool Head(AUTCharacter* Pawn, FVector& Point, FVector& Base)
    {
        const FBody* Sample = Snapshot().Find(Pawn);
        if (!Sample || !Sample->bHasHead) return false;
        Point = Sample->HeadPoint;
        Base = Sample->Actor;
        return true;
    }

    // Only inside the caller's successfully selected B trace. Geometry is
    // before slide adjustment. The ordinary trace applies slide exactly once.
    static bool Visual(AUTCharacter* Target, FVector& OutLocation, float& OutRadius, float& OutHalfHeight)
    {
        const FSnapshot& S = Snapshot();
        if (!S.bReady || S.Frame + 1u != GFrameCounter || !Target ||
            Target->GetWorld() != S.World.Get() || !AUTWeaponFix::IsLiveHitscanTarget(Target)) return false;
        const FBody* Body = S.Find(Target);
        if (!Body || Body->Mesh.Get() != Target->GetMesh() || Body->Player.Get() != Target->PlayerState ||
            Body->Capsule.Get() != Target->GetCapsuleComponent()) return false;
        OutLocation = Body->Center;
        OutRadius = Body->Radius;
        OutHalfHeight = Body->HalfHeight;
        return true;
    }
#endif
}
