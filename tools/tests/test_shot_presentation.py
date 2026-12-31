"""Exercise 329 presentation decisions and the real Flak ACK/arrival code without UE."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r"""
#include "NCShotPresentation.h"
#include <algorithm>
#include <cassert>
#include <limits>
#include <vector>

using int32 = int;
enum { NM_Client, ROLE_Authority };
struct AUTWeaponFix {};
struct AUTProjectile { virtual ~AUTProjectile() = default; };
struct Pool : std::vector<AUTProjectile*> {
    int RemoveSingle(AUTProjectile* p) {
        auto it = std::find(begin(), end(), p);
        if (it == end()) return 0;
        erase(it);
        return 1;
    }
};
struct AUTPlayerController { Pool FakeProjectiles; };
struct Pawn {
    AUTPlayerController* Controller;
    bool local = true;
    bool IsLocallyControlled() { return local; }
};
struct World {
    float seconds = .2f;
    float GetTimeSeconds() { return seconds; }
};
template<class T> struct Weak {
    T* p = nullptr;
    void Reset() { p = nullptr; }
    T* Get() const { return p; }
    void operator=(T* obj) { p = obj; }
};
template<class T> bool IsValid(T* p) { return p != nullptr; }
template<class T, class U> T* Cast(U* p) { return dynamic_cast<T*>(p); }
struct Debug { int GetValueOnGameThread() { return 0; } } CVarFlakShellPairDebug;
#define UE_LOG(...) ((void)0)
struct Super { static void BeginPlay() {} };
struct AUTPlusProj_FlakShell : AUTProjectile {
    int Role = 0, ShotId = 0, PredictionEvent = -1, type = 1;
    bool bHasSpawnedFully = true, bFakeClientProjectile = false;
    bool bExploded = false, bTearOff = false, killed = false, bAcknowledged = false;
    bool plausible = true;
    float CreationTime = 0.f;
    AUTWeaponFix* FiringWeapon = nullptr;
    Pawn* Instigator = nullptr;
    AUTProjectile* MyFakeProjectile = nullptr;
    AUTProjectile* MasterProjectile = nullptr;
    Weak<AUTWeaponFix> PredictionWeapon;
    Weak<AUTPlusProj_FlakShell> RejectedPrediction;
    World world;
    int GetClass() const { return type; }
    World* GetWorld() { return &world; }
    int GetNetMode() { return NM_Client; }
    bool IsPendingKillPending() { return killed; }
    void Destroy() { assert(bFakeClientProjectile && !MasterProjectile); killed = true; }
    // Geometry is tested separately with the real presentation policy below.
    void EvaluateFake(AUTProjectile*, bool* duplicate) const { *duplicate = plausible; }
    void BeginPlay();
    void RetireDuplicate();
    void MarkPrediction(AUTWeaponFix*, int32);
    void AcknowledgePrediction(AUTWeaponFix*, int32);
};
"""

CASES = r"""
struct Shot {
    AUTWeaponFix gun, other;
    AUTPlayerController pc;
    Pawn owner{&pc};
    AUTPlusProj_FlakShell real, fake;
    Shot() {
        fake.Instigator = real.Instigator = &owner;
        real.ShotId = 123;
        real.FiringWeapon = &gun;
        fake.bFakeClientProjectile = true;
        fake.MarkPrediction(&gun, 17);
        pc.FakeProjectiles.push_back(&fake);
    }
    void ack() { fake.AcknowledgePrediction(&gun, 17); }
    void verify() {
        assert(!real.killed && real.ShotId == 123 && !real.MyFakeProjectile);
        assert(fake.killed && pc.FakeProjectiles.empty());
    }
};
int main() {
    using namespace NCShotPresentation;
    for (float ms : {8.f, 25.f, 26.f, 50.f, 74.f, 99.f, 100.f, 101.f}) {
        float t = ms / 1000.f;
        assert(FreshTime(t, ms/1000., t, true) == (ms <= 100.f));
        assert(FreshTime(t, ms/1000., t, false) == (ms <= 25.f));
    }
    const float nan = std::numeric_limits<float>::quiet_NaN();
    assert(!FreshTime(.01f,.101,.01f,true));
    assert(!FreshTime(.01f,.051,.01f,false));
    assert(!FreshTime(.02f,.02,.01f,true));
    assert(!FreshTime(.01f,-.001,.01f,true));
    assert(!FreshTime(nan,.02,.02f,true));
    assert(!FreshTime(.01f,nan,.01f,true));
    assert(!FreshTime(.01f,.01,nan,true));
    assert(!FreshTime(0.f,0.,0.f,true));

    assert(PossibleDuplicate(.176f,1.f,.0128f,402.4f,86.9f));
    assert(PossibleDuplicate(.158f,1.f,.0169f,280.f,35.7f));
    assert(PossibleDuplicate(.158f,1.f,.0071f,275.2f,59.2f));
    assert(!PossibleDuplicate(.46f,1.f,0.f,300.f,0.f));
    assert(!PossibleDuplicate(.2f,.98f,0.f,300.f,0.f));
    assert(!PossibleDuplicate(.2f,1.f,-.16f,300.f,0.f));
    assert(!PossibleDuplicate(.2f,1.f,0.f,641.f,0.f));
    assert(!PossibleDuplicate(.2f,1.f,0.f,300.f,201.f));
    assert(!PossibleDuplicate(.2f,1.f,0.f,nan,0.f));
    assert(CorrectionTime(0.f)==0.f && CorrectionTime(161.f)==0.f);
    for (float size : {2.f, 50.f, 72.f, 120.f, 160.f}) {
        assert(CorrectionTime(size) <= .100f);
        assert(size / CorrectionTime(size) <= 1600.01f);
    }

    Shot early;
    early.ack();
    assert(!early.fake.killed);
    early.real.BeginPlay();
    early.verify();
    Shot late;
    late.real.BeginPlay();
    late.fake.AcknowledgePrediction(&late.other,17);
    late.fake.AcknowledgePrediction(&late.gun,18);
    late.real.RetireDuplicate();
    assert(!late.fake.killed);
    late.ack();
    late.real.RetireDuplicate();
    late.verify();
    for (int i=0; i<13; ++i) {
        Shot s;
        auto other = s.fake;
        switch (i) {
            case 0: s.real.Role = ROLE_Authority; break;
            case 1: s.owner.local = false; break;
            case 2: s.real.ShotId = 0; break;
            case 3: s.real.FiringWeapon = &s.other; break;
            case 4: s.fake.type++; break;
            case 5: s.fake.MasterProjectile = &s.real; break;
            case 6: s.real.MyFakeProjectile = &s.fake; break;
            case 7: s.pc.FakeProjectiles.push_back(&other); break;
            case 8: s.real.plausible = false; break;
            case 9: s.real.world.seconds = .51f; break;
            case 10: s.fake.bExploded = true; break;
            case 11: s.real.bTearOff = true; break;
            case 12: s.fake.Instigator = nullptr; break;
        }
        s.ack();
        s.real.BeginPlay();
        assert(!s.real.killed && !s.fake.killed && !other.killed);
    }
    Shot transition;
    transition.real.BeginPlay();
    transition.ack();
    transition.fake.MasterProjectile=&transition.real;
    transition.real.RetireDuplicate();
    assert(!transition.fake.killed);
}
"""


class ShotPresentationTests(unittest.TestCase):
    def test_firing_time_history_offer_checks_both_raw_and_transmitted_angle(self):
        weapon = (PLUGIN / "Source/Private/UTWeaponFix.cpp").read_text(encoding="utf-8-sig")
        check = native_function(weapon, "static bool NCFrameAxisFits(")
        self.run_native(r"""
#include "../Public/NCFireAnchorPolicy.h"
#include <cassert>
struct FRotator {
    static unsigned short CompressAxisToShort(float a) {
        return static_cast<unsigned short>(int(std::floor(a * 65536.f / 360.f + .5f)) & 65535);
    }
    static float DecompressAxisFromShort(unsigned short a) { return a * 360.f / 65536.f; }
};
struct FMath {
    static float Abs(float a) { return std::fabs(a); }
    static float FindDeltaAngleDegrees(float a, float b) {
        const float d = b - a;
        return d > 180.f ? d - 360.f : d < -180.f ? d + 360.f : d;
    }
};
""" + check + r"""
int main() {
    assert(NCFrameAxisFits(0.f, 0.f));
    assert(NCFrameAxisFits(2.f, 0.f));
    assert(NCFrameAxisFits(-2.f, 0.f));
    assert(NCFrameAxisFits(359.f, 0.f));
    assert(NCFrameAxisFits(-179.5f, 179.5f));
    // Raw aim outside the limit, rounded aim inside.
    assert(!NCFrameAxisFits(2.001f, 0.f));
    // Raw aim inside the limit, rounded aim outside.
    assert(!NCFrameAxisFits(2.00249f, .0025f));
    assert(!NCFrameAxisFits(-2.00249f, -.0025f));
    assert(!NCFrameAxisFits(-175.f, 180.f));
}
""")

    def test_aim_freshness_and_duplicate_lifecycle(self):
        src = PLUGIN / "Source/Private"
        shell = (src / "UTPlusProj_FlakShell.cpp").read_text(encoding="utf-8-sig")
        methods = [native_function(shell, "void AUTPlusProj_FlakShell::" + fn + "(")
                   for fn in ("MarkPrediction", "AcknowledgePrediction", "BeginPlay", "RetireDuplicate")]
        self.run_native("\n".join([ADAPTER, *methods, CASES]))

    @staticmethod
    def run_native(program):
        compiler, env, msvc = find_compiler()
        src = PLUGIN / "Source/Private"
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            cpp = folder / "presentation.cpp"
            cpp.write_text(program, encoding="utf-8")
            exe = folder / ("presentation.exe" if os.name == "nt" else "presentation")
            if msvc:
                cmd = [compiler, "/nologo", "/EHsc", "/W4", "/WX", "/std:c++14",
                       f"/I{src}", str(cpp), f"/Fe{exe}"]
            else:
                cmd = [compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror",
                       f"-I{src}", str(cpp), "-o", str(exe)]
            subprocess.run(cmd, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
