// Included inside namespace NCB6. Separate from the reconstruction ring:
// a warp or a moving base invalidates interpolation. It must never erase
// the near side of a crossing from this independent exclusion proof.
// UE 4.15 applies a relative base update as base-world-position + offset.
// Bound that path too. Restrict this proof to a single vertically moving
// platform, never a bone, parent attachment or a rotating/translating base.
struct FBaseStamp
{
    TWeakObjectPtr<UPrimitiveComponent> Platform;
    FVector Origin=FVector::ZeroVector,Relative=FVector::ZeroVector,Rep=FVector::ZeroVector;
    FQuat Rotation=FQuat::Identity;
    bool bValid=false,bBased=false,bLiftDeck=false;
    TWeakObjectPtr<USceneComponent> LiftRoot;
    FVector RootPos=FVector::ZeroVector;
    FQuat RootRot=FQuat::Identity;
    FVector RootScale=FVector::ZeroVector,DeckScale=FVector::ZeroVector;
    bool SameDeck(const FBaseStamp& Live) const
    {
        return bLiftDeck && Live.bLiftDeck && LiftRoot.IsValid() && LiftRoot==Live.LiftRoot &&
            RootPos==Live.RootPos && RootRot.Equals(Live.RootRot,1.e-5f) &&
            RootScale==Live.RootScale && DeckScale==Live.DeckScale &&
            Platform==Live.Platform && Rotation.Equals(Live.Rotation,1.e-5f) &&
            (Origin-Live.Origin).SizeSquared2D()<=.01f;
    }
    bool CaptureDeck(AUTCharacter* P,UPrimitiveComponent* Base)
    {
        bLiftDeck=false;
        if(!IsValid(Base) || !Base->IsRegistered())return false;
        auto* Root=Base->GetAttachParent();
        // Only the collision deck of an actual lift on a fixed root.
        // The visual preview, decorations, nested movers and bones are ineligible.
        auto* Lift=Cast<AUTLift>(Base->GetOwner());
        if(!IsValid(Lift) || Lift->GetEncroachComponent()!=Base ||
           !IsValid(Root) || !Root->IsRegistered() || Root->GetOwner()!=Lift ||
           Lift->GetRootComponent()!=Root || Root->GetAttachParent() ||
           Base->GetAttachSocketName()!=NAME_None || Base->GetWorld()!=P->GetWorld())return false;
        LiftRoot=Root; RootPos=Root->GetComponentLocation();
        RootRot=Root->GetComponentQuat(); RootScale=Root->GetComponentScale();
        DeckScale=Base->GetComponentScale();
        if(RootPos.ContainsNaN() || RootRot.ContainsNaN() || RootScale.ContainsNaN() ||
           DeckScale.ContainsNaN())return false;
        Platform=Base; Origin=Base->GetComponentLocation(); Rotation=Base->GetComponentQuat();
        bLiftDeck=!Origin.ContainsNaN() && !Rotation.ContainsNaN();
        return bLiftDeck;
    }
    void Capture(AUTCharacter* P)
    {
        bBased=false; bValid=false; bLiftDeck=false; LiftRoot.Reset();
        if(!P->GetRootComponent() || P->GetRootComponent()->GetAttachParent())return;
        const auto& A=P->GetBasedMovement();
        const auto& B=P->GetReplicatedBasedMovement();
        const bool AR=A.HasRelativeLocation(),BR=B.HasRelativeLocation();
        if(!AR && !BR){bValid=true;return;}
        UPrimitiveComponent* Base=AR?A.MovementBase:B.MovementBase;
        if(!IsValid(Base) || !Base->IsRegistered() ||
           (AR && A.BoneName!=NAME_None) || (BR && B.BoneName!=NAME_None) ||
           (AR && BR && A.MovementBase!=B.MovementBase))return;
        if(Base->GetAttachParent() && (!AR || !CaptureDeck(P,Base)))return;
        Platform=Base; Origin=Base->GetComponentLocation(); Rotation=Base->GetComponentQuat();
        Relative=AR?Origin+A.Location:P->GetActorLocation();
        Rep=BR?Origin+B.Location:P->GetActorLocation();
        bBased=true;
        bValid=!Origin.ContainsNaN() && !Rotation.ContainsNaN() &&
            !Relative.ContainsNaN() && !Rep.ContainsNaN();
    }
};
// Only the first flush after a witnessed spawn may use this record.
// An observed birth never restores a truncated interpolation track.
struct FBirth
{
    TWeakObjectPtr<UNetDriver> Driver;
    TWeakObjectPtr<UCapsuleComponent> Capsule;
    FVector Origin=FVector::ZeroVector;
    float Radius=0.f, Creation=0.f;
    double At=0.;
};
// Independent of the replicated base used by the bystander and gap checks.
// Keep measuring the actual deck briefly after takeoff. Never infer its
// motion from an airborne pawn, or keep the pawn based after it jumps.
struct FLiftFrame
{
    bool bRiding=false, bFlying=false;
    float Z=0.f, Top=0.f, Launch=0.f;

    void Capture(ATeamArenaCharacter* P,const FBaseStamp& Base,const FLiftFrame* Prev,
                 FBaseStamp& Reference,float Time)
    {
        *this=FLiftFrame();
        auto* Move=P->UTCharacterMovement;
        if(!Move || P->bIsCrouched || Move->bIsFloorSliding || Move->bJustTeleported)return;
        if(Base.bValid && Base.bLiftDeck && Base.Platform.IsValid() &&
           Base.Platform.Get()==P->GetMovementBase() &&
           Move->IsMovingOnGround())
        {
            Reference=Base;
            Z=Base.Origin.Z;
            bRiding=true;
        }
        else
        {
            if(!Prev || (!Prev->bRiding && !Prev->bFlying) || P->GetMovementBase() ||
               !Move->IsFalling() || !P->GetRootComponent() ||
               P->GetRootComponent()->GetAttachParent())return;
            Launch=Prev->bFlying ? Prev->Launch : Time;
            if(Time<Launch || Time-Launch>.500f || P->GetVelocity().ContainsNaN() ||
               P->GetVelocity().Z<=0.f)return;
            // The replicated base can trail the first unbased server tick.
            const auto& Rep=P->GetReplicatedBasedMovement();
            if(Rep.HasRelativeLocation() && (Prev->bFlying || Rep.BoneName!=NAME_None ||
               Rep.MovementBase!=Reference.Platform.Get()))return;
            FBaseStamp Current;
            if(!Current.CaptureDeck(P,Reference.Platform.Get()) || !Current.SameDeck(Reference))return;
            Z=Current.Origin.Z;
            bFlying=true;
        }
        Top=Reference.Platform.Get()->Bounds.GetBox().Max.Z;
        if(!FMath::IsFinite(Top))bRiding=bFlying=false;
    }
};
struct FBoundSample
{
    FBaseStamp Base;
    FLiftFrame Lift;
    double At=0.;
    float GameTime=0.f,MoveTime=0.f,Height=0.f;
    bool bPose=false;
    FVector Actual=FVector::ZeroVector,Net=FVector::ZeroVector;
    float Radius=0.f;
    uint32 Key=0;
    TArray<TWeakObjectPtr<UActorChannel>,TInlineAllocator<10>> Sent;
};
struct FBounds
{
    FBaseStamp LiftReference;
    TWeakObjectPtr<APlayerState> Player;
    TWeakObjectPtr<UCapsuleComponent> Capsule;
    int32 Id=INDEX_NONE,Cursor=-1,Num=0;
    bool bBirth=false;
    FBirth Witness;
    static const int32 Cap=112;
    TArray<FBoundSample> Ring;
    // A replay can gather a new movement before a particular game channel
    // runs. Remember skipped channels only until their FIRST evaluation.
    TArray<TWeakObjectPtr<UActorChannel>,TInlineAllocator<10>> Pending;
    double PendingSince=0.;
    const FBoundSample& Get(int32 I)const {return Ring[(Cursor+Cap-I)%Cap];}
    void Record(ATeamArenaCharacter* P,UNetDriver* D,double Now,uint32 K,
                float GameTime,bool bPose,const FBirth* Born)
    {
        auto* C=P->GetCapsuleComponent();
        const bool Same=Num && Player.Get()==P->PlayerState && Id==P->PlayerState->PlayerId &&
            Capsule.Get()==C && Now>=Get(0).At && Now-Get(0).At<=.060;
        if(!Same)
        {
            bBirth=!Num && P->GetGameTimeSinceCreation()==0.f;
            Witness=FBirth();
            if(!Num && !bBirth && Born && Born->Driver.Get()==D && Born->Capsule.Get()==C &&
               Born->Creation==P->CreationTime && Now>=Born->At && Now-Born->At<=.060 &&
               GameTime>=Born->Creation && GameTime-Born->Creation<=.060f)
                Witness=*Born;
            Player=P->PlayerState; Id=P->PlayerState->PlayerId; Capsule=C;
            Num=0; Cursor=-1;
        }
        const bool Change=!Num || Get(0).Key!=K;
        if(!Ring.Num()) Ring.SetNum(Cap);
        Cursor=(Cursor+1)%Cap;
        if(Num<Cap)++Num;
        FBoundSample& A=Ring[Cursor];
        A.At=Now; A.Key=K; A.Actual=P->GetActorLocation();
        A.GameTime=GameTime;
        A.MoveTime=P->SavedPositions.Num()?P->SavedPositions.Last().Time:0.f;
        A.Height=C->GetScaledCapsuleHalfHeight();
        A.bPose=bPose;
        A.Base.Capture(P);
        A.Lift.Capture(P,A.Base,Num>1?&Get(1).Lift:nullptr,LiftReference,GameTime);
        A.Net=P->UTReplicatedMovement.Location; A.Radius=C->GetScaledCapsuleRadius();
        A.Sent.Reset();
        if(!Change)
        {
            if(!Pending.Num())return;
            if(Now-PendingSince>.060){Pending.Reset();return;}
            for(int32 I=Pending.Num()-1;I>=0;--I)
            {
                UActorChannel* Ch=Pending[I].Get();
                UNetConnection* Conn=Ch?Ch->Connection:nullptr;
                if(Conn && Conn->Driver==D && Ch->Actor==P &&
                   Conn->ActorChannels.FindRef(P)==Ch && Ch->ActorReplicator)
                {
                    if(Ch->LastUpdateTime!=double(D->Time))continue;
                    // Never use a later unrelated write after an empty pass.
                    if(!Ch->ActorReplicator->bLastUpdateEmpty)
                    {
                        // Require a recent different key on this exact channel.
                        // An unsent intermediate change cannot re-date an old key.
                        for(int32 J=1;J<Num && Now-Get(J).At<=.060;++J)
                        {
                            const auto& Prev=Get(J);
                            if(!Prev.Sent.Contains(Pending[I]))continue;
                            if(Prev.Key!=K)A.Sent.Add(Ch);
                            break;
                        }
                    }
                }
                Pending.RemoveAtSwap(I,1,false);
            }
            return;
        }
        Pending.Reset();
        PendingSince=Now;
        for(UNetConnection* Conn:D->ClientConnections)
        {
            if(!Conn || !Conn->Driver)continue;
            auto* Ch=Conn->ActorChannels.FindRef(P);
            if(!Ch || Ch->Actor!=P || !Ch->ActorReplicator || Conn->Driver!=D)continue;
            if(Ch->LastUpdateTime!=double(D->Time))Pending.Add(Ch);
            else if(!Ch->ActorReplicator->bLastUpdateEmpty)A.Sent.Add(Ch);
        }
    }
};

// Between client moves, use actual server ticks in world time. A reported
// velocity does not move the capsule. A vertical lift may, but only interpolate
// between measured endpoints on the same base with the same local pose.
static bool ReadGapSample(const FBounds& H,ATeamArenaCharacter* P,float Now,
                          float At,float LastMove,FVector& Center)
{
    if(!P || !H.Num || !P->PlayerState || H.Player.Get()!=P->PlayerState ||
       H.Id!=P->PlayerState->PlayerId || !P->GetCapsuleComponent() ||
       H.Capsule.Get()!=P->GetCapsuleComponent() || P->IsRagdoll() ||
       !FMath::IsFinite(Now) || !FMath::IsFinite(At) || !FMath::IsFinite(LastMove) ||
       !(LastMove<At && At<Now) || Now-At>.2501f || !P->SavedPositions.Num())return false;
    const auto& Last=P->SavedPositions.Last();
    if(Last.Time!=LastMove || Last.bTeleported || Last.Position.ContainsNaN())return false;
    const float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
    const float Half=P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
    if(!FMath::IsFinite(R) || !FMath::IsFinite(Half) || R<=0.f || Half<R)return false;
    FBaseStamp Base;
    Base.Capture(P);
    const FVector Here=P->GetActorLocation();
    if(!Base.bValid || Here.ContainsNaN())return false;
    FVector Local=Here-Base.Origin;
    if(Base.bBased)
    {
        if(!Base.Platform.IsValid() || Base.Platform.Get()!=P->GetMovementBase() ||
           (Here-Last.Position).SizeSquared2D()>.01f)return false;
        // A packet can run after the base tick but before based movement.
        // If the capsule is still exactly at the last measured position,
        // use that sample's base for the local offset. Never advance the pawn.
        const auto& Latest=H.Get(0);
        if((Here-Latest.Actual).IsZero())
        {
            if(FVector::DistSquared(Base.Origin,Latest.Base.Origin)>FMath::Square(96.f))return false;
            Local=Here-Latest.Base.Origin;
        }
    }
    else if(!(Here-Last.Position).IsZero())return false;
    FVector Newer=Here;
    float End=Now;
    for(int32 I=0;I<H.Num;++I)
    {
        const auto& S=H.Get(I);
        // The end-of-tick bounds can precede the move saved at that same
        // world time. Only accept its older move stamp at the exact boundary,
        // with identical authoritative positions on the same verified lift.
        const bool bLiftBoundary=Base.bLiftDeck && S.GameTime==LastMove &&
            FMath::IsFinite(S.MoveTime) && S.MoveTime<LastMove && S.Actual==Last.Position;
        if(!S.bPose || !S.Base.bValid || S.Base.bBased!=Base.bBased ||
           !FMath::IsFinite(S.GameTime) || S.GameTime<LastMove ||
           (S.MoveTime!=LastMove && !bLiftBoundary) ||
           S.GameTime>End || End-S.GameTime>.060f || S.Radius!=R || S.Height!=Half ||
           S.Actual.ContainsNaN())return false;
        if(Base.bBased)
        {
            if(Base.bLiftDeck ? !S.Base.SameDeck(Base) :
               (S.Base.bLiftDeck || S.Base.Platform!=Base.Platform ||
                !S.Base.Rotation.Equals(Base.Rotation,1.e-5f) ||
                (S.Base.Origin-Base.Origin).SizeSquared2D()>.01f))return false;
            if(FVector::DistSquared(S.Actual-S.Base.Origin,Local)>.01f ||
               FVector::DistSquared(S.Actual,Newer)>FMath::Square(96.f))return false;
        }
        else if(!(S.Actual-Here).IsZero())return false;
        if(S.GameTime<=At)
        {
            Center=S.Actual+(Newer-S.Actual)*((At-S.GameTime)/(End-S.GameTime));
            return !Center.ContainsNaN();
        }
        End=S.GameTime;
        Newer=S.Actual;
    }
    return false;
}

// The lane proof must cover the largest padding the qualified body trace
// can actually use. The server supplies the measured RTT in milliseconds.
static constexpr float MaxBodyPad=12.f;
static float ClaimedBodyPad(float ServerRTTMs, float SearchPad)
{
    const float Cap=(ServerRTTMs>0.f && ServerRTTMs<215.f) ? MaxBodyPad : 4.f;
    return FMath::IsFinite(SearchPad) ? FMath::Clamp(SearchPad,0.f,Cap) : 0.f;
}

// A vertical strip contains every segment from either validated eye to
// every possible point on the firing line (including the muzzle offset).
// Project on its horizontal normal. A pawn must stay STRICTLY on one side
// for the entire interval. Never use endpoint distance independently.
struct FLane
{
    FVector Start=FVector::ZeroVector;
    double NX=0., NY=0., Lo=0., Hi=0.;
    float Pad=0.f;
    bool bValid=false;
    double Project(const FVector& V)const
    {
        return (double(V.X)-Start.X)*NX+(double(V.Y)-Start.Y)*NY;
    }
    FLane(const FVector& A,const FVector& B,const FVector& E,const FVector& SE,float Trace)
    {
        if(A.ContainsNaN() || B.ContainsNaN() || E.ContainsNaN() || SE.ContainsNaN() ||
            !FMath::IsFinite(Trace) || Trace<0.f)return;
        const FVector D=B-A;
        const float Length=D.Size2D();
        if(!FMath::IsFinite(Length) || Length<1.f || Length<.001f*D.Size())return;
        Start=A; NX=-double(D.Y)/Length; NY=double(D.X)/Length;
        Lo=FMath::Min(0.,FMath::Min(Project(B),FMath::Min(Project(E),Project(SE))));
        Hi=FMath::Max(0.,FMath::Max(Project(B),FMath::Max(Project(E),Project(SE))));
        // Model envelope, one movement step, body pad, quantization, trace.
        Pad=128.f+96.f+MaxBodyPad+2.f+Trace;
        bValid=FMath::IsFinite(Pad);
    }
};

struct FRange
{
    double Lower=0.,Upper=0.;
};
static bool BoundsRange(const FBounds& H,const FLane& L,AUTCharacter* P,AUTWeaponFix* W,
                        double Now,float& Clearance,float RequiredTime,FRange* Range)
{
    if(!L.bValid || !P || !P->IsA<ATeamArenaCharacter>() || !P->PlayerState ||
       !P->UTCharacterMovement || !P->GetCapsuleComponent() || P->IsRagdoll() ||
       P->PlayerState!=H.Player.Get() || P->PlayerState->PlayerId!=H.Id ||
       P->GetCapsuleComponent()!=H.Capsule.Get() || !H.Num || Now<H.Get(0).At ||
       Now-H.Get(0).At>.060)return false;
    float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
    if(!FMath::IsFinite(R)||R<=0.f)return false;
    // TeamArenaCharacter's head is centered above the capsule axis. A
    // sliding sniper candidate can therefore extend the horizontal radius.
    if(auto* Sniper=Cast<AUTPlusSniper>(W))
    {
        const float Head=P->HeadRadius*P->HeadScale*Sniper->RunningHeadshotScale;
        if(!FMath::IsFinite(Head)||Head<=0.f)return false;
        R=FMath::Max(R,Head);
    }
    double Min=BIG_NUMBER,Max=-BIG_NUMBER;
    auto Add=[&](const FVector& V)
    {
        if(V.ContainsNaN())return false;
        const double D=L.Project(V);
        Min=FMath::Min(Min,D);
        Max=FMath::Max(Max,D);
        return true;
    };
    if(!Add(P->GetActorLocation()) || !Add(P->UTReplicatedMovement.Location))return false;
    FBaseStamp Current;
    Current.Capture(P);
    const FBaseStamp* Reference=nullptr;
    auto AddBase=[&](const FBaseStamp& B)
    {
        if(!B.bValid || B.bLiftDeck)return false; // Keep exclusion behavior unchanged.
        if(!B.bBased)return true;
        if(!B.Platform.IsValid())return false;
        if(!Reference)Reference=&B;
        if(Reference->Platform!=B.Platform ||
           (Reference->Origin-B.Origin).SizeSquared2D()>1.f ||
           !Reference->Rotation.Equals(B.Rotation,1.e-5f))return false;
        return Add(B.Relative) && Add(B.Rep);
    };
    if(!AddBase(Current))return false;
    bool Complete=false;
    for(int32 I=0;I<H.Num;++I)
    {
        const FBoundSample& A=H.Get(I);
        if(RequiredTime!=BIG_NUMBER && (!FMath::IsFinite(RequiredTime) ||
           !FMath::IsFinite(A.GameTime) || A.GameTime<=0.f ||
           (I>0 && A.GameTime>H.Get(I-1).GameTime)))return false;
        if(!FMath::IsFinite(A.Radius) || A.Radius<=0.f || !Add(A.Actual) || !Add(A.Net) ||
           !AddBase(A.Base))return false;
        R=FMath::Max(R,A.Radius);
        // Include the first sample preceding the entire possible token window.
        if(Now-A.At>=.250 && A.GameTime<=RequiredTime){Complete=true;break;}
    }
    if(!Complete)
    {
        if(RequiredTime!=BIG_NUMBER || H.Num==FBounds::Cap)return false;
        if(!H.bBirth)
        {
            // Cover the spawn endpoint as well as all later actual,
            // replicated, base-relative and saved movement endpoints.
            const auto& S=H.Witness;
            if(!S.Driver.IsValid() || !P->GetWorld() || S.Driver.Get()!=P->GetWorld()->GetNetDriver() ||
               S.Capsule!=H.Capsule || S.Creation!=P->CreationTime ||
               S.Radius<=0.f || !FMath::IsFinite(S.Radius) || !Add(S.Origin))return false;
            R=FMath::Max(R,S.Radius);
        }
    }
    // Saved movement can include several moves within one flush. Include both
    // endpoints of every warp rather than interpolating across a discontinuity.
    const auto& Moves=P->SavedPositions;
    if(!Moves.Num())return false;
    for(int32 I=Moves.Num()-1;I>=0;--I)
    {
        if(!Add(Moves[I].Position))return false;
        if(Moves.Last().Time-Moves[I].Time>=.250f)break;
    }
    if(Range)
    {
        Range->Lower=Min-R-L.Pad;
        Range->Upper=Max+R+L.Pad;
        return FMath::IsFinite(Range->Lower) && FMath::IsFinite(Range->Upper);
    }
    Clearance=float(FMath::Max(Min-L.Hi,L.Lo-Max))-R-L.Pad;
    return FMath::IsFinite(Clearance) && Clearance>0.f;
}

static bool OffLane(const FBounds& H,const FLane& L,AUTCharacter* P,AUTWeaponFix* W,
                    double Now,float& Clearance,float RequiredTime=BIG_NUMBER)
{
    return BoundsRange(H,L,P,W,Now,Clearance,RequiredTime,nullptr);
}

// An off-lane exemption can excuse missing interpolation, never missing
// evidence that the movement token went to this connection. Identical key,
// channel, receipt-time and cadence constraints to Resolve. Idle keys whose
// transmission cannot be demonstrated remain on the ordinary path.
static int32 VerifyOffLaneMark(const FBounds& H,const FBatch& B,UActorChannel* Channel,
                               double Now,float RTT)
{
    int32 Match=INDEX_NONE;
    for(int32 I=0;I<H.Num;++I)
    {
        const FBoundSample& A=H.Get(I);
        const double Age=Now-A.At;
        if(Age>.250)break;
        if(!A.Sent.Contains(TWeakObjectPtr<UActorChannel>(Channel)))continue;
        for(int32 M=0;M<B.Count;++M)
        {
            if(A.Key!=B.Marks[M].Key || B.Marks[M].Age>120)continue;
            const double Receipt=double(B.Marks[M].Age)*.001;
            const double Delta=Age-Receipt-RTT;
            if(Delta<-.011 || Delta>.014+double(B.Cadence)*.0001 || Age<Receipt)continue;
            if(Match!=INDEX_NONE)return INDEX_NONE;
            Match=M;
        }
    }
    return Match;
}
