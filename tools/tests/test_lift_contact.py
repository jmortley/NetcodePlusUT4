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
using FName=const char*;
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
        bool bIsFloorSliding=false,bJustTeleported=false,ground=true;
        bool IsMovingOnGround(){return ground;}
    } movement,*UTCharacterMovement=&movement;
    struct Saved {
        struct Record {float Time=.75f; bool bTeleported=false; FVector Position{0,0,75};} record;
        int Num(){return 1;}
        Record& Last(){return record;}
    } SavedPositions;
    UCapsuleComponent capsule;
    APlayerState state,*PlayerState=&state;
    FVector pos;
    bool bIsCrouched=false,history=true;
    bool IsRagdoll(){return false;}
    UCapsuleComponent* GetCapsuleComponent(){return &capsule;}
    USceneComponent* GetRootComponent(){return &capsule;}
    UPrimitiveComponent* GetMovementBase(){return base.MovementBase;}
    FVector GetActorLocation(){return pos;}
    Based& GetBasedMovement(){return base;}
    Based& GetReplicatedBasedMovement(){return rep;}
};
struct ATeamArenaCharacter:AUTCharacter {};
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
    float Radius=40,Height=100,GameTime=0,MoveTime=.75f;
    FVector Actual;
    bool bPose=true;
};
struct FBounds {
    TWeakObjectPtr<APlayerState> Player;
    TWeakObjectPtr<UCapsuleComponent> Capsule;
    int Id=12,Num=24;
    Sample rows[24];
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
    struct {
        FVector From{-300,0,125};
        bool bClock=true,bTeam=false;
        int Mode=5,Mask=42;
        float TraceRadius=0,Age=.2f,Miss=1;
        FName Path=nullptr,Reason=nullptr;
        AUTCharacter* Target=nullptr;
    } Order;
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
        s.Claim=&rider;
        history=&h;
        h.Player=rider.PlayerState;
        h.Capsule=&rider.capsule;
        // Rise at 1000 uu/s. Deck thickness is 25 uu above the origin.
        for(int i=0;i<h.Num;i++){
            auto& sample=h.rows[i];
            sample.GameTime=.99f-.01f*i;
            deck.pos.Z=190.f-10.f*i;
            sample.Actual=rider.pos=deck.pos+rider.base.Location;
            sample.Base.Capture(&rider);
        }
        deck.pos.Z=200;
        deck.Bounds.Max.Z=225;
        rider.pos=deck.pos+rider.base.Location;
    }
    bool gap(){return NCB6::ReadGapSample(h,&rider,1.f,1.f-s.Order.Age,.75f,center);}
    bool fire(){
        FVector StartLocation=s.Order.From;
        FVector delta=end-StartLocation;
        FVector PawnTraceDirection=delta*(1.f/delta.Size());
"""
CASES = r"""
        return TryLiftContact(s,&shooter,&rider,end,hit,RayCapsuleEntryDistance,entry,axis,radius);
    }
};
// Each rejection gets fresh output sentinels and a fresh world.
#define DENY(...) do {Shot t; __VA_ARGS__; CHECK(!t.fire()); CHECK(t.s.Order.Mask==42 && !t.s.Order.Target);} while(0)
#define BOTH(...) do {Shot t; __VA_ARGS__; CHECK(!t.gap()); CHECK(!t.fire());} while(0)
int main(){
    for(float age:{.025f,.120f,.195f,.200f,.215f}){
        Shot t;
        t.s.Order.Age=age;
        const float z=325.f-1000.f*age;
        t.s.Order.From.Z=t.s.eyes.ServerEye.Z=t.s.eyes.Eye.Z=t.end.Z=z;
        t.hit.bBlockingHit=age>=.12f;
        CHECK(t.gap() && std::abs(t.center.Z-z)<.001f);
        CHECK(t.fire());
        CHECK(t.entry==FVector(-40,0,z) && t.axis==FVector(0,0,z) && t.radius==40);
        CHECK(t.world.mask==511 && t.s.Order.Mask==0 && t.s.Order.Target==&t.rider);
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
    BOTH(t.h.rows[5].Actual.X=5);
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
    {Shot t; t.rider.SavedPositions.record.bTeleported=true; CHECK(!t.gap());}
    {Shot t; t.h.rows[5].MoveTime+=.01f; CHECK(!t.gap());}
    // Bounds at the last move time were sampled before that move was saved.
    // An older stamp is valid only if this is the exact measured endpoint.
    for(int variant=0;variant<6;variant++){
        Shot t;
        auto& last=t.rider.SavedPositions.record;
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
    weapon = (SOURCE / "UTWeaponFix.cpp").read_text(encoding="utf-8-sig")
    return "\n".join((
        ADAPTER, native_function(bounds, "struct FBaseStamp") + ";", HISTORY,
        native_function(bounds, "static bool ReadGapSample("),
        "} namespace NCFrameShot {",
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
