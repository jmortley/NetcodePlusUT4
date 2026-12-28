// Only the server constructs hit geometry. An incomplete batch leaves the entire
// ordinary B5 pipeline intact. Once a reconstruction passes, a miss is final.
#pragma once
namespace NCB6
{
    static bool Enabled(){return Enable.GetValueOnGameThread()==1 && NCFrameShot::OrderPolicy.GetValueOnGameThread()==5;}
    struct FSample
    {
        double Time=0.;
        uint32 Key=0;
        FVector Loc=FVector::ZeroVector,Vel=FVector::ZeroVector;
        float Radius=0.f,Height=0.f,Slide=0.f;
        bool bGround=false;
        // Only populated on the first tick of a slide with a stale key.
        TArray<TWeakObjectPtr<UActorChannel>,TInlineAllocator<4>> SkippedSlide;
        TArray<TWeakObjectPtr<UActorChannel>,TInlineAllocator<10>> Sent;
    };
    struct FTrack
    {
        TWeakObjectPtr<APlayerState> Player;
        TArray<FSample> Samples;
        int32 Cursor=-1;
        int32 Num=0;
        float LastMove=-1.f;
        static const int32 Capacity=112;
        const FSample& Get(int32 Back) const {return Samples[(Cursor-Back+Capacity)%Capacity];}
        void Reset(){Cursor=-1;Num=0;LastMove=-1.f;}
        FSample& Push()
        {
            if(!Samples.Num()) Samples.SetNum(Capacity);
            Cursor=(Cursor+1)%Capacity;
            if(Num<Capacity) ++Num;
            FSample& X=Samples[Cursor]; X.Sent.Reset(); X.SkippedSlide.Reset(); return X;
        }
    };
    #include "NCB7Bounds.inl"
    struct FWorldData
    {
        TMap<TWeakObjectPtr<AUTCharacter>,FTrack> Tracks;
        TMap<TWeakObjectPtr<AUTCharacter>,FBounds> Bounds;
        TMap<TWeakObjectPtr<AUTCharacter>,FBirth> Fresh;
        FDelegateHandle Flush,Spawn;
    };
    static TMap<TWeakObjectPtr<UWorld>,FWorldData> Worlds;
    static FDelegateHandle Cleanup;

    static void OnSpawn(AActor* Actor)
    {
        auto* P=Cast<ATeamArenaCharacter>(Actor);
        UWorld* W=P?P->GetWorld():nullptr;
        auto* D=W?W->GetNetDriver():nullptr;
        auto* State=W?Worlds.Find(W):nullptr;
        if(!D || !State || D->ServerConnection || State->Bounds.Contains(P) || !Enabled())return;
        auto* Cap=P->GetCapsuleComponent();
        FBaseStamp Base;
        Base.Capture(P);
        if(!Cap || !Base.bValid || Base.bBased || P->GetActorLocation().ContainsNaN())return;
        for(auto* Conn:D->ClientConnections)
            if(Conn && Conn->ActorChannels.FindRef(P))return;
        FBirth& S=State->Fresh.FindOrAdd(P);
        S.At=FPlatformTime::Seconds(); S.Driver=D; S.Capsule=Cap;
        S.Origin=P->GetActorLocation(); S.Radius=Cap->GetScaledCapsuleRadius();
        S.Creation=P->CreationTime;
    }

    static FVector Packed(const FVector& A)
    {
        return FVector(float(FMath::RoundToInt(A.X)),float(FMath::RoundToInt(A.Y)),float(FMath::RoundToInt(A.Z)));
    }
    // LastUpdateTime alone is also updated for an empty replication pass.
    // Require an actual actor property send on this connection. Movement is
    // identified by a changed serialized key; this is not a per-property ACK.
    static void PostFlush(TWeakObjectPtr<UWorld> Weak)
    {
        UWorld* World=Weak.Get();
        FWorldData* Data=Worlds.Find(Weak);
        if(!Data || !World) return;
        auto Fresh=MoveTemp(Data->Fresh);
        UNetDriver* Driver=World->GetNetDriver();
        if(!Driver || NCFrameShot::OrderPolicy.GetValueOnGameThread()!=5)
        {
            Data->Tracks.Reset(); Data->Bounds.Reset(); return;
        }
        // Mode 5 needs actual poses even if token reconstruction is disabled.
        const bool bReconstruct=Enabled();
        if(!bReconstruct)Data->Tracks.Reset();
        for(auto It=Data->Bounds.CreateIterator();It;++It)
            if(!It.Key().IsValid())It.RemoveCurrent();
        const double Now=FPlatformTime::Seconds();
        for(auto It=Data->Tracks.CreateIterator();It;++It)
            if(!It.Key().IsValid()) It.RemoveCurrent();
        for(FConstPawnIterator It=World->GetPawnIterator();It;++It)
        {
            ATeamArenaCharacter* P=Cast<ATeamArenaCharacter>(*It);
            if(!P) continue;
            auto* Cap=P->GetCapsuleComponent();
            if(!AUTWeaponFix::IsLiveHitscanTarget(P) || !Cap || !P->UTCharacterMovement ||
                P->IsRagdoll() || !P->PlayerState)
            {
                Data->Bounds.Remove(P); Data->Tracks.Remove(P); continue;
            }
            const uint32 K=Token(P);
            if(!K) {Data->Bounds.Remove(P); Data->Tracks.Remove(P); continue;}
            const bool bPose=P->SavedPositions.Num() && !P->SavedPositions.Last().bTeleported &&
                !P->UTCharacterMovement->bJustTeleported && !P->UTCharacterMovement->bIsFloorSliding;
            auto& Bounds=Data->Bounds.FindOrAdd(P);
            Bounds.Record(P,Driver,Now,K,World->GetTimeSeconds(),bPose,Fresh.Find(P));
            if(!bReconstruct || MovementBaseUtility::UseRelativeLocation(P->GetMovementBase()) || !P->SavedPositions.Num())
            {
                Data->Tracks.Remove(P); continue;
            }
            FTrack& H=Data->Tracks.FindOrAdd(P);
            const auto& Moves=P->SavedPositions;
            const auto& R=P->UTReplicatedMovement;
            const FVector Loc=Packed(R.Location);
            bool Reset=H.Player.Get()!=P->PlayerState || Moves.Last().Time<H.LastMove;
            for(int32 J=Moves.Num()-1;J>=0 && Moves[J].Time>=H.LastMove;--J)
                if(Moves[J].bTeleported) {Reset=true; break;}
            if(H.Num && (Now-H.Get(0).Time>.060 || FVector::DistSquared(H.Get(0).Loc,Loc)>FMath::Square(96.f)))Reset=true;
            if(Reset) H.Reset();
            H.Player=P->PlayerState;
            H.LastMove=Moves.Last().Time;
            FSample& X=H.Push();
            X.Key=K; X.Time=Now; X.Loc=Loc; X.Vel=Packed(R.LinearVelocity);
            X.Radius=Cap->GetScaledCapsuleRadius(); X.Height=Cap->GetScaledCapsuleHalfHeight();
            X.Slide=P->UTCharacterMovement->bIsFloorSliding ? P->SlideTargetHeight : X.Height;
            // A simulated proxy walks between corrections only with a usable
            // floor. A server-only base cannot be resolved by the client.
            // Record this at replication, never infer it from the shot ray.
            const auto* Base=P->GetMovementBase();
            X.bGround=bPose && X.Vel.Z==0.f && P->UTCharacterMovement->IsMovingOnGround() &&
                P->UTCharacterMovement->CurrentFloor.IsWalkableFloor() &&
                Base && Base->Mobility==EComponentMobility::Static && Base->IsFullNameStableForNetworking();
            // Use the same channel proof in both the strict and off-lane paths.
            X.Sent=Bounds.Get(0).Sent;
            if(H.Num>=2 && X.Slide<X.Height && H.Get(1).Slide==H.Get(1).Height &&
               H.Get(1).Key==K && X.Height==H.Get(1).Height && X.Radius==H.Get(1).Radius)
            {
                for(auto* Conn:Driver->ClientConnections)
                {
                    UActorChannel* Ch=Conn?Conn->ActorChannels.FindRef(P):nullptr;
                    if(Conn && Conn->Driver==Driver && Ch && Ch->Actor==P &&
                       Ch->ActorReplicator && Ch->LastUpdateTime!=double(Driver->Time))
                        X.SkippedSlide.Add(Ch);
                }
            }
        }
    }
    static void Forget(UWorld* W,bool,bool)
    {
        if(auto* D=Worlds.Find(W))
        {
            W->RemoveOnActorSpawnedHandler(D->Spawn);
            W->OnPostTickFlush().Remove(D->Flush);
            Worlds.Remove(W);
        }
#if !UE_SERVER
        for(auto It=Receipts.CreateIterator();It;++It)
            if(!It.Key().IsValid() || It.Key()->GetWorld()==W) It.RemoveCurrent();
#endif
    }
    static void Watch(UWorld* W)
    {
        if(!W || Worlds.Contains(W))return;
        auto& State=Worlds.FindOrAdd(W);
        State.Spawn=W->AddOnActorSpawnedHandler(FOnActorSpawned::FDelegate::CreateStatic(&OnSpawn));
        State.Flush=W->OnPostTickFlush().AddStatic(&PostFlush,TWeakObjectPtr<UWorld>(W));
    }

    // Two 24-bit fingerprints per optional message. Divide by a power of
    // two for exact IEEE float round trips within the existing offset bounds.
    // Age in ms, cadence in tenths of ms. No client coordinates are supplied.
    static void Receive(NCFrameShot::FPeer& Peer,uint8 Mode,int32 Event,float TS,
        uint8 Index,const FVector& Keys,const FVector& Ages)
    {
        auto& B=Peer.Incoming;
        if(Index==0) B=FBatch();
        const int32 A=FMath::RoundToInt(Ages.X), D=FMath::RoundToInt(Ages.Y);
        const int32 Period=FMath::RoundToInt(Ages.Z);
        const double Now=FPlatformTime::Seconds();
        const float Stamp=Keys.Z*1024.f;
        const float L=Keys.X*32768.f, R=Keys.Y*32768.f;
        if(Index!=B.Count || Index%2 || Index+2>MaxBodies || Stamp<=0.f ||
           L<1.f || R<0.f || L>16777215.f || R>16777215.f ||
           float(int32(L))!=L || float(int32(R))!=R ||
           A<0 || A>121 || D<0 || D>121 || Period<10 || Period>250 ||
           !Ages.Equals(FVector(float(A),float(D),float(Period)),.01f) ||
           (Index && (B.Event!=Event || B.Timestamp!=TS || B.Mode!=Mode || B.Stamp!=Stamp ||
              B.Cadence!=Period || Now-B.At>.020)))
        { B=FBatch(); return; }
        if(!Index) {B.Event=Event; B.Mode=Mode; B.Timestamp=TS; B.Stamp=Stamp; B.At=Now; B.Cadence=uint8(Period);}
        B.Marks[Index].Key=uint32(L); B.Marks[Index].Age=uint8(A); ++B.Count;
        if(R>0.f) {B.Marks[Index+1].Key=uint32(R); B.Marks[Index+1].Age=uint8(D); ++B.Count;}
    }
    static void Pair(NCFrameShot::FPeer& Peer,NCFrameShot::FPacket& Pending)
    {
        const FBatch& B=Peer.Incoming;
        if(Peer.bSix && B.Count && B.Timestamp==Pending.ClientTime && B.Stamp==Pending.Stamp &&
            B.Mode==Pending.Mode && B.Event==Pending.Event && FPlatformTime::Seconds()-B.At<=.020)
            Pending.Batch=B;
        Peer.Incoming=FBatch();
    }

    static const TCHAR* Resolve(const FTrack& H,AUTCharacter* P,UNetConnection* C,const FBatch& B,
        uint32& Consumed,float Rtt,double Now,FShape& Out)
    {
        if(!P || !C || H.Player.Get()!=P->PlayerState || !H.Num || P->IsRagdoll() ||
           MovementBaseUtility::UseRelativeLocation(P->GetMovementBase()) ||
           Now-H.Get(0).Time>.060 || H.Get(0).Time-H.Get(H.Num-1).Time<.320)
            return TEXT("history");
        if(P->SavedPositions.Num())
            for(int32 J=P->SavedPositions.Num()-1;J>=0 && P->SavedPositions[J].Time>=H.LastMove;--J)
                if(P->SavedPositions[J].bTeleported) return TEXT("teleport");
        const TWeakObjectPtr<UActorChannel> Channel(C->ActorChannels.FindRef(P));
        if(!Channel.IsValid())return TEXT("channel");
        const double Step=double(B.Cadence)*.0001;
        int32 Pick=-1,Mark=-1;
        double End=0.;
        const TCHAR* Failure=TEXT("no_key");
        for(int32 I=0;I<H.Num;++I)
        {
            const auto& A=H.Get(I);
            const double Age=Now-A.Time;
            if(Age>.250)break;
            if(I && H.Get(I-1).Time-A.Time>.060)return TEXT("gap");
            if(I+1>=H.Num)continue;
            if(A.Key==H.Get(I+1).Key && !A.Sent.Contains(Channel))continue;
            for(int32 M=0;M<B.Count;++M)
            {
                const auto& K=B.Marks[M];
                if(K.Key!=A.Key || K.Age>120)continue;
                if(!A.Sent.Contains(Channel))
                {
                    // An older, skipped gather cannot erase a later failed clock check.
                    if(!FCString::Strcmp(Failure,TEXT("no_key")))Failure=TEXT("unsent");
                    continue;
                }
                const double Receipt=double(K.Age)*.001;
                const double Delta=Age-Receipt-Rtt;
                // Server dispatch precedes replication, the client submits one
                // frame before firing. Allow for tick phase, never choose by ray.
                if(Delta<-.011 || Delta>.014+Step || Age<Receipt)
                {Failure=TEXT("clock");continue;}
                if(Pick>=0)return TEXT("ambiguous");
                Pick=I; Mark=M; End=A.Time+Receipt;
            }
        }
        // Long-idle pawns have no recent change to identify. Accept only a
        // server-confirmed constant pose across the entire relevant window.
        if(Pick<0 && H.Get(0).Vel.IsZero())
        {
            for(int32 M=0;M<B.Count;++M)
            {
                const auto& K=B.Marks[M];
                if(K.Key!=H.Get(0).Key || K.Age!=121)continue;
                const double MinTime=Now-Rtt-.120;
                for(int32 I=0;I<H.Num && H.Get(I).Time>=MinTime;++I)
                    if(H.Get(I).Key!=K.Key || H.Get(I).Height!=H.Get(0).Height ||
                       H.Get(I).Slide!=H.Get(0).Slide) return TEXT("idle_change");
                if(Pick>=0)return TEXT("duplicate");
                Pick=0; Mark=M; End=Now-Rtt;
                while(Pick+1<H.Num && H.Get(Pick).Time>End) ++Pick;
            }
        }
        if(Pick<0)return Failure;
        // A stale moving anchor cannot establish continued walking.
        if(H.Get(Pick).bGround && !H.Get(Pick).Vel.IsZero() && B.Marks[Mark].Age>60)
            return TEXT("ground_gap");
        if(Consumed&(1u<<Mark))return TEXT("reuse");
        Consumed|=1u<<Mark;
        const int32 Count=FMath::CeilToInt(float(.320/Step));
        if(Count>320 || End-Count*Step<H.Get(H.Num-1).Time)return TEXT("short");
        // A late first write anchors the receipt to the actual game send.
        // Do not start moving the simulated proxy at an earlier replay tick.
        int32 BeforeSend=Pick;
        if(B.Marks[Mark].Age<121 && Pick+1<H.Num && H.Get(Pick+1).Key==H.Get(Pick).Key)
        {
            const auto& Body=H.Get(Pick);
            while(++BeforeSend<H.Num)
            {
                const auto& Older=H.Get(BeforeSend);
                if(Body.Time-Older.Time>.060)return TEXT("unsent");
                if(Older.Sent.Contains(Channel))
                {
                    if(Older.Key==Body.Key)return TEXT("ambiguous");
                    break;
                }
                if(Older.Radius!=Body.Radius || Older.Height!=Body.Height ||
                   Older.Slide!=Body.Slide || Older.bGround!=Body.bGround)return TEXT("stance");
            }
            if(BeforeSend>=H.Num)return TEXT("unsent");
        }
        int32 Back=H.Num-1;
        FVector Model=FVector::ZeroVector,Position=FVector::ZeroVector;
        float Vertical=0.f;
        float GroundTime=0.f;
        uint32 Previous=0;
        const float Dt=float(Step);
        for(int32 L=Count;L>=0;--L)
        {
            const double T=End-Step*L;
            while(Back>Pick && H.Get(Back-1).Time<=T) --Back;
            const auto& X=H.Get(Back>Pick && Back<BeforeSend?BeforeSend:Back);
            if(X.Key!=Previous)
            {
                Position=X.Loc;
                Vertical=X.Vel.Z;
                GroundTime=0.f;
                if(!Previous) Model=Position;
                Previous=X.Key;
            }
            const float A=FMath::Min(1.f,Dt/(X.Vel.IsZero()?.025f:.050f));
            Model+=(Position-Model)*A;
            if(X.Vel.Z!=0.f)
            {
                Vertical-=2150.f*Dt;
                const FVector Move(X.Vel.X*Dt,X.Vel.Y*Dt,Vertical*Dt);
                Model+=Move;
                Position+=Move;
            }
            else
            {
                // UT simulates movement before presenting the smoothed mesh.
                // Reset on each new packet, retain the mesh smoothing error,
                // and bound old intervals even when a packet was skipped.
                if(X.bGround && GroundTime<.060f && !X.Vel.IsZero())
                {
                    const float Slice=FMath::Min(Dt,.060f-GroundTime);
                    const FVector Move(X.Vel.X*Slice,X.Vel.Y*Slice,0.f);
                    Model+=Move;
                    Position+=Move;
                    GroundTime+=Slice;
                }
                Model.Z=Position.Z;
            }
        }
        const auto& Body=H.Get(Pick);
        // Movement tokens deliberately omit posture. Do not reuse a capsule
        // across a posture transition within a run of identical movements.
        for(int32 J=Pick-1;J>=0 && H.Get(J).Key==Body.Key;--J)
        {
            const auto& Other=H.Get(J);
            if(Other.Radius!=Body.Radius || Other.Height!=Body.Height ||
               (Other.bGround!=Body.bGround && !Body.Vel.IsZero()))return TEXT("stance");
            if(Other.Slide!=Body.Slide)
            {
                // The channel skipped this post-click slide entry. Require the
                // server to still see a slide at the next distinct movement
                // write. A movement key alone cannot prove posture delivery.
                if(J<=0 || B.Marks[Mark].Age>=121 || Other.Time<=End+.0005 ||
                   Body.Slide!=Body.Height || Other.Slide>=Other.Height ||
                   !Other.SkippedSlide.Contains(Channel) || H.Get(J-1).Key==Body.Key ||
                   H.Get(J-1).Slide!=Other.Slide || H.Get(J-1).Slide>=H.Get(J-1).Height ||
                   !FMath::IsFinite(H.Get(J-1).Height) || !H.Get(J-1).Sent.Contains(Channel))
                    return TEXT("stance");
            }
        }
        if(B.Marks[Mark].Age<121)Out.SampleMs=float((Now-End)*1000.);
        Out.bSlide=Body.Slide!=Body.Height;
        if(Model.ContainsNaN() || FVector::DistSquared(Model,Body.Loc)>FMath::Square(128.f) ||
           !FMath::IsFinite(Body.Slide) || !FMath::IsFinite(Body.Height) || !FMath::IsFinite(Body.Radius) ||
           Body.Slide<=0.f || Body.Height<=0.f || Body.Radius<=0.f) return TEXT("envelope");
        // Eye traces alone cannot prove the pawn could round a corner.
        // Abandon the entire B6 scene on a blocked walk, before selecting
        // a hit. Other players have historical contacts of their own.
        if(Body.bGround && !Body.Vel.IsZero() && FVector::DistSquared(Body.Loc,Model)>.01f)
        {
            FCollisionQueryParams Query(NAME_None,false,P);
            FCollisionResponseParams Response;
            Response.CollisionResponse.SetResponse(ECC_Pawn,ECR_Ignore);
            if(!P->GetWorld() || P->GetWorld()->SweepTestByChannel(Body.Loc,Model,FQuat::Identity,ECC_Pawn,
                FCollisionShape::MakeCapsule(Body.Radius,Body.Height),Query,Response))
                return TEXT("ground_blocked");
        }
        Out.Pawn=P;
        Out.Center=Model+FVector(0.f,0.f,Body.Slide-Body.Height);
        Out.Height=Body.Slide;
        Out.Radius=FMath::Min(Body.Slide,Body.Radius);
        return nullptr;
    }
    // Diagnostics only. Test whether removing the timing of a verified
    // rear body would resolve the spread. Only the scratch scene is updated.
    // All shapes remain present. This never authorizes a hit.
    static bool DepthSpread(NCFrameShot::FScope& S,AUTCharacter* Claim,const FWorldData& Data,
        UNetConnection* C,double Now,float RTT,const FLane& Lane,const FVector& To,
        const uint32* Marks,float Limit)
    {
        auto& Scene=S.Six;
        const auto& B=S.Decision->Offer.Batch;
        FLane Along=Lane;
        Along.NX=Lane.NY; Along.NY=-Lane.NX;
        FRange Front;
        float Unused=0.f;
        int32 Chosen=INDEX_NONE;
        const auto* Hist=Data.Bounds.Find(Claim);
        if(!Hist || !BoundsRange(*Hist,Along,Claim,S.Weapon,Now,Unused,BIG_NUMBER,&Front) ||
           Front.Lower<=FMath::Max(0.,FMath::Max(Along.Project(S.Decision->Eye),
                                               Along.Project(S.Decision->ServerEye))))return false;
        for(int32 I=0;I<Scene.Shapes.Num();++I)
            if(Scene.Shapes[I].Pawn.Get()==Claim)Chosen=I;
        if(Chosen==INDEX_NONE || !Marks[Chosen])return false;
        const auto& Target=Scene.Shapes[Chosen];
        const FVector Axis(0.f,0.f,FMath::Max(0.f,Target.Height-Target.Radius));
        FVector A=FMath::ClosestPointOnSegment(Target.Center,Lane.Start,To),D=Target.Center;
        if(Axis.Z>0.f)
            FMath::SegmentDistToSegmentSafe(Lane.Start,To,Target.Center-Axis,Target.Center+Axis,A,D);
        if(A.ContainsNaN() || D.ContainsNaN() || FVector::DistSquared(A,D)>=FMath::Square(Target.Radius) ||
           Along.Project(A)>Front.Upper || Along.Project(A)<Front.Lower)return false;
        auto Valid=[&](AUTCharacter* P,const FBounds& H,int32 I)
        {
            auto* Ch=C->ActorChannels.FindRef(P);
            if(!Ch || Ch->Actor!=P)return false;
            const int32 M=VerifyOffLaneMark(H,B,Ch,Now,RTT);
            return M!=INDEX_NONE && Marks[I]==(1u<<M);
        };
        if(!Valid(Claim,*Hist,Chosen))return false;
        float Min=Target.SampleMs,Max=Min,Clear=BIG_NUMBER;
        int32 Ignored=0;
        for(int32 I=0;I<Scene.Shapes.Num();++I)
        {
            if(!Marks[I] || I==Chosen)continue;
            const auto& Other=Scene.Shapes[I];
            AUTCharacter* P=Other.Pawn.Get();
            if(!P)return false;
            const auto* H=Data.Bounds.Find(P);
            FRange Rear;
            if(H && BoundsRange(*H,Along,P,S.Weapon,Now,Unused,BIG_NUMBER,&Rear) &&
               Rear.Lower>Front.Upper && Along.Project(Other.Center)-Other.Radius>Front.Upper &&
               Valid(P,*H,I))
            {
                ++Ignored;
                Clear=FMath::Min(Clear,float(Rear.Lower-Front.Upper));
                continue;
            }
            Min=FMath::Min(Min,Other.SampleMs);
            Max=FMath::Max(Max,Other.SampleMs);
        }
        if(!Ignored || Max-Min>Limit)return false;
        Scene.MinClearance=FMath::Min(Scene.MinClearance,Clear);
        Scene.SpreadIgnored+=Ignored;
        Scene.SpanMs=Max-Min;
        return true;
    }
    // The second pass is only reachable after a strict B6 rejection. No new
    // sample time or second roll of a completed collision test is permitted.
    static const TCHAR* RetryScene(NCFrameShot::FScope& S,AUTCharacter* Shooter,AUTCharacter* Claim,
        bool Team,AUTGameState* GS,float RTT,double Now,const FWorldData& Data,UNetConnection* C,
        const FVector& From,const FVector& To,float TraceRadius,bool bDepthProbe=false)
    {
        const auto& B=S.Decision->Offer.Batch;
        auto& Scene=S.Six;
        const FLane L(From,To,S.Decision->Eye,S.Decision->ServerEye,TraceRadius);
        if(!L.bValid || !C)return TEXT("lane");
        for(int32 I=0;I<B.Count;++I)
        {
            if(!B.Marks[I].Key)return TEXT("empty_key");
            for(int32 J=0;J<I;++J)
                if(B.Marks[I].Key==B.Marks[J].Key)return TEXT("duplicate_key");
        }
        // A key is a short fingerprint. Never use a spatial exception
        // to disambiguate a key shared by two different recent lifetimes.
        uint32 Timed[MaxBodies]={};
        const FBounds* Owner[MaxBodies]={};
        for(const auto& Pair:Data.Bounds)
        {
            const FBounds& H=Pair.Value;
            for(int32 I=0;I<H.Num && Now-H.Get(I).At<=.250;++I)
            {
                for(int32 M=0;M<B.Count;++M)
                {
                    if(B.Marks[M].Key!=H.Get(I).Key)continue;
                    if(Owner[M] && Owner[M]!=&H)return TEXT("shared_key");
                    Owner[M]=&H;
                }
            }
        }
        bool Seen=false;
        uint32 Used=0;
        float Earliest=BIG_NUMBER,Latest=-BIG_NUMBER;
        for(FConstPawnIterator It=Shooter->GetWorld()->GetPawnIterator();It;++It)
        {
            AUTCharacter* P=Cast<AUTCharacter>(*It);
            if(P==Shooter || !AUTWeaponFix::IsLiveHitscanTarget(P) ||
                (!Team && GS && GS->OnSameTeam(Shooter,P)))continue;
            UActorChannel* Ch=C->ActorChannels.FindRef(P);
            if(!Ch || Ch->Actor!=P)return TEXT("channel");
            const auto* H=Data.Tracks.Find(P);
            const auto* Bounds=Data.Bounds.Find(P);
            float Clearance=0.f;
            const bool Clear=P!=Claim && Bounds && OffLane(*Bounds,L,P,S.Weapon,Now,Clearance);
            uint32 Attempt=Used;
            FShape Shape;
            const TCHAR* Why=H?Resolve(*H,P,C,B,Attempt,RTT,Now,Shape):TEXT("channel");
            if(Why)
            {
                // Only missing interpolation can be excused. A malformed
                // token, failed timing, or possible blocker always fails.
                const bool Geometry=(!H || !FCString::Strcmp(Why,TEXT("history")) ||
                    !FCString::Strcmp(Why,TEXT("teleport")) || !FCString::Strcmp(Why,TEXT("short")) ||
                    !FCString::Strcmp(Why,TEXT("stance")));
                if(!Clear || !Geometry)return Why;
                const int32 M=VerifyOffLaneMark(*Bounds,B,Ch,Now,RTT);
                if(M==INDEX_NONE)return TEXT("offlane_mark");
                if(Used&(1u<<M))return TEXT("reuse");
                Used|=1u<<M;
                Scene.Excluded.Add(P);
                Scene.MinClearance=FMath::Min(Scene.MinClearance,Clearance);
                continue;
            }
            const uint32 Added=Attempt^Used;
            Used=Attempt;
            if(Shape.SampleMs>=0.f)
            {
                const int32 M=Clear?VerifyOffLaneMark(*Bounds,B,Ch,Now,RTT):INDEX_NONE;
                if(M!=INDEX_NONE && Added==(1u<<M))
                {
                    // Still test the resolved shape for contact. Only the
                    // cross-player spread calculation omits this sample.
                    ++Scene.SpreadIgnored;
                    Scene.MinClearance=FMath::Min(Scene.MinClearance,Clearance);
                }
                else
                {
                    Earliest=FMath::Min(Earliest,Shape.SampleMs);
                    Latest=FMath::Max(Latest,Shape.SampleMs);
                    Scene.SpanMs=Latest-Earliest;
                    // The live retry always stops at the first excessive spread.
                    if(!bDepthProbe)
                    {
                        if(Scene.SpanMs>FMath::Max(7.f,float(B.Cadence)*.1f*.75f))return TEXT("spread");
                    }
                    else
                    {
                        if(Scene.Shapes.Num()>=MaxBodies)return TEXT("roster");
                        Timed[Scene.Shapes.Num()]=Added;
                    }
                }
            }
            Scene.Shapes.Add(Shape);
            Seen|=P==Claim;
        }
        if(!Seen || Scene.Shapes.Num()+Scene.Excluded.Num()!=B.Count ||
           Used!=((1u<<B.Count)-1u))return TEXT("roster");
        if(bDepthProbe)
        {
            const float Limit=FMath::Max(7.f,float(B.Cadence)*.1f*.75f);
            if(Scene.SpanMs<=Limit)return TEXT("no_excess");
            return DepthSpread(S,Claim,Data,C,Now,RTT,L,To,Timed,Limit)
                ? TEXT("rear_only") : TEXT("spread");
        }
        Scene.bUse=true;
        return TEXT("applied");
    }
    static const TCHAR* Prepare(NCFrameShot::FScope& S,AUTCharacter* Shooter,AUTCharacter* Claim,
        bool Team,AUTGameState* GS,float RTT,const FVector& From,const FVector& To,float TraceRadius)
    {
        if(!Enabled() || !S.Decision || !S.bView || S.Order.Mode!=5)return TEXT("b5");
        if(!S.bClaim || !Claim || Claim!=S.Claim.Get())return TEXT("unclaimed");
        const auto& O=S.Decision->Offer;
        if(!O.Head.IsZero())return TEXT("head");
        const auto& B=O.Batch;
        if(!B.Count || B.Count>MaxBodies || B.Event!=S.Event || B.Stamp!=O.Stamp ||
           B.Timestamp!=O.ClientTime || B.Mode!=S.Mode)return TEXT("no_batch");
        const double Now=FPlatformTime::Seconds();
        if(!Shooter || !FMath::IsFinite(RTT) || RTT<=0.f || RTT>.230f ||
           Now<B.At || Now-B.At>.020 || B.Cadence<10 || B.Cadence>250)return TEXT("timing");
        // Tie the reported frame cadence to the same marked move B5 admitted.
        // A combined move may span several client frames, never a free epoch.
        const auto& Moves=Shooter->SavedPositions;
        const int32 Pick=Moves.Num()-1-S.Decision->Earlier;
        if(Pick<1 || !Moves.IsValidIndex(Pick) || Moves[Pick].TimeStamp!=O.Stamp)return TEXT("stamp");
        const float StampMs=(Moves[Pick].TimeStamp-Moves[Pick-1].TimeStamp)*1000.f;
        const float StepMs=float(B.Cadence)*.1f;
        S.Six.StampMs=StampMs;
        if(!FMath::IsFinite(StampMs) || StampMs<=0.f || StepMs>21.f ||
            StepMs>StampMs+2.5f || StampMs>StepMs*8.f+2.5f) return TEXT("cadence");
        float Earliest=BIG_NUMBER,Latest=-BIG_NUMBER;
        const auto* Peer=NCFrameShot::PeerFor(S.Weapon,Shooter);
        const auto* Data=Worlds.Find(Shooter->GetWorld());
        if(!Peer || !Peer->bSix || !Data)return TEXT("peer");
        auto* C=Peer->Connection.Get();
        auto Reject=[&](const TCHAR* Why)->const TCHAR*
        {
            if(Relevance.GetValueOnGameThread()!=1 || !C)return Why;
            auto& Scene=S.Six;
            Scene.Prior=Why;
            Scene.bRetried=true;
            Scene.Shapes.Reset();
            Scene.SpanMs=0.f;
            Scene.Retry=RetryScene(S,Shooter,Claim,Team,GS,RTT,Now,*Data,C,From,To,TraceRadius);
            if(!Scene.bUse && NCFrameShot::Debug() && !FCString::Strcmp(Scene.Retry,TEXT("spread")))
            {
                // Run the complete roster in isolation at the same timestamp.
                // Never transfer a shape, timing value or result to the live shot.
                NCFrameShot::FScope Probe;
                Probe.Decision=S.Decision;
                Probe.Weapon=S.Weapon;
                const TCHAR* Result=RetryScene(Probe,Shooter,Claim,Team,GS,RTT,Now,*Data,C,From,To,TraceRadius,true);
                UE_LOG(LogUTWeaponFix,Log,TEXT("[NCB7] DEPTH event=%d wouldPass=%d reason=%s rejectedMs=%.3f probeMs=%.3f"),
                    S.Event,int(!FCString::Strcmp(Result,TEXT("rear_only"))),Result,Scene.SpanMs,Probe.Six.SpanMs);
            }
            return Scene.bUse?Scene.Retry:Why;
        };
        uint32 Used=0;
        bool Seen=false;
        for(FConstPawnIterator It=Shooter->GetWorld()->GetPawnIterator();It;++It)
        {
            AUTCharacter* P=Cast<AUTCharacter>(*It);
            if(P==Shooter || !AUTWeaponFix::IsLiveHitscanTarget(P) ||
                (!Team && GS && GS->OnSameTeam(Shooter,P)))continue;
            const auto* H=Data->Tracks.Find(P);
            if(!C || !C->ActorChannels.FindRef(P))return TEXT("channel");
            if(!H)return Reject(TEXT("channel"));
            FShape Shape;
            if(const TCHAR* Reason=Resolve(*H,P,C,B,Used,RTT,Now,Shape))
            {
                if(!FCString::Strcmp(Reason,TEXT("history")) || !FCString::Strcmp(Reason,TEXT("teleport")) ||
                   !FCString::Strcmp(Reason,TEXT("short")) || !FCString::Strcmp(Reason,TEXT("stance")))
                    return Reject(Reason);
                return Reason;
            }
            if(Shape.SampleMs>=0.f)
            {
                Earliest=FMath::Min(Earliest,Shape.SampleMs);
                Latest=FMath::Max(Latest,Shape.SampleMs);
                S.Six.SpanMs=Latest-Earliest;
                if(S.Six.SpanMs>FMath::Max(7.f,StepMs*.75f)) return Reject(TEXT("spread"));
            }
            S.Six.Shapes.Add(Shape);
            Seen|=P==Claim;
        }
        if(!Seen || S.Six.Shapes.Num()!=B.Count)return TEXT("roster");
        S.Six.bUse=true;
        return TEXT("applied");
    }
}
void NCB6Start()
{
    if(!NCB6::Cleanup.IsValid())NCB6::Cleanup=FWorldDelegates::OnWorldCleanup.AddStatic(&NCB6::Forget);
}
void NCB6Stop()
{
    if(NCB6::Cleanup.IsValid()) { FWorldDelegates::OnWorldCleanup.Remove(NCB6::Cleanup); NCB6::Cleanup.Reset(); }
    for(auto& Pair:NCB6::Worlds) if(UWorld* W=Pair.Key.Get())
    {
        W->RemoveOnActorSpawnedHandler(Pair.Value.Spawn);
        W->OnPostTickFlush().Remove(Pair.Value.Flush);
    }
    NCB6::Worlds.Empty();
#if !UE_SERVER
    NCB6::Receipts.Empty();
#endif
}
