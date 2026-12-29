"""Run the two safety predicates in NCKillcamAudioGuard.cpp without a game install."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r'''
#include <cassert>
#include <vector>
enum class EWorldType { Game, Other };
enum { INDEX_NONE=-1, NM_Client, NM_Standalone };
struct Driver { bool recording=true; bool IsRecording() const {return recording;} };
struct UWorld {
    Driver* DemoNetDriver;
    int net=NM_Client;
    int GetNetMode() const {return net;}
};
struct FWorldContext {
    UWorld* world;
    int PIEInstance;
    int OwningGameInstance=1;
    EWorldType WorldType=EWorldType::Game;
    UWorld* World() const {return world;}
};
struct Engine {
    std::vector<FWorldContext> contexts;
    const auto& GetWorldContexts() const {return contexts;}
} engine;
Engine* GEngine=&engine;
struct FAudioDevice {} audio, other;
enum class EDelegateInstanceType { RawMethod, Other };
struct FDelegate {
    int handle=0;
    bool IsBound() const {return handle!=0;}
    int GetHandle() const {return handle;}
};
struct IDelegateInstance {
    int handle;
    const FAudioDevice* owner;
    EDelegateInstanceType type=EDelegateInstanceType::RawMethod;
    bool HasSameObject(const void* device) const {return owner==device;}
    int GetHandle() const {return handle;}
    auto GetType() const {return type;}
    void CreateCopy(FDelegate& out) const {out.handle=handle;}
};
using TDelegateInstanceInterface=IDelegateInstance;
using FDelegateBase=IDelegateInstance*;
const int WorldHandle=100;
'''

EVENT = r'''
struct Snapshot {
    std::vector<FDelegateBase> list;
    const auto& GetInvocationList() const {return list;}
    IDelegateInstance* GetDelegateInstanceProtectedHelper(FDelegateBase e) const {return e;}
    bool ready() const { FDelegate d; return CopyPendingDeviceCall(&audio,d) && d.handle==7; }
'''

CASES = r'''
};
int main(){
    Driver driver;
    UWorld game{&driver};
    auto& c=engine.contexts;
    c={{&game,INDEX_NONE},{nullptr,1}};
    assert(IsCreatingReplay());
    c[1].world=&game; assert(!IsCreatingReplay()); c[1].world=nullptr;
    c[1].PIEInstance=0; assert(!IsCreatingReplay()); c[1].PIEInstance=2;
    c[1].OwningGameInstance=2; assert(!IsCreatingReplay()); c[1].OwningGameInstance=1;
    for (auto& context:c) {
        context.WorldType=EWorldType::Other; assert(!IsCreatingReplay());
        context.WorldType=EWorldType::Game;
        context.OwningGameInstance=0; assert(!IsCreatingReplay());
        context.OwningGameInstance=1;
    }
    game.net=NM_Standalone; assert(!IsCreatingReplay()); game.net=NM_Client;
    driver.recording=false; assert(!IsCreatingReplay()); driver.recording=true;
    game.DemoNetDriver=nullptr; assert(!IsCreatingReplay()); game.DemoNetDriver=&driver;
    assert(IsCreatingReplay());
    c.pop_back(); assert(!IsCreatingReplay());

    IDelegateInstance setup{7,&audio}, second{8,&audio}, foreign{9,&other}, guard{WorldHandle,nullptr};
    Snapshot event{{nullptr,&setup,&foreign,&guard}};
    assert(event.ready());
    event.list={&guard,&setup}; assert(!event.ready());
    event.list={&foreign,&guard}; assert(!event.ready());
    event.list={&setup}; assert(!event.ready());
    event.list={&setup,&second,&guard}; assert(!event.ready());
    event.list={&setup,&guard,&second}; assert(!event.ready());
    event.list={&setup,&guard}; setup.type=EDelegateInstanceType::Other; assert(!event.ready());
}
'''


class KillcamALTests(unittest.TestCase):
    def test_only_pending_replay_and_one_pending_device_callback(self):
        compiler, env, msvc = find_compiler()
        code = (PLUGIN / "Source/Private/NCKillcamAudioGuard.cpp").read_text(encoding="utf-8")
        replay = native_function(code, "static bool IsCreatingReplay(")
        binding = native_function(code, "bool CopyPendingDeviceCall(")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            source = folder / "replay.cpp"
            source.write_text(ADAPTER + replay + EVENT + binding + CASES, encoding="utf-8")
            exe = folder / ("replay.exe" if os.name == "nt" else "replay")
            if msvc:
                cmd = [compiler, "/nologo", "/EHsc", "/W4", "/WX", "/std:c++14", str(source), f"/Fe{exe}"]
            else:
                cmd = [compiler, "-std=c++14", "-Wall", "-Wextra", "-Werror", str(source), "-o", str(exe)]
            subprocess.run(cmd, cwd=folder, env=env, check=True, timeout=60)
            subprocess.run([str(exe)], cwd=folder, env=env, check=True, timeout=15)


if __name__ == "__main__":
    unittest.main()
