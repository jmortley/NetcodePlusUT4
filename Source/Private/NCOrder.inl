// Frame validation, scoped to a negotiated authoritative shot. No simulation
// transforms, movement timestamps, telemetry results or packet fields change.
namespace NCFrameShot
{
    // Only the historical ordering check may use this. A teleporter writes
    // paired source and arrival records, never an interpolated warp segment.
    // A valid bracket before a later teleport remains usable at its own epoch.
    static bool OrderBracket(AUTCharacter* Pawn, float Age)
    {
        if (!Pawn || !Pawn->GetWorld() || Age <= 0.f || Age > .25f || !FMath::IsFinite(Age)) return false;
        int32 Older=INDEX_NONE, Newer=INDEX_NONE;
        const bool bContinuous=HasContinuousRenderHistory(Pawn, Age, Age, Older, Newer);
        const auto& H=Pawn->SavedPositions;
        if (!H.IsValidIndex(Older) || !H.IsValidIndex(Newer)) return false;
        if (bContinuous) return true;
        const float At=Pawn->GetWorld()->GetTimeSeconds()-Age;
        auto Pair = [&](int32 I)
        {
            return I>0 && H[I].bTeleported && !H[I-1].bTeleported &&
                H[I].Time==H[I-1].Time && H[I].TimeStamp==H[I-1].TimeStamp &&
                !H[I].Position.Equals(H[I-1].Position,KINDA_SMALL_NUMBER);
        };
        if (H[Newer].Time == At)
        {
            for (int32 I=Newer; I<H.Num() && H[I].Time==At; ++I)
                if (Pair(I)) return true;
        }
        return Pair(Older) && !H[Newer].bTeleported &&
            H[Older].Time<At && At<=H[Newer].Time;
    }

    struct FOrderBody
    {
        AUTCharacter* Pawn;
        FVector Center;
        float Radius, Height;
    };
    static bool ReadSix(const FScope& S,AUTCharacter* P,FOrderBody& B)
    {
        const auto* Body=S.Six.Find(P);
        if(!Body)return false;
        B.Pawn=P; B.Center=Body->Center; B.Radius=Body->Radius; B.Height=Body->Height;
        return true;
    }
    static bool ReadBody(AUTCharacter* P, float Age, FOrderBody& B, bool* bSlide=nullptr)
    {
        const auto* T=Cast<ATeamArenaCharacter>(P);
        float H=0.f, SlideAge=0.f;
        bool bSliding=false;
        if (!T || !OrderBracket(P,Age) ||
            !T->GetRewindCapsulePosture(Age,H,bSliding,SlideAge) ||
            !FMath::IsFinite(H) || H<=0.f) return false;
        const float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
        if (!FMath::IsFinite(R) || R<=0.f) return false;
        B.Pawn=P;
        B.Center=P->GetRewindLocation(Age);
        B.Height=bSliding ? P->SlideTargetHeight : H;
        if (!FMath::IsFinite(B.Height) || B.Height<=0.f) return false;
        B.Center.Z+=B.Height-H;
        B.Radius=FMath::Min(B.Height,R);
        if (bSlide) *bSlide=bSliding;
        return !B.Center.ContainsNaN();
    }

    // B4 only. Original failure types count before any endpoint repair.
    // A false result with bMoving set carries a diagnostic sample ONLY.
    static bool ReadBody4(AUTCharacter* P,float Age,FOrderBody& B,bool& bStill,bool& bMoving,
                          FOrder* Log=nullptr,bool bTarget=false)
    {
        bStill=bMoving=false;
        if (P && P->GetCapsuleComponent() && ReadBody(P,Age,B)) return true;
        if (Log) { if (bTarget) ++Log->MissingTarget; else ++Log->MissingOther; }
        const auto* T=Cast<ATeamArenaCharacter>(P);
        if (!T || !P->GetWorld() || !P->GetCapsuleComponent() || !P->UTCharacterMovement ||
            !FMath::IsFinite(Age) || Age<=0.f || Age>.25f)
        {
            if (Log) ++Log->Discontinuous;
            return false;
        }
        const float Now=P->GetWorld()->GetTimeSeconds(), At=Now-Age;
        const auto& H=P->SavedPositions;
        const auto& Q=T->OrderPostures();
        if (H.Num()<2 || !(H[0].Time<At))
        {
            if (Log) ++Log->MissingOlder;
            return false;
        }
        const auto& L=H.Last();
        if (!(L.Time<At))
        {
            if (Log) { if (OrderBracket(P,Age)) ++Log->BadPosture; else ++Log->Discontinuous; }
            return false;
        }
        if (Log) ++Log->MissingNewer;
        const float Gap=Now-L.Time;
        if (!FMath::IsFinite(Gap) || Gap<=0.f || Gap>.050f || L.bTeleported ||
            P->UTCharacterMovement->bJustTeleported || MovementBaseUtility::UseRelativeLocation(P->GetMovementBase()) ||
            Q.Num()<1 || Q.Last().Time!=L.Time || Q.Last().bTeleported) return false;
        const float Half=P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        const float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
        if (!FMath::IsFinite(Half) || !FMath::IsFinite(R) || R<=0.f || Half<R ||
            Q.Last().HalfHeight!=Half || Q.Last().bFloorSliding || P->UTCharacterMovement->bIsFloorSliding)
            return false;
        const FVector Here=P->GetActorLocation(), V=P->GetVelocity();
        if (Here.ContainsNaN() || L.Position.ContainsNaN() || V.ContainsNaN() || L.Velocity.ContainsNaN()) return false;
        B.Pawn=P;
        B.Height=Half;
        B.Radius=R;
        B.Center=Here;
        if (Here==L.Position && V.IsZero() && L.Velocity.IsZero())
        {
            bStill=true;
            if (Log) { ++Log->Still; if (bTarget) ++Log->StillTarget; }
            return true;
        }
        // Do not extrapolate. A stationary last position with nonzero velocity
        // is not evidence of a stationary pawn. Never feed this into damage.
        B.Center=FMath::Lerp(L.Position,Here,FMath::Clamp((At-L.Time)/Gap,0.f,1.f));
        bMoving=!B.Center.ContainsNaN();
        if (bMoving && Log) ++Log->MovingShadow;
        return false;
    }

    // ElimPlus places unpossessed UTCharacter targets at player starts during
    // warmup. They have a fixed-size capsule and no TeamArena posture stream.
    // Keep them in the same depth/cover tests as the players they can obscure.
    static bool ReadWarmupDummy(AUTCharacter* P,float Age,FOrderBody& B)
    {
        if (!P || P->PlayerState || P->GetController() || !P->GetWorld() ||
            !FMath::IsFinite(Age) || Age<=0.f || Age>.25f) return false;
        static const FName DummyClass(TEXT("ElimWarmUpDummy_C"));
        static const FName DummyPackage(TEXT("/Game/Blueprints/UT+/UT+/UTPlusNew/ElimWarmUpDummy"));
        if (P->GetClass()->GetFName()!=DummyClass ||
            P->GetClass()->GetOutermost()->GetFName()!=DummyPackage) return false;
        const auto* GS=P->GetWorld()->GetGameState<AUTGameState>();
        const auto* Cap=P->GetCapsuleComponent();
        if (!GS || GS->GetMatchState()!=MatchState::WaitingToStart ||
            !Cap || !P->UTCharacterMovement || P->IsRagdoll() || P->bIsCrouched ||
            P->UTCharacterMovement->bIsFloorSliding ||
            MovementBaseUtility::UseRelativeLocation(P->GetMovementBase())) return false;
        const float R=Cap->GetScaledCapsuleRadius(), H=Cap->GetScaledCapsuleHalfHeight();
        if (!FMath::IsFinite(R) || !FMath::IsFinite(H) || R<=0.f || H<R) return false;
        // Match UT's native primary trace. Use movement history for knockback.
        // Without a continuous bracket, accept only an unchanged live pose.
        const FVector Here=P->GetActorLocation();
        const FVector Center=P->GetRewindLocation(Age);
        if (Here.ContainsNaN() || Center.ContainsNaN()) return false;
        if (!OrderBracket(P,Age) && !Center.Equals(Here,.1f)) return false;
        B.Pawn=P;
        B.Center=Center;
        B.Radius=R;
        B.Height=H;
        return true;
    }

    // B5. Between batches the authoritative transform can remain unchanged
    // despite nonzero velocity. Never integrate that velocity for damage.
    static bool ReadBody5(AUTCharacter* P,float Age,FOrderBody& B,bool& bStill,bool& bMoving,
                          FOrder* Log=nullptr,bool bTarget=false,bool* bSlide=nullptr)
    {
        bStill=bMoving=false;
        if (bSlide) *bSlide=false;
        if (P && P->GetCapsuleComponent() && ReadBody(P,Age,B,bSlide)) return true;
        if (P && !P->PlayerState && ReadWarmupDummy(P,Age,B)) return true;
        if (Log) { if (bTarget) ++Log->MissingTarget; else ++Log->MissingOther; }
        const auto* T=Cast<ATeamArenaCharacter>(P);
        if (!T || !P->GetWorld() || !P->GetCapsuleComponent() || !P->UTCharacterMovement ||
            !FMath::IsFinite(Age) || Age<=0.f || Age>.25f)
        {
            if (Log) ++Log->Discontinuous;
            return false;
        }
        const float Now=P->GetWorld()->GetTimeSeconds(), At=Now-Age;
        const auto& H=P->SavedPositions;
        const auto& Q=T->OrderPostures();
        if (H.Num()<2 || !(H[0].Time<At))
        {
            if (Log) ++Log->MissingOlder;
            return false;
        }
        const auto& L=H.Last();
        if (!(L.Time<At))
        {
            if (Log) { if (OrderBracket(P,Age)) ++Log->BadPosture; else ++Log->Discontinuous; }
            return false;
        }
        if (Log) ++Log->MissingNewer;
        auto Reject=[&](){ if (Log) ++Log->GapRejected; return false; };
        const float Gap=Now-L.Time;
        auto* Move=P->UTCharacterMovement;
        if (!FMath::IsFinite(Gap) || Gap<=0.f || L.bTeleported ||
            Move->bJustTeleported ||
            Q.Num()<1 || Q.Last().Time!=L.Time || Q.Last().bTeleported) return Reject();
        const float Half=P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        const float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
        const bool Sliding=Q.Last().bFloorSliding;
        if (!FMath::IsFinite(Half) || !FMath::IsFinite(R) || R<=0.f || Half<R ||
            Q.Last().HalfHeight!=Half || Sliding!=bool(Move->bIsFloorSliding)) return Reject();
        // A stalled runner may still report speed. Use the measured transform
        // between packets, never a velocity projection or a client location.
        const bool bBased=MovementBaseUtility::UseRelativeLocation(P->GetMovementBase());
        if ((Gap>.050f || bBased) && !Sliding && ServerGap(P,Age,B.Center))
        {
            B.Pawn=P;
            B.Height=Half;
            B.Radius=R;
            bStill=true;
            if (Log)
            {
                ++Log->Still;
                if (bTarget) ++Log->StillTarget;
                if (!L.Velocity.IsZero()) ++Log->SameMoving;
            }
            return true;
        }
        if (bBased) return Reject();
        // A slow or paused client may leave a hole AFTER the newest move.
        // Hold an established, motionless pawn on static ground. Use the
        // same proof for targets and blockers, so an idle bystander still
        // blocks on the ray and cannot veto a headshot across the map.
        if (Gap>.050f)
        {
            if (Sliding || !Move->IsMovingOnGround() || Q.Num()<2) return Reject();
            if (!L.Velocity.IsZero()) return Reject();
            // Batched moves can share a server tick. Require two distinct
            // ticks and verify every intervening sample, including posture.
            for (int32 Back=2; ; ++Back)
            {
                if (Back>H.Num() || Back>Q.Num()) return Reject();
                const auto& Prev=H[H.Num()-Back];
                const auto& Pose=Q[Q.Num()-Back];
                if (!FMath::IsFinite(Prev.Time) || Prev.Time>L.Time ||
                    Prev.bTeleported || Pose.Time!=Prev.Time || Pose.bTeleported ||
                    Pose.bFloorSliding || Pose.HalfHeight!=Half ||
                    !Prev.Velocity.IsZero() || !(Prev.Position==L.Position)) return Reject();
                if (Prev.Time<L.Time) break;
            }
        }
        if (Sliding)
        {
            // Same uninterrupted slide on both clocks. The movement clock can
            // stay fixed between batches, but must not restart or jump ahead.
            const float Start=Q.Last().SlideStartTime;
            const float Elapsed=Move->GetCurrentMovementTime()-Move->FloorSlideTapTime;
            if (!FMath::IsFinite(Start) || Start>L.Time || !FMath::IsFinite(Elapsed) ||
                Elapsed<L.Time-Start-.001f || Elapsed>Now-Start+.001f ||
                !FMath::IsFinite(P->SlideTargetHeight) || P->SlideTargetHeight<=0.f)
                return Reject();
        }
        const FVector Here=P->GetActorLocation(), V=P->GetVelocity();
        if (Here.ContainsNaN() || L.Position.ContainsNaN() || V.ContainsNaN() || L.Velocity.ContainsNaN())
            return Reject();
        B.Pawn=P;
        B.Height=Sliding ? P->SlideTargetHeight : Half;
        B.Radius=FMath::Min(B.Height,R);
        B.Center=Here;
        B.Center.Z+=B.Height-Half;
        if (B.Center.ContainsNaN()) return Reject();
        if (!(Here==L.Position))
        {
            // The endpoints disagree. Estimate for reporting only.
            B.Center=FMath::Lerp(L.Position,Here,FMath::Clamp((At-L.Time)/Gap,0.f,1.f));
            B.Center.Z+=B.Height-Half;
            bMoving=!B.Center.ContainsNaN();
            if (Log) { ++Log->GapChanged; if (bMoving) ++Log->MovingShadow; }
            return false;
        }
        if (V.IsZero()!=L.Velocity.IsZero() || FVector::DotProduct(V,L.Velocity)<0.f) return Reject();
        if (bSlide) *bSlide=Sliding;
        bStill=true;
        if (Log)
        {
            ++Log->Still;
            if (bTarget) ++Log->StillTarget;
            if (!V.IsZero()) ++Log->SameMoving;
            if (Sliding) ++Log->SameSlide;
        }
        return true;
    }

    // ATeamArenaCharacter uses the current half-height minus HeadCapsuleDrop.
    // Replace the current half-height with the one at this shot's epoch.
    static FVector HeadCenter4(AUTCharacter* P,float Age,const FOrderBody& B)
    {
        FVector Head=P->GetHeadLocation(Age)+(B.Center-P->GetRewindLocation(Age));
        Head.Z+=B.Height-P->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
        return Head;
    }

    // Height-independent exclusion only with a real position bracket. An
    // unknown mover, history gap, or warp never gets an off-lane exemption.
    static bool ClearUnknown4(AUTCharacter* P,float Age,const FVector& A,const FVector& B,const FVector& Entry)
    {
        if (!Cast<ATeamArenaCharacter>(P) || !P->GetCapsuleComponent() || !OrderBracket(P,Age)) return false;
        FVector C=P->GetRewindLocation(Age), End=Entry;
        const float R=P->GetCapsuleComponent()->GetScaledCapsuleRadius();
        if (C.ContainsNaN() || !FMath::IsFinite(R) || R<=0.f) return false;
        C.Z=End.Z=0.f;
        auto ClearXY=[&](FVector Start)
        {
            Start.Z=0.f;
            return FVector::Dist(C,FMath::ClosestPointOnSegment(C,Start,End))>R+.1f;
        };
        return ClearXY(A) && ClearXY(B);
    }

    // Same segment/vertical capsule predicate as the Single observer. No
    // hit padding, slide grace, or muzzle-only path for intervening players.
    static bool Occludes(const FVector& From, const FVector& To, const FOrderBody& Body)
    {
        const double X=double(From.X)-Body.Center.X, Y=double(From.Y)-Body.Center.Y, Z=double(From.Z)-Body.Center.Z;
        const double U=double(To.X)-From.X, V=double(To.Y)-From.Y, W=double(To.Z)-From.Z;
        const double XY=U*U+V*V, D=XY+W*W;
        const double Axis=double(Body.Height)-Body.Radius;
        const double End=D>0. ? 1.+.001/FMath::Sqrt(float(D)) : 1.;
        auto Inside = [&](double T)
        {
            T=FMath::Clamp(T,0.,End);
            const double A=X+T*U, B=Y+T*V, C=Z+T*W;
            const double Gap=C-FMath::Clamp(C,-Axis,Axis);
            return A*A+B*B+Gap*Gap<=double(Body.Radius)*Body.Radius;
        };
        if (Inside(0.) || Inside(End)) return true;
        if (D<=0.) return false;
        const double Proj=-(U*X+V*Y);
        return (XY>0. && Inside(Proj/XY)) ||
            Inside((Proj-W*(Z-Axis))/D) || Inside((Proj-W*(Z+Axis))/D);
    }

    // The original hit route still has to exist. This gate never creates
    // damage, retargets the ray or searches for a more favourable age.
    static bool AllowOrdered(FScope& S, AUTCharacter* Shooter, AUTCharacter* Target,
                             const FVector& OriginalPoint, bool bHead, float HeadRadius)
    {
        FOrder& O=S.Order;
        O.Path=bHead ? TEXT("head") : TEXT("body");
        O.Target=Target;
        if (!Shooter || !Shooter->GetWorld() || !Target || !S.Decision ||
            S.Decision->ServerEye.ContainsNaN() || S.Decision->Eye.ContainsNaN() ||
            OriginalPoint.ContainsNaN())
        {
            O.Reason=TEXT("invalid");
            return false;
        }
        const FVector Eyes[2]={S.Decision->ServerEye,S.Decision->Eye};
        auto Legacy = [&]()
        {
            return ClearRay(Shooter,Target,Eyes[0],OriginalPoint) &&
                ClearRay(Shooter,Target,Eyes[1],OriginalPoint);
        };
        if (O.Mode!=2 && O.Mode!=3 && O.Mode!=4 && O.Mode!=5) return Legacy();

        UWorld* World=Shooter->GetWorld();
        FCollisionQueryParams Free(FName(TEXT("NCFrameCover")),true,Shooter);
        Free.AddIgnoredActor(Target);
        for (FConstPawnIterator It=World->GetPawnIterator(); It; ++It)
        {
            APawn* Other=It->Get();
            if (Other && Other!=Shooter && Other!=Target) Free.AddIgnoredActor(Other);
        }
        auto Solid = [&](const FVector& To)
        {
            int32 Mask=0;
            if (To.ContainsNaN()) return 15;
            for(int32 I=0;I<4;++I)
                if (World->LineTraceTestByChannel(Eyes[I/2],To,(I&1)?ECC_Visibility:COLLISION_TRACE_WEAPON,Free))
                    Mask|=1<<I;
            return Mask;
        };
        O.Mask=Solid(OriginalPoint);
        if (O.Mask)
        {
            O.Reason=TEXT("solid");
            return false;
        }
        if (O.Mode==2)
        {
            O.Reason=TEXT("world");
            return true;
        }
        if (S.bClaim && S.Claim.Get()!=Target)
        {
            O.Reason=TEXT("mismatch");
            return false;
        }
        auto Hold = [&]()
        {
            const bool bAllowed=Legacy();
            O.Reason=bAllowed?TEXT("hold_clear"):TEXT("hold_block");
            return bAllowed;
        };
        if (!O.bClock)
        {
            O.Missing++;
            return Hold();
        }

        FOrderBody Chosen;
        bool bStill=false, bMoving=false;
        const bool bSix=S.Six.bUse && !bHead;
        if(bSix && S.bIncomplete) { O.Reason=TEXT("roster"); return false; }
        const bool bTargetValid=bSix ? ReadSix(S,Target,Chosen) : O.Mode==5 ? ReadBody5(Target,O.Age,Chosen,bStill,bMoving,&O,true) :
            O.Mode==4 ? ReadBody4(Target,O.Age,Chosen,bStill,bMoving,&O,true) :
            ReadBody(Target,O.Age,Chosen);
        FVector Entry=OriginalPoint;
        if (!bTargetValid) ++O.Missing;
        else
        {
            FVector Center=Chosen.Center;
            float R=Chosen.Radius, Half=Chosen.Height;
            if (bHead)
            {
                // The secondary search already passed its standard checks.
                // Require a head sphere at the same epoch as the blockers.
                if (!FMath::IsFinite(HeadRadius) || HeadRadius<=0.f)
                {
                    O.Reason=TEXT("invalid_head");
                    return false;
                }
                if (O.Mode==4 || O.Mode==5) Center=HeadCenter4(Target,O.Age,Chosen);
                else
                {
                    Center=Target->GetHeadLocation(O.Age);
                    Center.Z+=Chosen.Center.Z-Target->GetRewindLocation(O.Age).Z+
                        Chosen.Height-Target->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
                }
                R=Half=HeadRadius;
            }
            FVector OnRay=FMath::ClosestPointOnSegment(Center,O.From,O.To);
            FVector OnAxis=Center;
            if (Half>R)
            {
                const FVector Axis(0.f,0.f,Half-R);
                FMath::SegmentDistToSegmentSafe(O.From,O.To,Center-Axis,Center+Axis,OnRay,OnAxis);
            }
            const float Dist=FVector::Dist(OnRay,OnAxis);
            O.Miss=Dist-(R+(bHead?0.f:O.TraceRadius));
            const float Pad=(!bHead && S.bClaim) ?
                (bSix ? S.Six.Pad : FMath::Clamp(CVarHitscanSearchPadding.GetValueOnGameThread(),0.f,30.f)):0.f;
            if (!FMath::IsFinite(O.Miss) || O.Miss>=Pad)
            {
                O.Reason=TEXT("miss");
                return false;
            }
            Entry=OnRay+(O.From-O.To).GetSafeNormal()*FMath::Sqrt(FMath::Max(0.f,R*R-Dist*Dist));
            O.Mask=Solid(Entry);
            if (O.Miss>0.f)
            {
                const FVector Surface=OnAxis+R*(OnRay-OnAxis).GetSafeNormal();
                if (World->LineTraceTestByChannel(O.From,Surface,COLLISION_TRACE_WEAPONNOCHARACTER,Free))
                    O.Mask|=16;
            }
            if (O.Mask)
            {
                O.Reason=TEXT("solid_full");
                return false;
            }
        }

        AUTGameState* GS=World->GetGameState<AUTGameState>();
        for (FConstPawnIterator It=World->GetPawnIterator(); It; ++It)
        {
            AUTCharacter* P=Cast<AUTCharacter>(*It);
            if (P==Shooter || P==Target || !AUTWeaponFix::IsLiveHitscanTarget(P)) continue;
            if (!O.bTeam && GS && GS->OnSameTeam(Shooter,P)) continue;
            if (bSix && S.Six.Excludes(P)) continue;
            FOrderBody B;
            if (!(bSix ? ReadSix(S,P,B) : O.Mode==5 ? ReadBody5(P,O.Age,B,bStill,bMoving,&O) :
                  O.Mode==4 ? ReadBody4(P,O.Age,B,bStill,bMoving,&O) : ReadBody(P,O.Age,B)))
            {
                if (bSix) { O.Reason=TEXT("roster"); return false; }
                if (O.Mode==4 || O.Mode==5)
                {
                    if (bMoving && (Occludes(Eyes[0],Entry,B) || Occludes(Eyes[1],Entry,B))) ++O.MovingBlocked;
                    if (bTargetValid && (ClearUnknown4(P,O.Age,Eyes[0],Eyes[1],Entry) ||
                        (O.Mode==5 && RemoteBlockerClear(S.Weapon,P,O.Age,O.From,Entry,Eyes[0],Eyes[1],O.TraceRadius))))
                    {
                        ++O.Culled;
                        continue;
                    }
                }
                ++O.Missing;
                continue;
            }
            ++O.Checked;
            if (Occludes(Eyes[0],Entry,B) || Occludes(Eyes[1],Entry,B))
            {
                O.Reason=TEXT("player");
                O.Blocker=P;
                return false;
            }
        }
        // Missing target evidence alone must never re-time known blockers or
        // make a shot valid. Retain the cover fallback for unknown blockers.
        if (O.Mode==5 && !bTargetValid)
        {
            O.Reason=TEXT("target_history");
            return false;
        }
        if (O.Missing) return Hold();
        O.Reason=TEXT("pass");
        return true;
    }
}

bool NCFrameAllowHead(AUTWeaponFix* W, AUTCharacter* Target, const FVector& Head, float Radius)
{
    auto* S=NCFrameShot::Trace;
    if (!S || S->Weapon!=W || !S->Decision) return true;
    if ((S->bView || S->Order.Mode==4 || S->Order.Mode==5) && (!S->bLogged || S->bBlocked ||
        !NCFrameShot::AllowOrdered(*S,W->GetUTOwner(),Target,Head,true,Radius)))
    {
        S->bBlocked=true;
        return false;
    }
    S->Result=Target;
    return true;
}

