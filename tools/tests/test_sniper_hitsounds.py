"""Compile the actual hitscan cue policy and check what reaches local prediction.

This covers the client decision before a server sound arrives. Damage validation,
network delivery and the audio device are outside the adapter.
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r'''
#include <cassert>
using int32 = int;
using uint8 = unsigned char;
constexpr int INDEX_NONE = -1;
struct FMath { static int TruncToInt(float f) { return int(f); } };
struct Owner { float DamageScaling = 1.f; };
struct Offset { bool head; bool IsZero() const { return !head; } };
struct Sounds {
    int calls = 0, damage = 0;
    bool friendly = false;
    void PlayClientPredictedHitsound(int d, bool f) { ++calls; damage = d; friendly = f; }
};
struct AUTWeaponFix {
    struct Info {
        int Damage = 70;
        bool IsValidIndex(uint8 i) const { return i == 0; }
        const Info& operator[](uint8) const { return *this; }
    } InstantHitInfo;
    virtual ~AUTWeaponFix() = default;
    virtual int32 GetPredictedHitsoundDamage(uint8, bool);
    void Predict(Offset ClientHeadOffset, Owner* UTOwner, bool bFriendlyTarget, Sounds* HitsoundsMut) {
        const uint8 CurrentFireMode = 0;
        // CALLER
    }
};
struct AUTPlusSniper : AUTWeaponFix {
    using Super = AUTWeaponFix;
    int HeadshotDamage = 125;
    bool heads = true;
    bool CanHeadShot() const { return heads; }
    int32 GetPredictedHitsoundDamage(uint8, bool) override;
};
struct LightningGun : AUTPlusSniper {};
'''

CASES = r'''
int main() {
    AUTPlusSniper sniper;
    LightningGun lg;
    Owner owner;
    for (AUTPlusSniper* gun : { &sniper, static_cast<AUTPlusSniper*>(&lg) }) {
        Sounds audio;
        gun->Predict({true}, &owner, false, &audio);
        assert(audio.calls == 0);  // 125, 70, blocked or rejected all start silent
        gun->Predict({false}, &owner, false, &audio);
        assert(audio.calls == 1 && audio.damage == 70 && !audio.friendly);
        owner.DamageScaling = 2.f;
        gun->Predict({true}, &owner, false, &audio);
        assert(audio.calls == 1);
        gun->Predict({false}, &owner, false, &audio);
        assert(audio.calls == 2 && audio.damage == 140);
        owner.DamageScaling = 0.f;
        gun->Predict({true}, &owner, true, &audio);
        assert(audio.calls == 2);  // a deferred estimate must not turn into friendly zero
        gun->Predict({false}, &owner, true, &audio);
        assert(audio.calls == 3 && audio.friendly && audio.damage == 0);
        owner.DamageScaling = 1.f;
        gun->heads = false;
        gun->Predict({true}, &owner, false, &audio);
        assert(audio.calls == 4 && audio.damage == 70);
    }
    AUTWeaponFix other;
    other.InstantHitInfo.Damage = 45;
    Sounds audio;
    other.Predict({true}, &owner, false, &audio);
    assert(audio.calls == 1 && audio.damage == 45);
}
'''


class SniperHitsounds(unittest.TestCase):
    def test_only_sniper_head_claims_defer(self):
        compiler, env, msvc = find_compiler()
        private = PLUGIN / 'Source/Private'
        weapon = (private / 'UTWeaponFix.cpp').read_text(encoding='utf-8-sig')
        sniper = (private / 'UTPlusSniper.cpp').read_text(encoding='utf-8-sig')
        # Include the production guard and scaling, not just the virtual estimate.
        start = weapon.index('const bool bFriendlyTarget =', weapon.index('// Client-side hitsound prediction for hitscan'))
        end = weapon.index('\n\t\t\t}', start)
        caller = weapon[weapon.index('\n', start):end]
        src = '\n'.join([
            '#include <initializer_list>', ADAPTER.replace('// CALLER', caller),
            native_function(weapon, 'int32 AUTWeaponFix::GetPredictedHitsoundDamage'),
            native_function(sniper, 'int32 AUTPlusSniper::GetPredictedHitsoundDamage'), CASES])
        with tempfile.TemporaryDirectory(prefix='ncp-sniper-audio-') as folder:
            path = Path(folder) / 'cue.cpp'
            path.write_text(src, encoding='utf-8')
            exe = path.with_suffix('.exe' if os.name == 'nt' else '')
            args = (['/nologo', '/EHsc', '/std:c++14', str(path), '/Fe' + str(exe)]
                    if msvc else ['-std=c++14', str(path), '-o', str(exe)])
            subprocess.run([compiler] + args, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)
