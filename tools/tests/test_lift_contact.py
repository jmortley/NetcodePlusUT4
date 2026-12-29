"""Native lift shot regression cases. Fake world queries, real pose/trace/cover code."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


SOURCE = PLUGIN / "Source/Private"


ADAPTER = r"""
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using int32=int;
using TCHAR=char;
using FName=const char*;
namespace FCString {int Strcmp(FName a,FName b){return std::strcmp(a,b);}}
#define TEXT(x) x
#define CHECK(x) do { if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);exit(1);} } while(0)
constexpr float BIG_NUMBER=1.e30f, KINDA_SMALL_NUMBER=.0001f, SMALL_NUMBER=1.e-8f;
enum { NAME_None, ECVF_Default, COLLISION_TRACE_WEAPONNOCHARACTER, COLLISION_TRACE_WEAPON, ECC_Visibility };
template<class T> struct TAutoConsoleVariable {
    T v;
    TAutoConsoleVariable(FName,T n,FName,int):v(n){}
    T GetValueOnGameThread() const{return v;}
};
namespace FMath {
    template<class T>T Clamp(T x,T lo,T hi){return std::min(std::max(x,lo),hi);}
    template<class T>T Min(T x,T y){return std::min(x,y);}
    template<class T>T Max(T x,T y){return std::max(x,y);}
    template<class T>T Lerp(T x,T y,float t){return x+(y-x)*t;}
    float Square(float x){return x*x;}
    float Sqrt(float x){return std::sqrt(x);}
    float Abs(float x){return std::abs(x);}
    bool IsFinite(float x){return std::isfinite(x);}
}
struct FVector {
    float X,Y,Z;
    FVector(float x=0,float y=0,float z=0):X(x),Y(y),Z(z){}
    static const FVector ZeroVector;
    FVector operator+(FVector v)const{return {X+v.X,Y+v.Y,Z+v.Z};}
    FVector operator-(FVector v)const{return {X-v.X,Y-v.Y,Z-v.Z};}
    FVector operator*(float f)const{return {X*f,Y*f,Z*f};}
    bool operator==(FVector v)const{return X==v.X && Y==v.Y && Z==v.Z;}
    bool ContainsNaN()const{return !std::isfinite(X)||!std::isfinite(Y)||!std::isfinite(Z);}
    bool IsZero()const{return *this==ZeroVector;}
    float SizeSquared2D()const{return X*X+Y*Y;}
    float SizeSquared()const{return SizeSquared2D()+Z*Z;}
    float Size()const{return std::sqrt(SizeSquared());}
    static float DistSquared(FVector a,FVector b){return (a-b).SizeSquared();}
    static float Dist(FVector a,FVector b){return (a-b).Size();}
    static float DotProduct(FVector a,FVector b){return a.X*b.X+a.Y*b.Y+a.Z*b.Z;}
};
const FVector FVector::ZeroVector{};
struct FQuat {
    float angle=0;
    static const FQuat Identity;
    bool ContainsNaN()const{return !std::isfinite(angle);}
    bool Equals(FQuat q,float tol)const{return std::abs(angle-q.angle)<=tol;}
};
const FQuat FQuat::Identity{};
template<class T>struct TWeakObjectPtr {
    T* p=nullptr;
    T* Get()const{return p;}
    bool IsValid()const{return p!=nullptr;}
    void Reset(){p=nullptr;}
    void operator=(T* q){p=q;}
    bool operator==(TWeakObjectPtr other)const{return p==other.p;}
    bool operator!=(TWeakObjectPtr other)const{return p!=other.p;}
};
template<class T>bool IsValid(T* p){return p!=nullptr;}
template<class T,class U>T* Cast(U* p){return dynamic_cast<T*>(p);}
struct UWorld;
struct AActor {
    virtual ~AActor()=default;
    UWorld* world=nullptr;
    UWorld* GetWorld(){return world;}
};
struct USceneComponent:AActor {
    USceneComponent* parent=nullptr;
    AActor* owner=nullptr;
    FVector pos,scale{1,1,1};
    FQuat rot;
    int socket=NAME_None;
    USceneComponent* GetAttachParent(){return parent;}
    int GetAttachSocketName(){return socket;}
    AActor* GetOwner(){return owner;}
    FVector GetComponentLocation(){return pos;}
    FVector GetComponentScale(){return scale;}
    FQuat GetComponentQuat(){return rot;}
    bool IsRegistered(){return true;}
};
struct UPrimitiveComponent:USceneComponent {
    struct Box { FVector Max; Box GetBox()const{return *this;} } Bounds;
};
struct UCapsuleComponent:UPrimitiveComponent {
    float GetScaledCapsuleHalfHeight(){return 100;}
    float GetScaledCapsuleRadius(){return 40;}
};
struct AUTLift:AActor {
    USceneComponent root;
    UPrimitiveComponent deck;
    USceneComponent* GetRootComponent(){return &root;}
    UPrimitiveComponent* GetEncroachComponent(){return &deck;}
};
struct APlayerState {int PlayerId=12;};
struct AUTCharacter:AActor {
    struct Based {
        UPrimitiveComponent* MovementBase=nullptr;
        int BoneName=NAME_None;
        FVector Location{0,0,125};
        bool HasRelativeLocation()const{return MovementBase!=nullptr;}
    } base,rep;
    struct Move {
        bool bIsFloorSliding=false,bJustTeleported=false,ground=true,falling=false;
        bool IsMovingOnGround(){return ground;}
        bool IsFalling(){return falling;}
    } movement,*UTCharacterMovement=&movement;
    struct Saved {
        struct Record {float Time=.75f; bool bTeleported=false; FVector Position{0,0,75};} rows[64];
        int n=1;
        int Num()const{return n;}
        Record& Last(){return rows[n-1];}
        const Record& operator[](int i)const{return rows[i];}
    } SavedPositions;
    UCapsuleComponent capsule;
    APlayerState state,*PlayerState=&state;
    FVector pos,velocity;
    FVector GetVelocity(){return velocity;}
    bool bIsCrouched=false,history=true;
    bool IsRagdoll(){return false;}
    UCapsuleComponent* GetCapsuleComponent(){return &capsule;}
    USceneComponent* GetRootComponent(){return &capsule;}
    UPrimitiveComponent* GetMovementBase(){return base.MovementBase;}
    FVector GetActorLocation(){return pos;}
    Based& GetBasedMovement(){return base;}
    Based& GetReplicatedBasedMovement(){return rep;}
};
struct ATeamArenaCharacter:AUTCharacter {
    struct Postures {
        struct Record {
            float Time=.75f,HalfHeight=100;
            bool bTeleported=false,bFloorSliding=false;
        } rows[64];
        int n=1;
        int Num()const{return n;}
        Record& Last(){return rows[n-1];}
        const Record& Last()const{return rows[n-1];}
        const Record& operator[](int i)const{return rows[i];}
    } postures;
    const Postures& OrderPostures()const{return postures;}
};
struct AUTWeaponFix {static bool IsLiveHitscanTarget(AUTCharacter* p){return p!=nullptr;}};
struct AUTGameState {bool friends=false; bool OnSameTeam(AUTCharacter*,AUTCharacter*){return friends;}};
struct FConstPawnIterator {
    AUTCharacter* p;
    operator bool()const{return p!=nullptr;}
    AUTCharacter* operator*(){return p;}
    void operator++(){p=nullptr;}
};
struct FHitResult {
    bool bBlockingHit=true,bStartPenetrating=false;
    FVector Location{-120,0,125};
    UPrimitiveComponent* component=nullptr;
    UPrimitiveComponent* GetComponent()const{return component;}
};
struct FCollisionQueryParams {
    AUTCharacter* shooter;
    AUTCharacter* rider=nullptr;
    UPrimitiveComponent* skip=nullptr;
    FCollisionQueryParams(FName,bool complex,AUTCharacter* p):shooter(p){CHECK(complex);}
    void AddIgnoredActor(AUTCharacter* p){CHECK(!rider);rider=p;}
    void AddIgnoredComponent(UPrimitiveComponent* c){CHECK(!skip);skip=c;}
};
struct UWorld {
    AUTGameState gs;
    AUTCharacter *shooter=nullptr,*rider=nullptr,*other=nullptr;
    UPrimitiveComponent* deck=nullptr;
    int mask=0,blocked=-1;
    float GetTimeSeconds(){return 1;}
    template<class T>T* GetGameState(){return &gs;}
    FConstPawnIterator GetPawnIterator(){return {other};}
    bool LineTraceTestByChannel(FVector a,FVector b,int channel,const FCollisionQueryParams& q){
        CHECK(q.shooter==shooter && q.rider==rider && q.skip==deck);
        CHECK(b.X<0 && b.X>=-40.1f);
        const int line=(a.X==-300 ? 0 : a.X==-301 ? 1 : 2);
        const int index=3*line+(channel-COLLISION_TRACE_WEAPONNOCHARACTER);
        mask|=1<<index;
        return index==blocked;
    }
};
namespace NCB6 {
"""
HISTORY = r"""
struct Sample {
    FBaseStamp Base;
    FLiftFrame Lift;
    float Radius=40,Height=100,GameTime=0,MoveTime=.75f;
    FVector Actual;
    bool bPose=true;
};
struct FBounds {
    TWeakObjectPtr<APlayerState> Player;
    TWeakObjectPtr<UCapsuleComponent> Capsule;
    FBaseStamp LiftReference;
    int Id=12,Num=64;
    Sample rows[64];
    const Sample& Get(int i) const {return rows[i];}
};
"""

SCOPE = r"""
NCB6::FBounds* history;
NCB6::FBounds* ServerBounds(ATeamArenaCharacter*,float age){return age>0 && age<=.25f ? history : nullptr;}
bool ReadBody5(AUTCharacter* p,float,FOrderBody& body,bool&,bool&){
    body={p,p->pos,40,100};
    return p->history;
}
struct FScope {
    FOrder Order;
    struct Eyes {FVector ServerEye{-301,0,130},Eye{-302,0,135};} eyes,*Decision=&eyes;
    bool bClaim=true,bIncomplete=false;
    TWeakObjectPtr<AUTCharacter> Claim;
    struct {bool bUse=false;} Six;
};
}
"""
FIXTURE = r"""
using namespace NCFrameShot;
struct Shot {
    UWorld world;
    AUTLift lift;
    UPrimitiveComponent& deck=lift.deck;
    AUTCharacter shooter,other;
    ATeamArenaCharacter rider;
    NCB6::FBounds h;
    FHitResult hit;
    FScope s;
    FVector end{300,0,125},entry,axis,center;
    float radius=0;
    Shot(){
        LiftRewind.v=1;
        shooter.world=rider.world=deck.world=lift.root.world=other.world=&world;
        world.shooter=&shooter;
        world.rider=&rider;
        deck.parent=&lift.root;
        deck.owner=lift.root.owner=&lift;
        rider.base.MovementBase=rider.rep.MovementBase=hit.component=world.deck=&deck;
        s.Order.From={-300,0,125};
        s.Order.Mode=5;
        s.Order.bClock=true;
        s.Order.bTeam=false;
        s.Order.Mask=42;
        s.Claim=&rider;
        history=&h;
        h.Player=rider.PlayerState;
        h.Capsule=&rider.capsule;
        motion(.2f,-1,0,0.f);
    }
    // Replay measured positions oldest first, leaving the current tick for
    // LiftPose. j is the number of 10 ms ticks since the first airborne tick.
    // Set lag=1 to let the replicated base trail actual takeoff by one frame.
    void motion(float age,int j=-1,int lag=0,float speed=600.f){
        s.Order.Age=age;
        auto& moves=rider.SavedPositions;
        rider.postures.n=moves.n=(speed || j>=0) ? h.Num : 1;
        for(int i=h.Num;i>=0;--i){
            const float ago=.01f*i;
            const bool air=i<=j;
            const float flight=air ? .01f*(j-i+1) : 0.f;
            deck.pos.Z=200.f-10.f*i;
            deck.Bounds.Max.Z=deck.pos.Z+25.f;
            rider.base.MovementBase=air ? nullptr : &deck;
            rider.rep.MovementBase=air && j-i>=lag ? nullptr : &deck;
            rider.movement.ground=!air;
            rider.movement.falling=air;
            rider.velocity={0,speed,air ? 1850.f-1000.f*flight : 0.f};
            rider.base.Location=rider.rep.Location={0,speed*(age-ago),125};
            rider.pos=deck.pos+rider.base.Location;
            rider.pos.Z+=flight*(850.f-500.f*flight);
            if(!i)break;
            auto& sample=h.rows[i-1];
            sample.GameTime=1.f-ago;
            sample.Actual=rider.pos;
            if(moves.n>1){
                auto& move=moves.rows[h.Num-i];
                rider.postures.rows[h.Num-i].Time=move.Time=sample.MoveTime=sample.GameTime;
                move.Position=sample.Actual;
            }
            sample.Base.Capture(&rider);
            sample.Lift.Capture(&rider,sample.Base,i<h.Num ? &h.rows[i].Lift : nullptr,
                                h.LiftReference,sample.GameTime);
        }
        // Aim at the historical center on a parallel X ray. It can be
        // hundreds of units away from the current capsule at high ping.
        const float elapsed=std::max(0.f,.01f*(j+1)-age);
        const float z=325.f-1000.f*age+elapsed*(850.f-500.f*elapsed);
        s.Order.From.Z=s.eyes.ServerEye.Z=s.eyes.Eye.Z=end.Z=z;
        hit.bBlockingHit=z<=deck.Bounds.Max.Z;
    }
    void missingNewer(int j=-1){
        motion(.025f,j);
        s.Order.Reason="target_history";
        s.Order.MissingNewer=s.Order.MissingTarget=1;
        rider.SavedPositions.n-=3;
        const float last=rider.SavedPositions.Last().Time;
        rider.postures.n=rider.SavedPositions.n;
        for(int i=0;i<3;++i)h.rows[i].MoveTime=last;
    }
    bool gap(){return NCB6::ReadGapSample(h,&rider,1.f,1.f-s.Order.Age,.75f,center);}
    bool fire(bool blocked=false){
        if(!LiftRetryAllowed(s.Order,blocked))return false;
        FVector StartLocation=s.Order.From;
        FVector delta=end-StartLocation;
        FVector PawnTraceDirection=delta*(1.f/delta.Size());
"""
CASES = r"""
        return TryLiftContact(s,&shooter,&rider,end,hit,RayCapsuleEntryDistance,entry,axis,radius);
    }
};
// Each rejection gets fresh output sentinels and a fresh world.
#define DENY(...) [&]{Shot t; __VA_ARGS__; CHECK(!t.fire()); CHECK(t.s.Order.Mask==42 && !t.s.Order.Target.Get());}()
#define BOTH(...) [&]{Shot t; __VA_ARGS__; CHECK(!t.gap()); CHECK(!t.fire());}()
#define GAP_DENY(...) [&]{Shot t; t.missingNewer(); __VA_ARGS__; CHECK(!t.fire(true));}()
void movingCases(){
    // Strafe to either side, take off after firing, fire during the
    // ground-to-air bracket, and fire ~120 ms into the boosted climb.
    for(float age:{.025f,.200f,.205f,.215f}){
        const int tick=int(age*100.f+.001f);
        for(int j:{-1,tick-2,tick,tick+12}){
            for(float speed:{-600.f,600.f}){
                Shot t;
                t.motion(age,j,1,speed);
                if(j>0){
                    // A one-tick replication lag never relaxes the independent
                    // base stamp used by the gap and blocker checks.
                    CHECK(!t.h.rows[j-1].Base.bValid && t.h.rows[j-1].Lift.bFlying);
                }
                CHECK(!t.gap());
                FOrderBody body;
                UPrimitiveComponent* deck=nullptr;
                float top=0;
                CHECK(LiftPose(&t.rider,age,false,body,deck,top));
                CHECK(deck==&t.deck && std::abs(top-(225.f-1000.f*age))<.001f);
                CHECK(std::abs(body.Center.Y)<.001f && std::abs(body.Center.Z-t.end.Z)<.02f);
                CHECK(t.fire());
                CHECK(std::abs(t.entry.X+40)<.001f && t.radius==40 && t.world.mask==511);
                CHECK(t.s.Order.Target.Get()==&t.rider && !strcmp(t.s.Order.Reason,"lift"));
            }
        }
    }
    // First airborne frame can be the current tick. Only the same deck
    // can linger in the replicated base, and only for that first tick.
    {Shot t; t.motion(.025f,0,1); CHECK(t.fire());}
    {Shot t; t.motion(.200f,14); CHECK(t.fire());} // pre-jump by 60 ms
    // The deck has already risen, but the stationary pawn is still waiting
    // for its based movement tick. Interpolate only the real deck heights.
    {Shot t; t.motion(.005f,-1,0,0); t.rider.pos=t.h.rows[0].Actual;
     FOrderBody body;
     UPrimitiveComponent* deck=nullptr;
     float top=0;
     CHECK(LiftPose(&t.rider,.005f,false,body,deck,top));
     CHECK(body.Center==t.rider.pos && std::abs(top-220.f)<.001f);
     t.s.eyes.Eye.Z=220.f; CHECK(!t.fire());}
    DENY(t.motion(.025f,0,1); t.rider.rep.MovementBase=&t.other.capsule);
    DENY(t.motion(.025f,0,1); t.rider.rep.BoneName=1);
    DENY(t.motion(.200f,32,2));
    DENY(t.motion(.200f,32); t.rider.rep.MovementBase=&t.deck);
    DENY(t.motion(.200f,32); t.rider.capsule.parent=&t.deck);
    DENY(t.motion(.200f,32); t.rider.velocity.Z=0);
    DENY(t.motion(.200f,32); t.rider.movement.falling=false);
    DENY(t.motion(.200f,32); t.deck.pos.X=1);
    DENY(t.motion(.200f,32); t.h.rows[32].Base.Platform=&t.other.capsule);
    DENY(t.motion(.200f,32); t.h.Num=32); // enough for the shot but no grounded sample
    DENY(t.motion(.200f,32); t.h.rows[24].Lift.Launch+=.01f);
    DENY(t.motion(.200f,32); t.h.rows[24].bPose=false);
    DENY(t.motion(.200f,32); t.h.rows[24].Actual.Z+=25);
    DENY(t.motion(.200f,32); t.h.rows[24].Lift.Top+=2);
    DENY(t.motion(.200f,32); t.rider.SavedPositions.rows[37].bTeleported=true);
    DENY(t.motion(.200f,32); t.rider.postures.rows[37].bTeleported=true);
    DENY(t.motion(.200f,32); t.rider.postures.rows[37].HalfHeight=80);
    DENY(t.motion(.200f,32); t.rider.postures.rows[37].bFloorSliding=true);
    DENY(t.motion(.200f,32); t.rider.postures.Last().Time-=.01f);
    DENY(t.motion(.200f,32); t.rider.postures.n=0);
    // Records predating this launch don't poison the proven interval.
    {Shot t; t.motion(.200f,32); t.rider.postures.rows[28].bTeleported=true;
     t.rider.SavedPositions.rows[28].bTeleported=true; CHECK(t.fire());}
    DENY(t.motion(.025f,28));  // shot more than 250 ms after launch
    DENY(t.motion(.200f,51));  // no flight chain past 500 ms
    DENY(t.motion(.200f,64));  // ordinary airborne pawn with no lift history
    DENY(t.motion(.200f); t.h.rows[5].MoveTime+=.02f);
    DENY(t.motion(.200f); t.h.rows[5].Actual.Y+=72);
    DENY(t.motion(.200f); t.rider.postures.rows[56].bFloorSliding=true);
    DENY(t.motion(.200f); t.rider.SavedPositions.n=0);
    DENY(t.motion(.200f); t.s.Order.From.Y=t.end.Y=t.rider.pos.Y); // current-only hit
    DENY(t.motion(.025f); t.s.Order.From.Y=t.end.Y=40.5f);        // no padding
    // Airborne clearance is measured against the historical deck, not the
    // launch height or the current position of the pawn.
    {Shot t; t.motion(.200f,32); t.s.eyes.Eye.Z=27; CHECK(t.fire());}
    DENY(t.motion(.200f,32); t.s.eyes.Eye.Z=26);
    for(int i=0;i<9;++i){DENY(t.motion(.200f,32); t.world.blocked=i);}
    DENY(t.motion(.200f,32); t.world.other=&t.other; t.other.pos={-100,0,t.end.Z});
    DENY(t.motion(.200f,32); t.s.eyes.ServerEye.Y=160;
         t.world.other=&t.other; t.other.pos={-170,80,t.end.Z});
    DENY(t.motion(.025f,14); t.world.other=&t.other; t.other.history=false);
    DENY(t.motion(.200f); t.hit.component=&t.other.capsule);
    DENY(t.motion(.200f); t.world.other=&t.other; t.other.pos={-100,0,125});
    {Shot t; t.motion(.200f,32); t.world.other=&t.other;
     t.other.pos={-100,200,t.end.Z}; CHECK(t.fire());}
}
void retryCases(){
    // Only the missing-newer branch can replace a target_history refusal.
    for(int j:{-1,2,14}){Shot t; t.missingNewer(j); CHECK(t.fire(true));}
    for(auto reason:{"solid","solid_full","miss"}){
        Shot t; t.motion(.200f); t.s.Order.Reason=reason; CHECK(t.fire(true));
    }
    for(auto reason:{"blocker_history","player","other"}){
        Shot t; t.s.Order.Reason=reason; CHECK(!t.fire(true));
    }
    GAP_DENY(t.s.Order.MissingTarget=0);
    GAP_DENY(t.s.Order.MissingNewer=0);
    GAP_DENY(t.s.Order.MissingOlder=1);
    GAP_DENY(t.s.Order.MissingOther=1);
    GAP_DENY(t.s.Order.BadPosture=1);
    GAP_DENY(t.s.Order.Discontinuous=1);
    GAP_DENY(t.rider.postures.n=0);
    GAP_DENY(t.rider.postures.Last().Time-=.01f);
    GAP_DENY(t.rider.postures.Last().bFloorSliding=true);
    GAP_DENY(t.rider.postures.Last().bTeleported=true);
    GAP_DENY(t.rider.postures.Last().HalfHeight=75);
    GAP_DENY(t.rider.SavedPositions.Last().bTeleported=true);
    GAP_DENY(t.rider.postures.Last().Time=t.rider.SavedPositions.Last().Time=.98f);
    GAP_DENY(t.world.blocked=8);
    GAP_DENY(t.world.other=&t.other; t.other.pos={-100,0,t.end.Z});
    // Stale movement keys do not prove a strafe, even with fresh bounds.
    GAP_DENY(t.rider.SavedPositions.n-=4;
             t.rider.postures.n=t.rider.SavedPositions.n;
             for(int i=0;i<7;++i)t.h.rows[i].MoveTime=t.rider.postures.Last().Time);
}
int main(){
    movingCases();
    retryCases();
    for(float age:{.025f,.120f,.195f,.200f,.215f}){
        Shot t;
        t.s.Order.Age=age;
        const float z=325.f-1000.f*age;
        t.s.Order.From.Z=t.s.eyes.ServerEye.Z=t.s.eyes.Eye.Z=t.end.Z=z;
        t.hit.bBlockingHit=age>=.12f;
        CHECK(t.gap() && std::abs(t.center.Z-z)<.001f);
        CHECK(t.fire());
        CHECK(t.entry==FVector(-40,0,z) && t.axis==FVector(0,0,z) && t.radius==40);
        CHECK(t.world.mask==511 && t.s.Order.Mask==0 && t.s.Order.Target.Get()==&t.rider);
        CHECK(!strcmp(t.s.Order.Path,"body") && !strcmp(t.s.Order.Reason,"lift"));
    }
    {Shot t; t.rider.pos=t.h.rows[0].Actual; CHECK(t.gap() && t.fire());}
    {Shot t; t.world.other=&t.other; t.other.pos={-100,200,125}; CHECK(t.fire());}
    // Reject a wall on each of the three rays and each of the three channels.
    for(int i=0;i<9;i++){DENY(t.world.blocked=i);}
    DENY(t.s.Order.From.Z=26);
    DENY(t.s.eyes.Eye.Z=26);
    DENY(t.s.eyes.ServerEye.Z=26);
    DENY(t.deck.Bounds.Max.Z=324.5f);
    DENY(t.hit.component=&t.other.capsule);
    DENY(t.hit.bStartPenetrating=true);
    DENY(t.s.Order.From.Y=t.end.Y=41);
    DENY(t.end.X=-50);
    DENY(t.world.other=&t.other; t.other.pos={-100,0,125});
    DENY(t.world.other=&t.other; t.other.pos={-100,500,125}; t.other.history=false);
    DENY(t.s.Claim=&t.other);
    DENY(t.world.gs.friends=true);
    DENY(t.s.Order.TraceRadius=1);
    DENY(t.s.Order.bClock=false);
    DENY(t.s.Order.Mode=4);
    DENY(t.s.bIncomplete=true);
    DENY(t.s.Six.bUse=true);
    DENY(t.rider.bIsCrouched=true);
    DENY(t.rider.movement.ground=false);
    DENY(t.rider.movement.bIsFloorSliding=true);
    DENY(t.rider.movement.bJustTeleported=true);
    DENY(LiftRewind.v=0);
    BOTH(t.h.Id++);
    BOTH(t.h.Num=10);
    BOTH(t.h.rows[5].bPose=false);
    BOTH(t.h.rows[5].GameTime-=.07f);
    BOTH(t.h.rows[5].Actual.X=65);
    BOTH(t.h.rows[5].Actual.Z+=.2f);
    BOTH(t.h.rows[5].Height=80);
    BOTH(t.h.rows[5].Base.Platform=&t.other.capsule);
    BOTH(t.deck.rot.angle=.5f);
    BOTH(t.lift.root.pos.X=20);
    BOTH(t.lift.root.parent=&t.other.capsule);
    BOTH(t.deck.scale.Z=2);
    BOTH(t.deck.pos.X=2);
    BOTH(t.deck.socket=1);
    BOTH(t.rider.base.BoneName=1);
    BOTH(t.rider.rep.MovementBase=&t.other.capsule);
    BOTH(t.rider.pos=t.h.rows[0].Actual; t.deck.pos.Z+=150; t.deck.Bounds.Max.Z+=150);
    {Shot t; t.rider.SavedPositions.Last().bTeleported=true; CHECK(!t.gap());}
    {Shot t; t.h.rows[5].MoveTime+=.01f; CHECK(!t.gap());}
    // Bounds at the last move time were sampled before that move was saved.
    // An older stamp is valid only if this is the exact measured endpoint.
    for(int variant=0;variant<6;variant++){
        Shot t;
        auto& last=t.rider.SavedPositions.Last();
        auto& at=t.h.rows[1];
        last.Time=at.GameTime;
        last.Position=at.Actual;
        t.h.rows[0].MoveTime=last.Time;
        at.MoveTime=last.Time-.025f;
        if(variant==1)last.Position.Z+=.01f;
        if(variant==2)at.GameTime+=.001f;
        if(variant==3)at.MoveTime=last.Time+.001f;
        if(variant==4)at.Base.Platform=&t.other.capsule;
        if(variant==5)t.h.rows[0].MoveTime=at.MoveTime;
        CHECK(NCB6::ReadGapSample(t.h,&t.rider,1.f,.985f,last.Time,t.center)==(variant==0));
    }
}
"""


def native_suite():
    bounds = (SOURCE / "NCB7Bounds.inl").read_text(encoding="utf-8-sig")
    order = (SOURCE / "NCOrder.inl").read_text(encoding="utf-8-sig")
    frame = (SOURCE / "NCFrameShot.inl").read_text(encoding="utf-8-sig")
    weapon = (SOURCE / "UTWeaponFix.cpp").read_text(encoding="utf-8-sig")
    return "\n".join((
        ADAPTER, native_function(bounds, "struct FBaseStamp") + ";",
        native_function(bounds, "struct FLiftFrame") + ";", HISTORY,
        native_function(bounds, "static bool ReadGapSample("),
        "} namespace NCFrameShot {",
        native_function(frame, "struct FOrder\n") + ";",
        native_function(order, "struct FOrderBody") + ";",
        native_function(order, "static bool Occludes("), SCOPE,
        (SOURCE / "NCLiftContact.inl").read_text(encoding="utf-8-sig"),
        FIXTURE, native_function(weapon, "auto RayCapsuleEntryDistance =") + ";", CASES,
    ))


class LiftContact(unittest.TestCase):
    def test_native_lift_contact(self):
        compiler, env, msvc = find_compiler()
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "lift.cpp"
            src.write_text(native_suite(), encoding="utf-8")
            exe = Path(tmp) / ("lift.exe" if os.name == "nt" else "lift")
            flags = ["/nologo", "/EHsc", "/std:c++14", "/Felift.exe"] if msvc else [
                "-std=c++14", "-o", str(exe)]
            subprocess.run([compiler, *flags, src.name], env=env, cwd=tmp, check=True, timeout=45)
            subprocess.run([str(exe)], env=env, cwd=tmp, check=True, timeout=5)


if __name__ == "__main__":
    unittest.main()
