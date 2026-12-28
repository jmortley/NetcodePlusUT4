"""Exercise the native camera guard with local and remote controller states."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r'''
#include <cassert>
#include <string>
#define TEXT(s) s
using FName = std::string;
enum { NAME_Inactive, NAME_Spectating };
namespace MatchState { enum { InProgress, RoundCooldown }; }
struct AUTCharacter {
    bool dead = false;
    bool IsDead() const { return dead; }
};
template<class T> T* Cast(AUTCharacter* target) { return static_cast<T*>(target); }
struct AUTPlayerState { bool bOnlySpectator = false, bOutOfLives = true; };
struct APlayerCameraManager { FName CameraStyle = "FreeCam"; };
struct AElimPlusGame { static int StaticClass() { return 1; } };
struct AUWipeoutGame { static int StaticClass() { return 2; } };
struct Mode {
    int base = 1;
    bool IsChildOf(int type) const { return base == type; }
};
struct AUTGameState {
    Mode mode;
    Mode* GameModeClass = &mode;
    int phase = MatchState::InProgress;
    bool sameTeam = true, lineup = false;
    bool OnSameTeam(void*, void*) const { return sameTeam; }
    bool IsLineUpActive() const { return lineup; }
    int GetMatchState() const { return phase; }
};
struct Demo { bool playing = false; bool IsPlaying() const { return playing; } };
struct UWorld {
    AUTGameState gs;
    Demo* DemoNetDriver = nullptr;
    template<class T> T* GetGameState() { return &gs; }
};
struct AUTPlayerController {
    UWorld world;
    AUTPlayerState ps;
    AUTCharacter target;
    APlayerCameraManager camera;
    AUTPlayerState* UTPlayerState = &ps;
    APlayerCameraManager* PlayerCameraManager = &camera;
    bool local = true, possessed = false, bPlayBehindView = true;
    int state = NAME_Inactive, resets = 0;
    UWorld* GetWorld() { return &world; }
    AUTCharacter* GetViewTarget() { return &target; }
    bool IsLocalPlayerController() const { return local; }
    bool GetPawn() const { return possessed; }
    bool IsInState(int s) const { return state == s; }
    void SetCameraMode(FName mode) { ++resets; camera.CameraStyle = mode; }
};
namespace NCPlusRoundSpectate {
    bool RestoreFirstPerson(AUTPlayerController*, const AUTCharacter* = nullptr);
}
'''


CASES = r'''
using NCPlusRoundSpectate::RestoreFirstPerson;
int main() {
    assert(!RestoreFirstPerson(nullptr));
    for (int mode : {1, 2}) {
        for (auto style : {"FreeCam", "ThirdPerson", "FreeCam_Default", "Fixed", "RallyCam", "PreRallyCam"}) {
            AUTPlayerController pc;
            pc.world.gs.mode.base = mode;
            pc.camera.CameraStyle = style;
            AUTCharacter outgoing;
            assert(!RestoreFirstPerson(&pc, &outgoing));
            assert(pc.resets == 0 && pc.bPlayBehindView);
            assert(RestoreFirstPerson(&pc, &pc.target));
            assert(pc.camera.CameraStyle == "Default" && !pc.bPlayBehindView);
            assert(!RestoreFirstPerson(&pc) && pc.resets == 1);
            pc.camera.CameraStyle = style;
            assert(RestoreFirstPerson(&pc) && pc.resets == 2);
        }
    }
    Demo demo;
    AUTPlayerController recording;
    recording.world.DemoNetDriver = &demo;
    assert(RestoreFirstPerson(&recording));
    for (int i = 0; i < 15; ++i) {
        AUTPlayerController pc;
        switch (i) {
            case 0: pc.local = false; break;
            case 1: pc.ps.bOnlySpectator = true; break;
            case 2: pc.ps.bOutOfLives = false; break;
            case 3: pc.possessed = true; break;
            case 4: pc.target.dead = true; break;
            case 5: pc.world.gs.lineup = true; break;
            case 6: pc.world.gs.phase = MatchState::RoundCooldown; break;
            case 7: pc.world.gs.mode.base = 3; break;
            case 8: pc.world.gs.GameModeClass = nullptr; break;
            case 9: pc.world.gs.sameTeam = false; break;
            case 10: demo.playing = true; pc.world.DemoNetDriver = &demo; break;
            case 11: pc.PlayerCameraManager = nullptr; break;
            case 12: pc.UTPlayerState = nullptr; break;
            case 13: pc.camera.CameraStyle = "Default"; break;
            case 14: pc.camera.CameraStyle = "FirstPerson"; break;
        }
        assert(!RestoreFirstPerson(&pc));
        assert(pc.resets == 0 && pc.bPlayBehindView);
    }
}
'''


class RoundFollowCameraTests(unittest.TestCase):
    def test_local_follow_and_exclusions(self):
        compiler, env, msvc = find_compiler()
        implementation = (PLUGIN / "Source/Private/NCPlusRoundSpectate.cpp").read_text(encoding="utf-8")
        guard = native_function(implementation, "bool NCPlusRoundSpectate::RestoreFirstPerson(")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            source = folder / "follow.cpp"
            source.write_text(ADAPTER + guard + CASES, encoding="utf-8")
            exe = folder / ("follow.exe" if os.name == "nt" else "follow")
            if msvc:
                cmd = [compiler, "/nologo", "/EHsc", "/W4", "/WX", "/std:c++14", str(source), f"/Fe{exe}"]
            else:
                cmd = [compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(exe)]
            subprocess.run(cmd, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
