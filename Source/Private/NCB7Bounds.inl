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
    bool bValid=false,bBased=false;
    void Capture(AUTCharacter* P)
    {
        bBased=false; bValid=false;
        if(!P->GetRootComponent() || P->GetRootComponent()->GetAttachParent())return;
        const auto& A=P->GetBasedMovement();
        const auto& B=P->GetReplicatedBasedMovement();
        const bool AR=A.HasRelativeLocation(),BR=B.HasRelativeLocation();
        if(!AR && !BR){bValid=true;return;}
        UPrimitiveComponent* Base=AR?A.MovementBase:B.MovementBase;
        if(!IsValid(Base) || !Base->IsRegistered() || Base->GetAttachParent() ||
           (AR && A.BoneName!=NAME_None) || (BR && B.BoneName!=NAME_None) ||
           (AR && BR && A.MovementBase!=B.MovementBase))return;
        Platform=Base; Origin=Base->GetComponentLocation(); Rotation=Base->GetComponentQuat();
        Relative=AR?Origin+A.Location:P->GetActorLocation();
        Rep=BR?Origin+B.Location:P->GetActorLocation();
        bBased=true;
        bValid=!Origin.ContainsNaN() && !Rotation.ContainsNaN() &&
            !Relative.ContainsNaN() && !Rep.ContainsNaN();
    }
};
struct FBoundSample
{
    FBaseStamp Base;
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
    TWeakObjectPtr<APlayerState> Player;
    TWeakObjectPtr<UCapsuleComponent> Capsule;
    int32 Id=INDEX_NONE,Cursor=-1,Num=0;
    bool bBirth=false;
    static const int32 Cap=112;
    TArray<FBoundSample> Ring;
    const FBoundSample& Get(int32 I)const {return Ring[(Cursor+Cap-I)%Cap];}
    void Record(ATeamArenaCharacter* P,UNetDriver* D,double Now,uint32 K,
                float GameTime,bool bPose)
    {
        auto* C=P->GetCapsuleComponent();
        const bool Same=Num && Player.Get()==P->PlayerState && Id==P->PlayerState->PlayerId &&
            Capsule.Get()==C && Now>=Get(0).At && Now-Get(0).At<=.060;
        if(!Same)
        {
            bBirth=!Num && P->GetGameTimeSinceCreation()==0.f;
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
        A.Net=P->UTReplicatedMovement.Location; A.Radius=C->GetScaledCapsuleRadius();
        A.Sent.Reset();
        if(!Change)return;
        for(UNetConnection* Conn:D->ClientConnections)
        {
            if(!Conn || !Conn->Driver)continue;
            auto* Ch=Conn->ActorChannels.FindRef(P);
            if(Ch && Ch->Actor==P && Ch->LastUpdateTime==double(Conn->Driver->Time) &&
               Ch->ActorReplicator && !Ch->ActorReplicator->bLastUpdateEmpty)
                A.Sent.Add(Ch);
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
        if(!S.bPose || !S.Base.bValid || S.Base.bBased!=Base.bBased ||
           !FMath::IsFinite(S.GameTime) || S.GameTime<LastMove || S.MoveTime!=LastMove ||
           S.GameTime>End || End-S.GameTime>.060f || S.Radius!=R || S.Height!=Half ||
           S.Actual.ContainsNaN())return false;
        if(Base.bBased)
        {
            if(S.Base.Platform!=Base.Platform || !S.Base.Rotation.Equals(Base.Rotation,1.e-5f) ||
               (S.Base.Origin-Base.Origin).SizeSquared2D()>.01f ||
               FVector::DistSquared(S.Actual-S.Base.Origin,Local)>.01f ||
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

static bool OffLane(const FBounds& H,const FLane& L,AUTCharacter* P,AUTWeaponFix* W,
                    double Now,float& Clearance,float RequiredTime=BIG_NUMBER)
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
        if(!B.bValid)return false;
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
    if(!Complete && (RequiredTime!=BIG_NUMBER || !H.bBirth || H.Num==FBounds::Cap))return false;
    // Saved movement can include several moves within one flush. Include both
    // endpoints of every warp rather than interpolating across a discontinuity.
    const auto& Moves=P->SavedPositions;
    if(!Moves.Num())return false;
    for(int32 I=Moves.Num()-1;I>=0;--I)
    {
        if(!Add(Moves[I].Position))return false;
        if(Moves.Last().Time-Moves[I].Time>=.250f)break;
    }
    Clearance=float(FMath::Max(Min-L.Hi,L.Lo-Max))-R-L.Pad;
    return FMath::IsFinite(Clearance) && Clearance>0.f;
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
        if(I+1<H.Num && A.Key==H.Get(I+1).Key)continue;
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
