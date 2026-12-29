// Included after NCOrder. A rising lift can reach the shot before the server
// processes it. Test only the claimed rider, once, at the normal order time.
// Never move a world component or lengthen the trace used by any other target.
namespace NCFrameShot
{
    static TAutoConsoleVariable<int32> LiftRewind(TEXT("ncp.LiftRewind"),1,
        TEXT("Check exact hits on riders above verified vertical decks at the server shot time (0 disables the retry)."),
        ECVF_Default);

    // Require consecutive, measured world positions on a single rigid deck.
    // A rider running across the deck or leaving it keeps normal validation.
    static bool LiftPose(ATeamArenaCharacter* Rider, float Age, FOrderBody& Body,
                         UPrimitiveComponent*& Deck, float& Top)
    {
        const auto* H=ServerBounds(Rider,Age);
        if(!H || !H->Num || !Rider->PlayerState || H->Player.Get()!=Rider->PlayerState ||
           H->Id!=Rider->PlayerState->PlayerId || H->Capsule.Get()!=Rider->GetCapsuleComponent() ||
           !Rider->GetCapsuleComponent() || !Rider->UTCharacterMovement || Rider->IsRagdoll() ||
           Rider->bIsCrouched || Rider->UTCharacterMovement->bIsFloorSliding ||
           Rider->UTCharacterMovement->bJustTeleported || !Rider->UTCharacterMovement->IsMovingOnGround())
            return false;

        NCB6::FBaseStamp Base;
        Base.Capture(Rider);
        Deck=Base.Platform.Get();
        if(!Base.bValid || !Base.bLiftDeck || !Deck || Deck!=Rider->GetMovementBase())return false;
        const float Now=Rider->GetWorld()->GetTimeSeconds(), At=Now-Age;
        Body.Pawn=Rider;
        Body.Height=Rider->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        Body.Radius=Rider->GetCapsuleComponent()->GetScaledCapsuleRadius();
        if(!FMath::IsFinite(Now) || !(At<Now) || !FMath::IsFinite(Body.Height) ||
           !FMath::IsFinite(Body.Radius) || Body.Radius<=0.f || Body.Height<Body.Radius)return false;
        float End=Now;
        FVector Newer=Rider->GetActorLocation();
        if(Newer.ContainsNaN())return false;
        // The live deck may have just ticked before the pawn updated. Use the
        // last *paired* measurement for the local offset in that case.
        const auto& Last=H->Get(0);
        if(!Last.Base.bValid || !Last.Base.SameDeck(Base) ||
           FVector::DistSquared(Base.Origin,Last.Base.Origin)>FMath::Square(96.f))return false;
        const FVector Local=Newer-((Newer==Last.Actual) ? Last.Base.Origin : Base.Origin);
        for(int32 I=0;I<H->Num;++I)
        {
            const auto& S=H->Get(I);
            if(!S.bPose || !S.Base.bValid || !S.Base.SameDeck(Base) ||
               S.Radius!=Body.Radius || S.Height!=Body.Height || S.Actual.ContainsNaN() ||
               !FMath::IsFinite(S.GameTime) || S.GameTime>End || End-S.GameTime>.060f ||
               FVector::DistSquared(S.Actual-S.Base.Origin,Local)>.01f ||
               FVector::DistSquared(S.Actual,Newer)>FMath::Square(96.f))return false;
            if(S.GameTime<=At)
            {
                if(End<=S.GameTime)return false;
                Body.Center=FMath::Lerp(S.Actual,Newer,(At-S.GameTime)/(End-S.GameTime));
                const float Rise=Base.Origin.Z-(Body.Center.Z-Local.Z);
                Top=Deck->Bounds.GetBox().Max.Z-Rise;
                return !Body.Center.ContainsNaN() && FMath::IsFinite(Top) && Rise>1.f;
            }
            Newer=S.Actual;
            End=S.GameTime;
        }
        return false;
    }

    template<typename TEntry>
    static bool TryLiftContact(FScope& S, AUTCharacter* Shooter, AUTCharacter* Claim,
        const FVector& EndTrace, const FHitResult& WorldHit, TEntry& RayEntry,
        FVector& Entry, FVector& AxisPoint, float& Radius)
    {
        auto& O=S.Order;
        auto* Rider=Cast<ATeamArenaCharacter>(Claim);
        if(!Shooter || !Rider || Rider==Shooter || !S.Decision || !S.bClaim ||
           S.Claim.Get()!=Rider || !O.bClock || O.Mode!=5 || O.TraceRadius!=0.f ||
           S.Six.bUse || S.bIncomplete || WorldHit.bStartPenetrating ||
           !AUTWeaponFix::IsLiveHitscanTarget(Rider) || LiftRewind.GetValueOnGameThread()==0)
            return false;
        UWorld* World=Shooter->GetWorld();
        if(!World || Rider->GetWorld()!=World)return false;
        auto* GS=World->GetGameState<AUTGameState>();
        if(!GS || (!O.bTeam && GS->OnSameTeam(Shooter,Rider)))return false;
        FOrderBody Body;
        UPrimitiveComponent* Deck=nullptr;
        float Top=0.f;
        if(!LiftPose(Rider,O.Age,Body,Deck,Top))return false;
        const FVector Delta=EndTrace-O.From;
        const float Range=Delta.Size();
        float Distance=0.f;
        if(!FMath::IsFinite(Range) || Range<=0.f ||
           !RayEntry(Body.Center,Body.Height-Body.Radius,Body.Radius,Distance,Range) ||
           !FMath::IsFinite(Distance) || Distance<=0.f || Distance>Range)return false;
        if(WorldHit.bBlockingHit && WorldHit.GetComponent()!=Deck &&
           FVector::DistSquared(O.From,WorldHit.Location)<=Distance*Distance)return false;

        const FVector Contact=O.From+Delta*(Distance/Range);
        // Both ends of each segment must clear the top of the entire historical
        // bounding box. This rules out shots from below or through the deck.
        if(Contact.ContainsNaN() || Contact.Z<=Top+1.f)return false;
        const FVector Starts[]={O.From,S.Decision->ServerEye,S.Decision->Eye};
        FCollisionQueryParams Free(FName(TEXT("NCLiftCover")),true,Shooter);
        Free.AddIgnoredActor(Rider);
        Free.AddIgnoredComponent(Deck);
        for(const auto& Start:Starts)
        {
            if(Start.ContainsNaN() || Start.Z<=Top+1.f ||
               World->LineTraceTestByChannel(Start,Contact,COLLISION_TRACE_WEAPONNOCHARACTER,Free) ||
               World->LineTraceTestByChannel(Start,Contact,COLLISION_TRACE_WEAPON,Free) ||
               World->LineTraceTestByChannel(Start,Contact,ECC_Visibility,Free))return false;
        }
        for(FConstPawnIterator It=World->GetPawnIterator();It;++It)
        {
            auto* P=Cast<AUTCharacter>(*It);
            if(P==Shooter || P==Rider || !AUTWeaponFix::IsLiveHitscanTarget(P))continue;
            if(!O.bTeam && GS->OnSameTeam(Shooter,P))continue;
            bool Still=false,Moving=false;
            FOrderBody Other;
            if(!ReadBody5(P,O.Age,Other,Still,Moving))return false;
            for(const auto& Start:Starts)if(Occludes(Start,Contact,Other))return false;
        }
        const float Half=Body.Height-Body.Radius;
        FVector Axis=Body.Center;
        Axis.Z+=FMath::Clamp(Contact.Z-Body.Center.Z,-Half,Half);
        const float Miss=FVector::Dist(Contact,Axis)-Body.Radius;
        if(!FMath::IsFinite(Miss) || FMath::Abs(Miss)>.1f)return false;
        Entry=Contact;
        Radius=Body.Radius;
        AxisPoint=Axis;
        O.Path=TEXT("body");
        O.Target=Rider;
        O.Reason=TEXT("lift");
        O.Miss=Miss;
        O.Mask=0;
        return true;
    }
}
