static TAutoConsoleVariable<int32> NCFrameShock(TEXT("ncp.FrameShock"),1,
    TEXT("Negotiated click-frame aim for ordinary NCP Shock primary. Cores and buffered clicks retain original handling."),ECVF_Default);
static bool NCRegularShock(const AUTWeaponFix* Weapon)
{
    const AUTPlusShockRifle* Shock = Cast<AUTPlusShockRifle>(Weapon);
    return Shock && Shock->ProjClass.IsValidIndex(1) && !Shock->ProjClass[0] && Shock->ProjClass[1] &&
        Shock->ProjClass[1]->IsChildOf(AUTProj_ShockBall::StaticClass()) && !Shock->HasSharedInstagibFireModes();
}

// A nearby real or predicted core takes priority over the frame offer. Check
// both rays on both peers before changing either the aim or the hit claim.
static bool NCCoreLane(AUTWeaponFix* Weapon, const FVector& A, const FVector& AD,
    const FVector& B, const FVector& BD)
{
    if (!NCRegularShock(Weapon)) return false;
    if (!Weapon->InstantHitInfo.IsValidIndex(0)) return true;
    const float Range = Weapon->InstantHitInfo[0].TraceRange;
    const FVector AE = A + AD * Range, BE = B + BD * Range;
    for (TActorIterator<AUTProj_ShockBall> It(Weapon->GetWorld()); It; ++It)
    {
        // Exploded, torn-off cores may linger for two seconds for effects.
        if (It->bExploded) continue;
        const FVector P = It->GetActorLocation();
        if (FMath::PointDistToSegmentSquared(P,A,AE) <= 160.f*160.f ||
            FMath::PointDistToSegmentSquared(P,B,BE) <= 160.f*160.f)
            return true;
    }
    return false;
}

static bool IsDrawnViewRifle(AUTWeaponFix* Weapon, uint8 Mode)
{
    const AUTPlusShockRifle* Shock = Cast<AUTPlusShockRifle>(Weapon);
    return (Mode == 0 && (Weapon->IsA<AUTPlusSniper>() ||
        (NCFrameShock.GetValueOnGameThread()==1 && NCRegularShock(Weapon)))) ||
        (Mode < 2 && Shock && Shock->HasSharedInstagibFireModes());
}

static bool ClearFrameSegment(AUTCharacter* Pawn, const FVector& A, const FVector& B)
{
    if (A.Equals(B, KINDA_SMALL_NUMBER)) return true;
    FCollisionQueryParams Params(FName(TEXT("NCFrameOrigin")), true, Pawn);
    UWorld* World = Pawn->GetWorld();
    return !World->LineTraceTestByChannel(A, B, COLLISION_TRACE_WEAPON, Params)
        && !World->LineTraceTestByChannel(A, B, ECC_Visibility, Params);
}

namespace NCFrameHistory {
struct Reference {
 FVector ServerEye=FVector::ZeroVector, ClientEye=FVector::ZeroVector;
 FRotator Aim=FRotator::ZeroRotator;
 int32 Earlier=0;
};
static const Reference* Active=nullptr;
static bool Clear(AUTCharacter* p,FVector own,FVector proposed,const FVector& offset){
 const FVector current=p->GetPawnViewLocation();
 if(own.ContainsNaN()||proposed.ContainsNaN()||offset.ContainsNaN()||current.ContainsNaN())return false;
 return ClearFrameSegment(p,own,proposed)&&ClearFrameSegment(p,current,own)
     && ClearFrameSegment(p,current,proposed)&&ClearFrameSegment(p,proposed,proposed+offset)
     && ClearFrameSegment(p,own,own+offset)&&ClearFrameSegment(p,current,current+offset)
     && ClearFrameSegment(p,own+offset,proposed+offset)&&ClearFrameSegment(p,current+offset,proposed+offset)
     && ClearFrameSegment(p,current,proposed+offset)&&ClearFrameSegment(p,own,proposed+offset);
}
static const TCHAR* Read(AUTCharacter* p,AUTWeaponFix* w,float stamp,Reference& ref,FVector sample,FRotator aim,float muzzle,bool server,int32 eventId=INDEX_NONE){
 if(!p||!p->UTCharacterMovement||p->GetWeapon()!=w||p->SavedPositions.Num()<2||p->IsDead()||
    !FMath::IsFinite(stamp)||stamp<0.f||sample.ContainsNaN()||aim.ContainsNaN()||!FMath::IsFinite(muzzle)||
    !NCFrameShot::Enabled())return TEXT("identity");
 if(p->bIsCrouched||p->UTCharacterMovement->bJustTeleported||p->UTCharacterMovement->bIsFloorSliding||
    MovementBaseUtility::UseRelativeLocation(p->GetMovementBase()))return TEXT("stance");
 const auto& history=p->SavedPositions;
 const int32 latest=history.Num()-1;
 int32 selected=latest;
 const bool bFive=server && NCFrameShot::OrderPolicy.GetValueOnGameThread()==5;
 // Only the exact original marker may be recovered. Resolve additionally
 // checks connection, weapon, ownership, timestamp epoch and single use.
 // Reject stale/discontinuous moves, even across a batch with equal world times.
 if (bFive && history[latest].TimeStamp!=stamp)
 {
   const float now=p->GetWorld()->TimeSeconds;
   const ATeamArenaCharacter* owner=Cast<ATeamArenaCharacter>(p);
   if (owner && FMath::IsFinite(now) && history[latest].Position.Equals(p->GetActorLocation(),1.f))
   {
     const auto& posture=owner->OrderPostures();
     const float height=p->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
     for(int32 i=latest;i>=1 && latest-i<=16;--i)
     {
       const auto& m=history[i];
       if (!FMath::IsFinite(m.TimeStamp) || !FMath::IsFinite(m.Time) ||
           m.TimeStamp<stamp || m.Time>now || now-m.Time>.020f || m.bTeleported ||
           m.Position.ContainsNaN() || m.Rotation.ContainsNaN()) break;
       if (i<latest && (history[i+1].Time<m.Time || history[i+1].TimeStamp<=m.TimeStamp ||
                        history[i+1].TimeStamp-m.TimeStamp>.021f ||
                        FVector::DistSquared(m.Position,history[i+1].Position)>FMath::Square(64.f))) break;
       if (m.TimeStamp!=stamp) { if(m.bShotSpawned) break; continue; }
       if(!m.bShotSpawned || i==latest || posture.Num()==0 || history[i-1].bTeleported ||
          history[i-1].Time>m.Time || !FMath::IsFinite(height) || height<=0.f ||
          history[i-1].Position.ContainsNaN()) break;
       // Bound the entire recovered interval even if the server consumed
       // several moves at one world time. Align the two histories from the end.
       if (history[latest].TimeStamp-m.TimeStamp>.050f ||
           FVector::DistSquared(history[latest].Position,m.Position)>FMath::Square(64.f) ||
           FVector::DistSquared(history[latest].Position,history[i-1].Position)>FMath::Square(64.f)) break;
       bool bContinuous=true;
       for(int32 k=latest;k>=i-1;--k)
       {
          const int32 pose=posture.Num()-1-(latest-k);
          if(!posture.IsValidIndex(pose)) { bContinuous=false; break; }
          const auto& q=posture[pose];
          if(!FMath::IsFinite(q.Time) || q.Time!=history[k].Time || q.HalfHeight!=height ||
             q.bFloorSliding || q.bTeleported ||
             FVector::DistSquared(history[latest].Position,history[k].Position)>FMath::Square(64.f))
          { bContinuous=false; break; }
       }
       if(bContinuous)
       {
           selected=i;
           ref.Earlier=latest-i;
       }
       break;
     }
   }
 }
 const auto& a=history[selected];const auto& b=history[selected-1];
 const float age=p->GetWorld()->TimeSeconds-a.Time,dt=a.TimeStamp-b.TimeStamp;
 if(stamp!=a.TimeStamp||(server&&!a.bShotSpawned)||a.bTeleported||b.bTeleported||
   a.Position.ContainsNaN()||b.Position.ContainsNaN()||b.Rotation.ContainsNaN()||!history[latest].Position.Equals(p->GetActorLocation(),1.f)||
   !FMath::IsFinite(age)||age<0||age>.020f||!FMath::IsFinite(b.Time)||b.Time>a.Time||a.Time-b.Time>.050f||!FMath::IsFinite(dt)||dt<=0||dt>.021f){
   if(server && NCFrameShot::Debug() && (bFive || NCFrameShot::OrderPolicy.GetValueOnGameThread()==4)){
     const TCHAR* Why = stamp!=a.TimeStamp ? TEXT("stamp") : !a.bShotSpawned ? TEXT("marker") :
         (a.bTeleported||b.bTeleported) ? TEXT("warp") :
         (a.Position.ContainsNaN()||b.Position.ContainsNaN()||b.Rotation.ContainsNaN()) ? TEXT("nan") :
         !a.Position.Equals(p->GetActorLocation(),1.f) ? TEXT("location") :
         (!FMath::IsFinite(age)||age<0||age>.020f) ? TEXT("age") :
         (!FMath::IsFinite(b.Time)||b.Time>a.Time||a.Time-b.Time>.050f) ? TEXT("interval") : TEXT("stampStep");
     int32 found=INDEX_NONE;
     for(int32 i=p->SavedPositions.Num()-1;i>=0;--i){
       if(p->SavedPositions[i].TimeStamp==stamp){found=i;break;}
     }
     UE_LOG(LogUTWeaponFix,Warning,TEXT("[NCFour] HISTORY event=%d why=%s stamp=%.6f last=%.6f ageMs=%.4f stepMs=%.4f behind=%d marked=%d"),
       eventId,Why,stamp,a.TimeStamp,age*1000.f,dt*1000.f,found==INDEX_NONE?-1:p->SavedPositions.Num()-1-found,
       found==INDEX_NONE?0:int(p->SavedPositions[found].bShotSpawned));
   }
   return TEXT("history");
 }
 const FVector offset=aim.Vector()*muzzle;
 ref.Aim=b.Rotation;
 ref.ServerEye=b.Position+(p->GetPawnViewLocation()-history[latest].Position);
 ref.ClientEye=server?sample-offset:sample;
 if(ref.ServerEye.ContainsNaN()||ref.ClientEye.ContainsNaN())return TEXT("eye");
 if (FVector::DistSquared(a.Position,b.Position)>FMath::Square(64.f))return TEXT("movement");
 if(!server){
   if(FVector::DistSquared(ref.ClientEye,ref.ServerEye)>2.25f)return TEXT("camera");
   if(!Clear(p,ref.ServerEye,ref.ClientEye,offset))return TEXT("cover");
 }
 return TEXT("ok");
}
}
// Supply the preceding eye and view only for the exact marked movement request.
// Keep original payload, marker, timing, identity, distance and aim limits.
bool NCFrameAnchorReference(FVector& serverEye,FVector& payloadEye,FRotator& rot) {
 if(!NCFrameHistory::Active)return false;
 serverEye=NCFrameHistory::Active->ServerEye;payloadEye=NCFrameHistory::Active->ClientEye;rot=NCFrameHistory::Active->Aim;return true;
}


bool NCNeedsFrameRotation(AUTCharacter* P)
{
    if (!P || !NCFrameShot::Enabled()) return false;
    AUTWeaponFix* W = Cast<AUTWeaponFix>(P->GetWeapon());
    return W && IsDrawnViewRifle(W, 0) && NCFrameShot::PeerFor(W,P);
}
