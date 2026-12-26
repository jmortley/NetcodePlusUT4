// A slide uses the running scale even if it has ended by the time the
// packet arrives. No padding, positional offset or client-reported scale.
static float NCFrameHeadRadius(AUTPlusSniper* W, AUTCharacter* P, bool bSlide)
{
    return P->HeadRadius*P->HeadScale*(bSlide ? W->RunningHeadshotScale : W->GetHeadshotScale(P));
}

static TAutoConsoleVariable<float> CVarNCHeadCorrectionMax(
    TEXT("ncp.HeadCorrectionMax"),5.f,
    TEXT("Server maximum head centre correction for confirmed sniper-family head claims (uu, 0 disables, capped at 6)."),
    ECVF_Default);

// Retry a marginal miss for a confirmed AUTPlusSniper family head claim. The body
// epoch, weapon radius and shot ray are server-owned. Do not use the world
// location from the client or let a body-only shot request a bonus.
static bool NCAdjustedRifleHead(const NCFrameShot::FScope& S, AUTPlusSniper* W,
    AUTCharacter* Target, const NCFrameShot::FOrderBody& Body, const FVector& From,
    const FVector& Direction, float Radius, FVector& Center)
{
    if (!W || !S.bClaim || S.Claim.Get()!=Target) return false;
    if (S.bView && (!S.Decision->Offer.bClaim || S.Decision->Offer.Claim.Get()!=Target))
        return false;
    // W comes from Cast<AUTPlusSniper>. Include native and Blueprint descendants.
    const float Limit=CVarNCHeadCorrectionMax.GetValueOnGameThread();
    if (!FMath::IsFinite(Limit) || Limit<=0.f) return false;
    // Never read a rejected offer. The ordinary path retains the server
    // eyes and requires its own head report on the accepted body claim.
    FVector Off=S.bView ? S.Decision->Offer.Head : S.Decision->OrdinaryHead;
    float Low, High, XY;
    if (!NCGetHeadCorrectionBand(Low,High,XY) || Off.IsZero() || Off.ContainsNaN() ||
        Off.Z<Body.Height-Low || Off.Z>Body.Height-High)
        return false;
    if (FMath::Abs(Off.X)>XY || FMath::Abs(Off.Y)>XY)
    {
        // Running animation can put the visible bone beyond the first
        // check's lateral clamp. Only a verified frame on a standing runner
        // may reuse that clamp. Never relax a hub's tighter band or use the
        // out-of-band point as the position of the head.
        if (!S.bView || XY<22.f || !Target->UTCharacterMovement || Target->bIsCrouched ||
            !Target->UTCharacterMovement->IsMovingOnGround() ||
            FMath::Abs(Body.Height-Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight())>1.f ||
            Target->UTCharacterMovement->bIsFloorSliding || Target->UTCharacterMovement->bJustTeleported ||
            MovementBaseUtility::UseRelativeLocation(Target->GetMovementBase()) ||
            !NCFrameShot::OrderBracket(Target,S.Order.Age) ||
            FMath::Abs(Off.X)>36.f || FMath::Abs(Off.Y)>36.f ||
            Off.SizeSquared2D()>Body.Radius*Body.Radius) return false;
        const FVector V=Target->GetVelocity();
        if (V.ContainsNaN() || V.SizeSquared2D()<400.f*400.f || FMath::Abs(V.Z)>1.f) return false;
        Off.X=FMath::Clamp(Off.X,-XY,XY);
        Off.Y=FMath::Clamp(Off.Y,-XY,XY);
    }
    const FVector Seen=Body.Center+Off;
    const float Along=FVector::DotProduct(Seen-From,Direction);
    if (Along<=0.f || FVector::DistSquared(Seen,From+Along*Direction)>=Radius*Radius)
        return false;
    FVector Delta=Seen-Center;
    // A displacement along the ray changes contact depth without improving
    // alignment. Leave depth alone for a confirmed frame.
    if (S.bView) Delta-=Direction*FVector::DotProduct(Delta,Direction);
    Center+=Delta.GetClampedToMaxSize(FMath::Min(Limit,6.f));
    return !Center.ContainsNaN();
}

// A bonus never changes the selected actor or the body result. A separate
// ordered slide contact must first win the depth test in NCFrameSlideContact.
bool NCFrameValidateUpgrade(AUTWeaponFix* W, AUTCharacter* Target, bool bCandidate,
                            float Radius, bool bSecondary, FVector* SlideEntry)
{
    using namespace NCFrameShot;
    const FScope* S=NCFrameShot::Trace;
    if (!S || S->Weapon!=W || !S->Decision || (S->Order.Mode!=4 && S->Order.Mode!=5)) return bCandidate;
    // A body-only B6 ray cannot be re-awarded or upgraded by a head
    // test on the B5 clock. Explicit head offers stay on the full B5 path.
    if (S->Six.bUse) return false;
    const FOrder& O=S->Order;
    const bool bFive=O.Mode==5;
    const bool bTrySlide=bFive && bSecondary && !bCandidate && SlideEntry;
    AUTCharacter* Shooter=W ? W->GetUTOwner() : nullptr;
    AUTCharacter* Blocker=nullptr;
    float Miss=99999.f, Half=0.f, Shift=0.f;
    int32 Checked=0, Skipped=0;
    bool bStill=false, bMoving=false, bSlide=false;
    auto Finish = [&](bool bAllow, const TCHAR* Reason)
    {
        if (NCFrameShot::Debug())
        {
            UE_LOG(LogUTWeaponFix,Warning,
                TEXT("[NCUpgrade] SHOT event=%d mode=%d applied=%d stage=%s candidate=%d allow=%d reason=%s target=%s blocker=%s age=%.6f radius=%.5f miss=%.5f hh=%.5f still=%d moving=%d checked=%d skipped=%d shift=%.5f"),
                S->Event,O.Mode,int32(S->bView),bSecondary?TEXT("secondary"):TEXT("bonus"),
                int32(bCandidate),int32(bAllow),Reason,*GetNameSafe(Target),*GetNameSafe(Blocker),
                O.Age*1000.f,Radius,Miss,Half,int32(bStill),int32(bMoving),Checked,Skipped,Shift);
            if (bTrySlide)
            {
                UE_LOG(LogUTWeaponFix,Warning,
                    TEXT("[NCSlide] SHOT event=%d applied=%d target=%s slide=%d claim=%d allow=%d reason=%s miss=%.5f"),
                    S->Event,int32(S->bView),*GetNameSafe(Target),int32(bSlide),int32(S->bClaim),
                    int32(bAllow),Reason,Miss);
            }
        }
        return bAllow;
    };
    if (!bCandidate && !bTrySlide) return Finish(false,TEXT("legacy_miss"));
    if (!S->bLogged || S->bBlocked || !Shooter || !Shooter->GetWorld() ||
        !Target || (!bSecondary && S->Result.Get()!=Target))
        return Finish(false,TEXT("identity"));
    if (!O.bClock || !FMath::IsFinite(O.Age) || O.Age<=0.f)
        return Finish(false,TEXT("clock"));
    const FVector A=S->Decision->ServerEye, B=S->Decision->Eye;
    if (A.ContainsNaN() || B.ContainsNaN() || O.From.ContainsNaN() || O.To.ContainsNaN() ||
        !FMath::IsFinite(Radius) || Radius<=0.f)
        return Finish(false,TEXT("invalid"));

    UWorld* World=Shooter->GetWorld();
    AUTGameState* GS=World->GetGameState<AUTGameState>();
    AUTPlusSniper* Sniper=Cast<AUTPlusSniper>(W);
    if (bTrySlide)
    {
        // A conflicting positive claim can block the rear hit, never award
        // damage to a different actor. No second chance after an order veto.
        if (!Sniper || S->bClaim || S->Result.Get()!=O.Target.Get() ||
            O.Blocker.IsValid() || O.Mask || O.Missing || O.TraceRadius!=0.f)
            return Finish(false,TEXT("prior"));
        if (!GS || Target==Shooter || Target->GetWorld()!=World ||
            !AUTWeaponFix::IsLiveHitscanTarget(Target) || !Target->bCanBeDamaged ||
            !Shooter->PlayerState || !Target->PlayerState || GS->OnSameTeam(Shooter,Target))
            return Finish(false,TEXT("ineligible"));
    }
    FOrderBody Body;
    if (!(bFive ? ReadBody5(Target,O.Age,Body,bStill,bMoving,nullptr,false,&bSlide) :
                  ReadBody4(Target,O.Age,Body,bStill,bMoving)))
        return Finish(false,TEXT("target_history"));
    Half=Body.Height;
    if (bTrySlide && !bSlide) return Finish(false,TEXT("not_slide"));
    // One posture correction, shared with the B4 secondary head search.
    FVector Center=HeadCenter4(Target,O.Age,Body);
    if (Center.ContainsNaN()) return Finish(false,TEXT("center"));
    const FVector Direction=(O.To-O.From).GetSafeNormal();
    if (Direction.IsNearlyZero()) return Finish(false,TEXT("ray"));
    float Along=FVector::DotProduct(Center-O.From,Direction);
    float Dist2=FVector::DistSquared(Center,O.From+Along*Direction);
    if (bFive && !bSecondary && !bSlide && Dist2>=Radius*Radius)
    {
        const FVector Original=Center;
        if (NCAdjustedRifleHead(*S,Sniper,Target,Body,O.From,Direction,Radius,Center))
        {
            Shift=FVector::Dist(Center,Original);
            Along=FVector::DotProduct(Center-O.From,Direction);
            Dist2=FVector::DistSquared(Center,O.From+Along*Direction);
        }
    }
    Miss=FMath::Sqrt(Dist2)-Radius;
    if (!FMath::IsFinite(Miss) || Miss>=0.f) return Finish(false,TEXT("miss"));
    const float Back=FMath::Sqrt(FMath::Max(0.f,Radius*Radius-Dist2));
    const float First=FMath::Max(0.f,Along-Back);
    const float Limit=bFive && !bSecondary && O.WarmupContact.Get()==Target
        ? O.WarmupHeadRange : FVector::Dist(O.From,O.To);
    if (!FMath::IsFinite(Limit) || Along+Back<0.f || First>Limit) return Finish(false,TEXT("range"));
    if (bTrySlide && (First<=0.f || First>=FVector::Dist(O.From,O.To)))
        return Finish(false,TEXT("contact"));
    const FVector Entry=O.From+First*Direction;

    FCollisionQueryParams Free(FName(TEXT("NCHeadUpgrade")),true,Shooter);
    Free.AddIgnoredActor(Target);
    for (FConstPawnIterator It=World->GetPawnIterator(); It; ++It)
    {
        APawn* P=It->Get();
        if (P && P!=Shooter && P!=Target) Free.AddIgnoredActor(P);
    }
    const FVector Eyes[2]={A,B};
    for (const FVector& Eye : Eyes)
    {
        if (World->LineTraceTestByChannel(Eye,Entry,COLLISION_TRACE_WEAPON,Free) ||
            World->LineTraceTestByChannel(Eye,Entry,ECC_Visibility,Free))
            return Finish(false,TEXT("solid"));
    }
    // The initial muzzle trace uses WEAPONNOCHARACTER. A thin panel may
    // independently block the weapon or visibility channel only at the muzzle.
    if (bTrySlide && (World->LineTraceTestByChannel(O.From,Entry,COLLISION_TRACE_WEAPON,Free) ||
                      World->LineTraceTestByChannel(O.From,Entry,ECC_Visibility,Free)))
        return Finish(false,TEXT("solid"));
    for (FConstPawnIterator It=World->GetPawnIterator(); It; ++It)
    {
        AUTCharacter* P=Cast<AUTCharacter>(*It);
        if (P==Shooter || P==Target || !AUTWeaponFix::IsLiveHitscanTarget(P)) continue;
        if (!O.bTeam && GS && GS->OnSameTeam(Shooter,P)) continue;
        FOrderBody Other;
        bool bOtherStill=false, bOtherMoving=false, bOtherSlide=false;
        if (!(bFive ? ReadBody5(P,O.Age,Other,bOtherStill,bOtherMoving,nullptr,false,&bOtherSlide) :
                      ReadBody4(P,O.Age,Other,bOtherStill,bOtherMoving)))
        {
            // A head can extend beyond the XY footprint of the capsule.
            if (!bTrySlide && (ClearUnknown4(P,O.Age,A,B,Entry) ||
                (bFive && RemoteBlockerClear(W,P,O.Age,O.From,Entry,A,B,O.TraceRadius))))
            {
                ++Skipped;
                continue;
            }
            Blocker=P;
            return Finish(false,TEXT("blocker_history"));
        }
        ++Checked;
        if (Occludes(A,Entry,Other) || Occludes(B,Entry,Other) ||
            (bTrySlide && Occludes(O.From,Entry,Other)))
        {
            Blocker=P;
            return Finish(false,TEXT("player"));
        }
        if (bTrySlide)
        {
            FOrderBody Head=Other;
            Head.Center=HeadCenter4(P,O.Age,Other);
            Head.Height=Head.Radius=NCFrameHeadRadius(Sniper,P,bOtherSlide);
            if (Head.Center.ContainsNaN() || !FMath::IsFinite(Head.Radius) || Head.Radius<=0.f ||
                Occludes(A,Entry,Head) || Occludes(B,Entry,Head) || Occludes(O.From,Entry,Head))
            {
                Blocker=P;
                return Finish(false,TEXT("nearer_head"));
            }
        }
    }
    if (bTrySlide)
    {
        // Only the ordinary final ordering gate may register the contact.
        // Keep the actual entry point to avoid retesting the legacy epoch.
        if (!NCFrameAllowHead(W,Target,Entry,Radius)) return Finish(false,TEXT("order"));
        *SlideEntry=Entry;
        return Finish(true,TEXT("slide_pass"));
    }
    return Finish(true,TEXT("pass"));
}

// O.To is the original world-clipped endpoint, before HitScanTrace writes
// its pawn result. Compare historical contacts on this one immutable ray.
// true consumes the secondary search, including ambiguous/blocked contacts.
bool NCFrameSlideContact(AUTPlusSniper* W, AUTCharacter* Primary,
                         AUTCharacter*& Winner, FVector& Entry)
{
    using namespace NCFrameShot;
    FScope* S=NCFrameShot::Trace;
    if (!S || S->Weapon!=W || !S->Decision || !S->bLogged || S->bBlocked) return false;
    FOrder& O=S->Order;
    AUTCharacter* Shooter=W->GetUTOwner();
    if (O.Mode!=5 || !O.bClock || O.TraceRadius!=0.f || !Shooter || !Shooter->GetWorld() ||
        !Shooter->GetCharacterMovement() || O.From.ContainsNaN() || O.To.ContainsNaN() ||
        S->Result.Get()!=Primary || O.Target.Get()!=Primary) return false;
    UWorld* World=Shooter->GetWorld();
    AUTGameState* GS=World->GetGameState<AUTGameState>();
    const FVector Dir=(O.To-O.From).GetSafeNormal();
    float Best=FVector::Dist(O.From,O.To), Radius=0.f;
    if (Dir.IsNearlyZero() || !FMath::IsFinite(Best)) return false;
    AUTCharacter* Front=nullptr;
    FOrderBody PrimaryBody={}, PrimaryHead={};
    bool bKnownPrimary=false;
    for (FConstPawnIterator It=World->GetPawnIterator(); It; ++It)
    {
        AUTCharacter* P=Cast<AUTCharacter>(*It);
        if (P==Shooter || !AUTWeaponFix::IsLiveHitscanTarget(P)) continue;
        if (!O.bTeam && GS && GS->OnSameTeam(Shooter,P)) continue;
        FOrderBody Body;
        bool bStill=false, bMoving=false, bSlide=false;
        if(S->Six.bUse)
        {
            if(S->Six.Excludes(P))continue;
            if(!ReadSix(*S,P,Body))continue;
            bSlide=S->Six.Find(P)->bSlide;
        }
        else if (!ReadBody5(P,O.Age,Body,bStill,bMoving,nullptr,false,&bSlide)) continue;
        if (!bSlide && P!=Primary) continue;
        const FVector Center=HeadCenter4(P,O.Age,Body);
        const float R=NCFrameHeadRadius(W,P,bSlide);
        if (Center.ContainsNaN() || !FMath::IsFinite(R) || R<=0.f) continue;
        if (P==Primary)
        {
            PrimaryBody=PrimaryHead=Body;
            PrimaryHead.Center=Center;
            PrimaryHead.Height=PrimaryHead.Radius=R;
            bKnownPrimary=true;
            continue;
        }
        const float Along=FVector::DotProduct(Center-O.From,Dir);
        const float Delta=R*R-FVector::DistSquared(Center,O.From+Along*Dir);
        if (!(Delta>0.f)) continue;
        const float Back=FMath::Sqrt(Delta);
        const float First=FMath::Max(0.f,Along-Back);
        if (Along+Back<=0.f || First>=Best) continue;
        Best=First;
        Front=P;
        Radius=R;
    }
    if (!Front) return false;
    Entry=O.From+Best*Dir;
    // Keep an earlier primary contact, including an earlier head. A tie
    // falls through to the inclusive blocker test and pays neither player.
    const FVector Before=O.From+FMath::Max(0.f,Best-.01f)*Dir;
    if (bKnownPrimary && (Occludes(O.From,Before,PrimaryBody) ||
                          Occludes(O.From,Before,PrimaryHead))) return false;
    int32 Older=INDEX_NONE, Newer=INDEX_NONE;
    const bool bHistory=(!FindServerRateDispatch(W) && !FindFireAnchor(W)) ||
        HasContinuousRenderHistory(Front,O.Age,O.Age,Older,Newer);
    if ((!Primary || bKnownPrimary) && bHistory &&
        NCFrameValidateUpgrade(W,Front,false,Radius,true,&Entry))
    {
        Winner=Front;
        return true;
    }
    // An earlier contact exists but cannot be awarded. Do not fall through
    // to the farther player or retry the legacy selector at another epoch.
    S->bBlocked=true;
    S->Result=nullptr;
    O.Blocker=Front;
    O.Reason=TEXT("slide_block");
    Winner=nullptr;
    return true;
}
