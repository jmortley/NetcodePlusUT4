"""Compile and exercise the actual lift synchronization decision with a minimal UE adapter."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r"""
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace FMath {
    template<class T> T Abs(T x) {return std::fabs(x);}
    template<class T> T Square(T x) {return x*x;}
    template<class T> T Clamp(T x, T lo, T hi) {return std::min(hi,std::max(lo,x));}
    template<class T> T Max(T a,T b) {return std::max(a,b);}
    template<class T> T Min(T a,T b) {return std::min(a,b);}
    template<class T> bool IsFinite(T x) {return std::isfinite(x);}
}
struct FVector {
    float X,Y,Z;
    FVector(float x=0, float y=0, float z=0): X(x),Y(y),Z(z) {}
    static const FVector ZeroVector;
    FVector operator-(FVector b) const {return {X-b.X,Y-b.Y,Z-b.Z};}
    float SizeSquared2D() const {return X*X+Y*Y;}
    bool ContainsNaN() const {return !std::isfinite(X)||!std::isfinite(Y)||!std::isfinite(Z);}
};
const FVector FVector::ZeroVector{};
"""


CASES = r"""
using NCLiftSync::FLiftRequest;

FLiftRequest request(bool up=true, float dt=1.f/120.f) {
    // DM-Outpost23, Generic_Lift3. Use the mesh pivot, not its bounding-box center.
    FLiftRequest r{};
    r.Start=FVector(9062.5f,-10937.5f,up ? -315.f : 362.4988f);
    r.Here=r.Start;
    r.Target=FVector(r.Start.X,r.Start.Y,up ? 362.4988f : -315.f);
    r.Length=1.f;
    r.Position=up ? r.Length : 0.f;
    r.DeltaTime=dt;
    return r;
}

void recovery() {
    // The rider missed the upper stop by 1.98 uu when the timeline stopped.
    // Preserve this small correction and a whole-lift return alike.
    FLiftRequest r=request();
    r.Start.Z=r.Here.Z=360.5182f;
    CHECK(std::fabs(r.Step()-1.9806f)<.001f);
    r=request(false);
    r.Start.Z=r.Here.Z=355.6207f;
    CHECK(std::fabs(r.Step()+10.f)<.001f);
    // A failed sweep keeps the same origin. Never bank a larger correction
    // while obstructed. Once clear, converge without one large jump.
    r=request();
    r.Start.Z=r.Here.Z=311.2368f;
    for (int i=0; i<40; ++i) CHECK(std::fabs(r.Step()-10.f)<.001f);
    for (int i=0; i<5; ++i) r.Here.Z+=r.Step();
    CHECK(std::fabs(r.Step()-1.262f)<.001f);
    r.Here.Z+=r.Step();
    CHECK(r.Step()==0.f);
    for (bool up : {false,true}) {
        for (int hz : {15,30,60,120,240,533,1000}) {
            r=request(up,1.f/hz);
            const float limit=std::min(32.f,1200.f*r.DeltaTime);
            CHECK(std::fabs(r.Step())==limit);
            int count=0;
            while (std::fabs(r.Target.Z-r.Here.Z)>.01f) {
                const float before=r.Target.Z-r.Here.Z;
                const float step=r.Step();
                CHECK(std::isfinite(step) && step*before>0.f);
                CHECK(std::fabs(step)<=limit && std::fabs(step)<=std::fabs(before));
                r.Here.Z+=step;
                CHECK(++count<=hz*2);
            }
            CHECK(r.Step()==0.f);
        }
        r=request(up);
        r.Target.Z=r.Here.Z+(up ? .005f : -.005f);
        CHECK(r.Step()==0.f);
        r.Target.Z=r.Here.Z+(up ? .02f : -.02f);
        CHECK(std::fabs(r.Step())>.01f);
    }
}

void replayGates() {
    for (bool up : {false,true}) {
        FLiftRequest r=request(up);
        r.Position=up ? .99995f : .00005f;
        CHECK(r.Step()!=0.f);
        r.Position=up ? .9998f : .0002f;
        CHECK(r.Step()==0.f);
        r.Position=.5f;
        CHECK(r.Step()==0.f);
        r.Position=up ? 1.1f : -.1f;
        CHECK(r.Step()==0.f);
        r=request(up);
        r.bPlaying=true;
        CHECK(r.Step()==0.f);
        r.bPlaying=false;
        r.bLooping=true;
        CHECK(r.Step()==0.f);
        r=request(up);
        r.Length=2.f;
        r.Position=up ? 2.f : 0.f;
        CHECK(r.Step()!=0.f);
        r.Position=1.f;
        CHECK(r.Step()==0.f);
        r=request(up);
        r.Here.Z=r.Start.Z+(up ? -2.f : 2.f);
        CHECK(r.Step()==0.f);
        r.Here.Z=r.Target.Z+(up ? 2.f : -2.f);
        CHECK(r.Step()==0.f);
        r=request(up);
        r.Start.X+=.06f;
        r.Target.Y-=.06f;
        CHECK(r.Step()!=0.f);
    }
    for (float bad : {0.f,-.1f}) {
        FLiftRequest r=request();
        r.DeltaTime=bad;
        CHECK(r.Step()==0.f);
        r=request();
        r.Position=0.f;
        r.Length=bad;
        CHECK(r.Step()==0.f);
    }
    FLiftRequest r=request();
    r.Start=r.Target=FVector::ZeroVector; // uninitialized command before the first lift tick
    CHECK(r.Step()==0.f);
    r=request();
    r.Start.X+=.2f;
    CHECK(r.Step()==0.f);
    r=request();
    r.Start.Y-=.2f;
    CHECK(r.Step()==0.f);
    r=request();
    r.Target.X-=.2f;
    CHECK(r.Step()==0.f);
    r=request();
    r.Target.Y+=.2f;
    CHECK(r.Step()==0.f);
    r=request();
    r.Start.X+=.08f;
    r.Start.Y+=.08f;
    CHECK(r.Step()==0.f);
    r=request();
    r.Target.X+=.08f;
    r.Target.Y+=.08f;
    CHECK(r.Step()==0.f);
}

void ledgeContact() {
    // Observed remote capsule on the ledge of Outpost23.
    const FVector ext(249.871f,249.871f,17.636f);
    auto edge = [&](float x,float y,float z) {
        return FLiftRequest::Overhang(FVector(x,y,z),ext,39.99f,107.99f);
    };
    CHECK(edge(259.99f,0.f,113.3325f));
    CHECK(edge(-259.99f,0.f,77.5012f));
    CHECK(edge(0.f,-259.99f,113.f));
    CHECK(!edge(249.871f,0.f,113.f));
    CHECK(!edge(0.f,0.f,113.f));
    CHECK(!edge(300.f,0.f,113.f));
    CHECK(!edge(280.f,280.f,113.f));
    CHECK(!edge(260.f,0.f,-113.f));
    CHECK(!edge(260.f,0.f,55.f));
    CHECK(!edge(260.f,0.f,279.f));
    CHECK(!edge(std::numeric_limits<float>::quiet_NaN(),0.f,113.f));
    CHECK(!FLiftRequest::Overhang(FVector(260.f,0.f,113.f),ext,44.f,39.f));
    for (bool up : {false,true}) {
        auto r=request(up);
        r.bPlaying=true;
        r.Position=.5f;
        CHECK(r.Step()==0.f);
        CHECK(std::fabs(r.Step(true)-(up ? 10.f : -10.f))<.0001f);
        r.bPlaying=false;
        CHECK(r.Step(true)==0.f);
        r.bPlaying=true;
        r.bLooping=true;
        CHECK(r.Step(true)==0.f);
        r.bLooping=false;
        r.Position=1.01f;
        CHECK(r.Step(true)==0.f);
        r.Position=.5f;
        r.Target.X+=1.f;
        CHECK(r.Step(true)==0.f);
    }
}

void invalidValues() {
    const float inf=std::numeric_limits<float>::infinity();
    for (float invalid : {inf,-inf,std::numeric_limits<float>::quiet_NaN()}) {
        FLiftRequest r=request();
        for (float* field : {&r.Start.X,&r.Start.Y,&r.Start.Z,&r.Here.X,&r.Here.Y,&r.Here.Z,
                            &r.Target.X,&r.Target.Y,&r.Target.Z,&r.Length,&r.Position,&r.DeltaTime}) {
            const float backup=*field;
            *field=invalid;
            CHECK(r.Step()==0.f);
            *field=backup;
        }
    }
}

int main() {
    recovery();
    replayGates();
    ledgeContact();
    invalidValues();
}
"""


def native_suite(source):
    request = native_function(source, "struct FLiftRequest")
    return "\n".join((ADAPTER, "namespace NCLiftSync {", request + ";", "}", CASES))


class LiftSyncTests(unittest.TestCase):
    def test_native_lift_sync(self):
        compiler, env, msvc = find_compiler()
        source = (PLUGIN / "Source/Private/NCLiftSync.inl").read_text(encoding="utf-8-sig")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            cpp = folder / "sync.cpp"
            cpp.write_text(native_suite(source), encoding="utf-8")
            exe = folder / ("sync.exe" if os.name == "nt" else "sync")
            if msvc:
                cmd = [compiler, "/nologo", "/EHsc", "/W4", "/WX", "/std:c++14", str(cpp), f"/Fe{exe}"]
            else:
                cmd = [compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)]
            subprocess.run(cmd, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
