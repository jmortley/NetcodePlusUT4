"""Exercise the actual TeamArena remote lift gates and bounded Z blend with a small UE adapter."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r'''
#include <cassert>
#include <cmath>
#include <limits>
enum { ROLE_SimulatedProxy, ROLE_AutonomousProxy, ROLE_Authority, NM_Client, NM_ListenServer, NAME_None };
enum class ENetworkSmoothingMode { Exponential, Linear, Replay, Disabled };
struct Switch { int value=1; int GetValueOnGameThread() const {return value;} } CVarNCLiftSmoothing;
struct FMath {
    static float Abs(float f) {return std::fabs(f);}
    static float Square(float f) {return f*f;}
    static float Clamp(float f, float lo, float hi) {return f<lo?lo:f>hi?hi:f;}
};
struct Object {virtual ~Object()=default; bool valid=true;};
template<class T> T* Cast(Object* obj){return dynamic_cast<T*>(obj);}
bool IsValid(const Object* obj){return obj && obj->valid;}
struct UPrimitiveComponent: Object {
    Object* owner=nullptr;
    Object* parent=nullptr;
    bool registered=true;
    bool IsRegistered() const {return registered;}
    Object* GetOwner() const {return owner;}
    Object* GetAttachParent() const {return parent;}
};
struct AUTLift: Object {
    UPrimitiveComponent* deck=nullptr;
    const UPrimitiveComponent* GetEncroachComponent() const {return deck;}
};
struct Based {
    UPrimitiveComponent* MovementBase=nullptr;
    int BoneName=NAME_None;
    bool relative=true;
    bool HasRelativeLocation() const {return relative;}
};
struct ACharacter: Object {
    int Role=ROLE_SimulatedProxy;
    Based rep,local;
    UPrimitiveComponent meshRoot;
    UPrimitiveComponent* GetRootComponent(){return &meshRoot;}
    const Based& GetBasedMovement() const {return local;}
    const Based& GetReplicatedBasedMovement() const {return rep;}
    UPrimitiveComponent* GetMovementBase() const {return local.MovementBase;}
};
struct AUTCharacter: ACharacter {
    bool dead=false,ragdoll=false,bIsCrouched=false;
    bool IsDead() const {return dead;}
    bool IsRagdoll() const {return ragdoll;}
};
struct Vec {
    float X=0, Y=0, Z=27;
    float SizeSquared() const {return X*X+Y*Y+Z*Z;}
    bool ContainsNaN() const {return !std::isfinite(SizeSquared());}
};
struct Prediction {Vec MeshTranslationOffset;};
struct Parent {
    Prediction prediction;
    int stock=0,draws=0;
    float smoothSeconds=0.025f;
    void SmoothClientPosition_Interpolate(float dt) {
        auto& t=prediction.MeshTranslationOffset;
        const float q=dt<smoothSeconds?1.f-dt/smoothSeconds:0.f;
        t.X*=q; t.Y*=q; t.Z*=q;
    }
    void SmoothClientPosition_UpdateVisuals(){++draws;}
    // Record entry into UT's stock path, which includes the grounded Z reset.
    void SmoothClientPosition(float) {++stock;}
};
struct UTeamArenaCharacterMovement: Parent {
    using Super=Parent;
    AUTLift lift;
    UPrimitiveComponent deck;
    AUTCharacter pawn;
    AUTCharacter* CharacterOwner=&pawn;
    int net=NM_Client;
    ENetworkSmoothingMode NetworkSmoothingMode=ENetworkSmoothingMode::Exponential;
    bool ground=true,bIsFloorSliding=false,bJustTeleported=false,noData=false;
    UTeamArenaCharacterMovement() {
        lift.deck=&deck;
        deck.owner=&lift;
        pawn.rep.MovementBase=pawn.local.MovementBase=&deck;
    }
    bool HasValidData()const{return CharacterOwner!=nullptr;}
    int GetNetMode()const{return net;}
    bool IsMovingOnGround()const{return ground;}
    Prediction* GetPredictionData_Client_Character(){return noData?nullptr:&prediction;}
    void SmoothClientPosition(float dt);
};
'''

CASES = r'''
int main(){
    using M=UTeamArenaCharacterMovement;
    for (int hz: {30,60,120,240,533,1000}) {
        const float dt=1.f/hz;
        for (float smoothing: {.025f,.05f}) {
            for (float z: {-64.f,-27.f,-4.f,4.f,27.f,64.f}) {
                M m;
                m.smoothSeconds=smoothing;
                auto& v=m.prediction.MeshTranslationOffset;
                v.Z=z;
                m.SmoothClientPosition(dt);
                assert(m.stock==0 && m.draws==1 && std::fabs(v.Z)<=12.f && v.Z*z>=0.f);
                if(hz>=60 && std::fabs(z)>20.f) assert(v.Z!=0.f);
                int frames=0;
                while(std::fabs(v.Z)>.01f){
                    const float old=std::fabs(v.Z);
                    m.SmoothClientPosition(dt);
                    assert(m.stock==0 && v.Z*z>=0.f && std::fabs(v.Z)<old);
                    ++frames; assert(frames<=int(std::ceil(.025*hz))+1);
                }
            }
        }
    }
    {
        M m;
        Vec& o=m.prediction.MeshTranslationOffset;
        o.X=3; o.Y=-6;
        m.SmoothClientPosition(.0125f);
        assert(o.X==1.5f && o.Y==-3.f && o.Z==12.f);
        m.pawn.rep.MovementBase=nullptr;
        m.SmoothClientPosition(.0125f);
        assert(m.stock==1 && m.draws==1);
    }
    for (int i=0;i<23;++i){
        M m;
        UPrimitiveComponent unrelated;
        CVarNCLiftSmoothing.value=1;
        switch(i){
            case 0: m.CharacterOwner=nullptr; break;
            case 1: m.pawn.Role=ROLE_AutonomousProxy;break;
            case 2: m.pawn.Role=ROLE_Authority;break;
            case 3: m.net=NM_ListenServer;break;
            case 4: m.NetworkSmoothingMode=ENetworkSmoothingMode::Replay;break;
            case 5: m.NetworkSmoothingMode=ENetworkSmoothingMode::Disabled;break;
            case 6: m.bJustTeleported=true;break;
            case 7: m.pawn.rep.MovementBase=nullptr;break;
            case 8: m.pawn.local.MovementBase=&unrelated;break;
            case 9: m.pawn.rep.relative=false;break;
            case 10: m.pawn.local.BoneName=99;break;
            case 11: m.deck.owner=&unrelated;break;
            case 12: m.lift.deck=&unrelated;break;
            case 13: m.deck.registered=false;break;
            case 14: m.ground=false;break;
            case 15: m.pawn.ragdoll=true;break;
            case 16: m.pawn.dead=true;break;
            case 17: m.pawn.bIsCrouched=true;break;
            case 18: m.bIsFloorSliding=true;break;
            case 19: m.prediction.MeshTranslationOffset.Z=96.f;break;
            case 20: m.prediction.MeshTranslationOffset.X=std::numeric_limits<float>::quiet_NaN();break;
            case 21: m.noData=true;break;
            case 22: CVarNCLiftSmoothing.value=0;break;
        }
        m.SmoothClientPosition(.01f);
        assert(m.draws==0 && m.stock==1);
    }
}
'''


class LiftSmoothingTests(unittest.TestCase):
    def test_remote_lift_mesh(self):
        compiler, env, msvc = find_compiler()
        source = (PLUGIN / "Source/Private/TeamArenaCharacterMovement.cpp").read_text(encoding="utf-8")
        gate = native_function(source, "static bool NCIsRemoteLiftRider(")
        smooth = native_function(source, "void UTeamArenaCharacterMovement::SmoothClientPosition(")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            cpp = folder / "ride.cpp"
            cpp.write_text("#include <initializer_list>\n" + ADAPTER + gate + "\n" + smooth + CASES, encoding="utf-8")
            exe = folder / ("ride.exe" if os.name == "nt" else "ride")
            if msvc:
                cmd = [compiler, "/nologo", "/EHsc", "/W4", "/WX", "/std:c++14", str(cpp), f"/Fe{exe}"]
            else:
                cmd = [compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)]
            subprocess.run(cmd, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
