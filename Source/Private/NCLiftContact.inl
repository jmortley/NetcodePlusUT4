// Included after NCOrder. A rising lift can reach the shot before the server
// processes it. Test only the claimed rider, once, at the normal order time.
// Never move a world component or lengthen the trace used by any other target.
namespace NCFrameShot
{
    static TAutoConsoleVariable<int32> LiftRewind(TEXT("ncp.LiftRewind"),1,
        TEXT("Check exact hits on riders and launches above verified vertical decks at the server shot time (0 disables the retry)."),
        ECVF_Default);

    // Only a missing newer move may use the independent server-tick samples.
    // Bad posture, a broken bracket, or a missing blocker still fails closed.
    static bool LiftRetryAllowed(const FOrder& O,bool bBlocked)
    {
        if(!bBlocked)return true;
        if(!FCString::Strcmp(O.Reason,TEXT("target_history")))
            return O.MissingTarget==1 && O.MissingNewer==1 && !O.MissingOther &&
                !O.MissingOlder && !O.BadPosture && !O.Discontinuous;
        return !FCString::Strcmp(O.Reason,TEXT("solid")) ||
               !FCString::Strcmp(O.Reason,TEXT("solid_full")) ||
               !FCString::Strcmp(O.Reason,TEXT("miss"));
    }

    // Interpolate one bracket at the normal order age. For a launch we
    // continue walking backwards to prove takeoff from this exact deck.
    static bool LiftPose(ATeamArenaCharacter* Rider, float Age, bool MissingNewer,
                         FOrderBody& Body,
                         UPrimitiveComponent*& Deck, float& Top)
    {
        const auto* H=ServerBounds(Rider,Age);
        if(!H || !H->Num || !Rider->PlayerState || H->Player.Get()!=Rider->PlayerState ||
           H->Id!=Rider->PlayerState->PlayerId || H->Capsule.Get()!=Rider->GetCapsuleComponent() ||
           !Rider->GetCapsuleComponent() || !Rider->UTCharacterMovement || Rider->IsRagdoll() ||
           !Rider->SavedPositions.Num())return false;

        const float Now=Rider->GetWorld()->GetTimeSeconds(), At=Now-Age;
        Body.Pawn=Rider;
        Body.Height=Rider->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        Body.Radius=Rider->GetCapsuleComponent()->GetScaledCapsuleRadius();
        if(!FMath::IsFinite(Now) || !(At<Now) || !FMath::IsFinite(Body.Height) ||
           !FMath::IsFinite(Body.Radius) || Body.Radius<=0.f || Body.Height<Body.Radius)return false;

        const auto& Move=Rider->SavedPositions.Last();
        const auto& Q=Rider->OrderPostures();
        if(Move.bTeleported || !FMath::IsFinite(Move.Time) || Move.Time>Now ||
           Move.Position.ContainsNaN() || !Q.Num() || Q.Last().Time!=Move.Time ||
           (MissingNewer && !(Move.Time<At)))return false;
        const auto& Last=H->Get(0);
        NCB6::FBaseStamp Base, Reference=H->LiftReference;
        Base.Capture(Rider);
        NCB6::FLiftFrame Live;
        Live.Capture(Rider,Base,&Last.Lift,Reference,Now);
        if(!Live.bRiding && !Live.bFlying)return false;
        Deck=Reference.Platform.Get();
        if(!Deck || (Live.bFlying && At-Live.Launch>.250f))return false;

        FVector Newer=Rider->GetActorLocation();
        if(Newer.ContainsNaN())return false;
        float End=Now, NewMove=Move.Time;
        auto Next=Live;
        // Based movement may still be waiting for its tick after a deck update.
        if(Live.bRiding && Last.Lift.bRiding && Newer==Last.Actual)
        {
            if(FMath::Abs(Live.Z-Last.Lift.Z)>96.f)return false;
            Next=Last.Lift;
        }
        bool Found=false;
        for(int32 I=0;I<H->Num;++I)
        {
            const auto& S=H->Get(I);
            const auto& L=S.Lift;
            if(!S.bPose || (!L.bRiding && !L.bFlying) ||
               S.Radius!=Body.Radius || S.Height!=Body.Height || S.Actual.ContainsNaN() ||
               !FMath::IsFinite(S.GameTime) || S.GameTime>End || End-S.GameTime>.060f ||
               !FMath::IsFinite(S.MoveTime) || S.MoveTime>NewMove ||
               ((S.Actual-Newer).SizeSquared2D()>.01f && End-NewMove>.060f) ||
               FMath::Abs(L.Z-Next.Z)>96.f ||
               FMath::Abs((L.Top-L.Z)-(Live.Top-Live.Z))>.1f ||
               FVector::DistSquared(S.Actual,Newer)>FMath::Square(96.f) ||
               (S.Actual-Newer).SizeSquared2D()>FMath::Square(64.f))return false;
            if(L.bRiding)
            {
                if(!S.Base.bValid || !S.Base.SameDeck(Reference))return false;
                if(Next.bRiding)
                {
                    if(FMath::Abs((S.Actual.Z-L.Z)-(Newer.Z-Next.Z))>.1f)return false;
                }
                else if(Next.Launch!=End || Newer.Z<=S.Actual.Z)return false;
            }
            else if(!Next.bFlying || L.Launch!=Next.Launch || S.Actual.Z>Newer.Z+.1f)
                return false;

            if(!Found && S.GameTime<=At)
            {
                if(End<=S.GameTime)return false;
                const float Alpha=(At-S.GameTime)/(End-S.GameTime);
                Body.Center=FMath::Lerp(S.Actual,Newer,Alpha);
                // Only the local offset borrows the last paired height. Cover
                // still uses the actual deck measurement at both endpoints.
                Top=FMath::Lerp(L.Top,I==0 ? Live.Top : Next.Top,Alpha);
                if(Body.Center.ContainsNaN() || !FMath::IsFinite(Top))return false;
                // Keep normal validation on a level or descending platform
                // unless we are filling the gap after the last client move.
                if(Live.bRiding && !MissingNewer && Live.Top<=Top+1.f)return false;
                Found=true;
            }
            if(Found && L.bRiding)
            {
                // A single network flush can include several client moves.
                // Check their posture too, including the move held at S.
                for(int32 J=Q.Num()-1;J>=0;--J)
                {
                    const auto& Pose=Q[J];
                    if(!FMath::IsFinite(Pose.Time))return false;
                    if(Pose.Time<S.MoveTime)break;
                    if(Pose.bTeleported ||
                       Pose.bFloorSliding || Pose.HalfHeight!=Body.Height)return false;
                }
                const auto& Moves=Rider->SavedPositions;
                for(int32 J=Moves.Num()-1;J>=0 && Moves[J].Time>=S.MoveTime;--J)
                    if(Moves[J].bTeleported)return false;
                return true;
            }
            Newer=S.Actual;
            End=S.GameTime;
            NewMove=S.MoveTime;
            Next=L;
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
        const bool MissingNewer=!FCString::Strcmp(O.Reason,TEXT("target_history"));
        if(!LiftPose(Rider,O.Age,MissingNewer,Body,Deck,Top))return false;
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
