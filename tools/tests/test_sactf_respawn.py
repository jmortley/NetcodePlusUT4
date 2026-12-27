"""Execute the real saCTF respawn policy and stock countdown methods without UBT.

Checks mode isolation, Blueprint/mutator inheritance, repeated warmup deaths,
restart failure, warmup -> live -> death, overtime and server authority.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

try:
    from .test_wipeout_healing import PLUGIN, find_compiler, native_function
    from .test_sactf_pickup_opening import ADAPTER as PICKUP_ADAPTER
except ImportError:
    from test_wipeout_healing import PLUGIN, find_compiler, native_function
    from test_sactf_pickup_opening import ADAPTER as PICKUP_ADAPTER


ADAPTER = PICKUP_ADAPTER.replace('struct UWorld : UObject {',
    'struct AUTGameState;\nstruct UWorld : UObject {\n'
    '    AUTGameState* GameState=nullptr;\n'
    '    template<class T> T* GetGameState() { return static_cast<T*>(GameState); }')
if 'struct FFloatProperty' in ADAPTER:
    ADAPTER += '\nusing UFloatProperty = FFloatProperty;\n#define FindField FindFProperty\n'
ADAPTER += r'''
#define UE_LOG(...)
struct FMath {
    template<class T> static T Max(T a,T b) { return std::max(a,b); }
};
namespace NCPlusReflection {
    template<class T> T* FindCachedProperty(UObject* o,const TCHAR* n) {
        return o ? FindField<T>(o->GetClass(),n) : nullptr;
    }
}
struct APlayerState : UObject {};
struct AUTPlayerState : APlayerState {
    UWorld* World;
    float& RespawnWaitTime=Floats["RespawnWaitTime"];
    float RespawnTime=0.f,ForceRespawnTime=0.f;
    int NetUpdates=0;
    explicit AUTPlayerState(UWorld& w) : World(&w) {}
    UWorld* GetWorld() { return World; }
    void OnRespawnWaitReceived();
    void OnDeathsReceived();
    void ForceNetUpdate() { ++NetUpdates; }
};
struct AUTGameState : UObject {
    std::vector<APlayerState*> PlayerArray;
    float RespawnWaitTime=2.f,ForceRespawnTime=5.f;
    int NetUpdates=0;
    void SetRespawnWaitTime(float f) { RespawnWaitTime=f; }
    float GetRespawnWaitTimeFor(AUTPlayerState*);
    void ForceNetUpdate() { ++NetUpdates; }
};
struct AGameSession { int MaxPlayers=10; };
struct AController {
    APlayerState* PlayerState;
    bool Pawn=false;
    bool GetPawn() const { return Pawn; }
};
struct APawn {};
struct UDamageType {};
template<class T> using TSubclassOf=T*;
namespace MatchState { enum Value { WaitingToStart, InProgress, InOvertime }; }
struct FStockCTF : AUTGameMode {
    MatchState::Value State=MatchState::WaitingToStart;
    MatchState::Value GetMatchState() const { return State; }
    bool bIsInstagib=false,SpawnOK=true;
    int Kills=0,Restarts=0;
    void Killed(AController*, AController* dead, APawn*, UDamageType*) {
        ++Kills;
        if(!dead) return;
        dead->Pawn=false;
        auto ps=Cast<AUTPlayerState>(dead->PlayerState);
        if(!ps) return;
        if(State==MatchState::WaitingToStart) {
            ps->RespawnWaitTime=bIsInstagib ? 1.f : 2.f;
            ps->OnRespawnWaitReceived();
        } else ps->OnDeathsReceived();
    }
    void RestartPlayer(AController* player) {
        ++Restarts;
        if(player) player->Pawn=SpawnOK;
    }
};
struct ANCPlusCTFGameMode : FStockCTF {
    using Super=FStockCTF;
    AUTGameState* CTFGameState=nullptr;
    AGameSession* GameSession=nullptr;
    int CTFSmallGameMaxPlayers=2;
    float CTFRespawnWait=1.5f,CTFRespawnWaitSmall=1.f,RespawnWaitTime=2.f;
    void InitWarmup();
    void Killed(AController*,AController*,APawn*,TSubclassOf<UDamageType>);
    void RestartPlayer(AController*);
    void UpdateSACTFWarmupWait(AController*,bool);
    void ApplyRegulationRespawnWait();
};
'''

CASES = r'''
void Check(bool b,const char* message) { if(!b) { std::cerr<<message<<"\n";std::exit(1); } }
struct Fixture {
    UWorld World;
    UClass SA{"/Game/Blueprints/Netcode/SACTF+.SACTF+_C"};
    UClass CT{"/Game/Blueprints/Netcode/NCPlusCTF.NCPlusCTF_C"};
    UClass IC{"/Game/Blueprints/Netcode/InstagibCTF.InstagibCTF_C"};
    UClass Mut{"/Game/Blueprints/Netcode/MutSaCTF.MutSaCTF_C"};
    UClass DerivedSA{"/Game/CustomSA",&SA},DerivedMut{"/Game/CustomMut",&Mut};
    ANCPlusCTFGameMode Game;
    AUTGameState State;
    AGameSession Session;
    AUTPlayerState Warm{World},Fresh{World};
    APlayerState Foreign;
    UObject OtherMutator,SaMutator;
    Fixture() {
        World.GameState=&State;Game.World=&World;Game.Class=&SA;
        Game.CTFGameState=&State;Game.GameSession=&Session;
        State.PlayerArray={&Warm,&Fresh,&Foreign,nullptr};
        Warm.RespawnWaitTime=2.f;Warm.OnRespawnWaitReceived();
        SaMutator.Class=&DerivedMut;OtherMutator.Class=&CT;
    }
};
int main() {
    for(int variant:{0,1,2}) {
        Fixture f;
        if(variant==1) f.Game.Class=&f.DerivedSA;
        if(variant==2) { f.Game.Class=&f.CT;f.Game.Objects["BaseMutator"]=&f.SaMutator; }
        f.Game.RespawnWaitTime=4.f; // Simulate an earlier URL override.
        f.Game.InitWarmup();
        AController pc{&f.Fresh,true};
        Check(f.State.RespawnWaitTime==1.f,"saCTF warmup must publish 1s before first death");
        for(int i=1;i<=2;++i) {
            f.Game.Killed(nullptr,&pc,nullptr,nullptr);
            Check(f.Game.Kills==i && f.State.GetRespawnWaitTimeFor(&f.Fresh)==1.f,
                "controller freeze must see the corrected delay after Super::Killed");
            Check(f.Fresh.RespawnTime==1.f && f.Fresh.ForceRespawnTime==6.f &&
                  f.Fresh.RespawnWaitTime==1.f && f.Fresh.NetUpdates==2*i-1,
                  "server countdown, forced wait and owning client notification");
            f.Game.SpawnOK=false;f.Game.RestartPlayer(&pc);
            Check(f.Fresh.RespawnWaitTime==1.f && !pc.Pawn,"failed restart must retain the wait");
            f.Fresh.RespawnTime=0.f;
            f.Game.SpawnOK=true;f.Game.RestartPlayer(&pc);
            Check(pc.Pawn && f.Fresh.RespawnWaitTime==0.f && f.Fresh.RespawnTime==0.f &&
                  f.Fresh.NetUpdates==2*i,"successful restart rearms next warmup death");
        }
        f.Game.Killed(nullptr,&pc,nullptr,nullptr);
        f.Game.State=MatchState::InProgress;
        f.Game.ApplyRegulationRespawnWait();
        Check(f.Fresh.RespawnWaitTime==0.f && f.Fresh.RespawnTime==1.f,"start during warmup death");
        f.Game.State=MatchState::InOvertime;
        f.State.RespawnWaitTime=2.5f;
        f.Game.Killed(nullptr,&pc,nullptr,nullptr);
        Check(f.Fresh.RespawnTime==2.5f && f.Fresh.RespawnWaitTime==0.f,"preserve overtime");
    }
    for(int mode:{0,1,2}) {
        Fixture f;
        f.Game.Class=mode==0?&f.CT:mode==1?&f.IC:&f.SA;
        f.Game.bIsInstagib=mode==1; f.Game.Authority=mode!=2;
        f.Game.RespawnWaitTime=3.f;
        f.Game.InitWarmup();
        AController pc{&f.Fresh,true};
        f.Game.Killed(nullptr,&pc,nullptr,nullptr);
        f.Game.RestartPlayer(&pc);
        Check(f.State.RespawnWaitTime==3.f && f.Fresh.RespawnWaitTime==(mode==1?1.f:2.f)
              && f.Fresh.NetUpdates==0,"other modes and non-authority keep stock behavior");
    }
    for(int capacity:{2,4,10,32}) {
        Fixture f;f.Session.MaxPlayers=capacity;
        f.Game.CTFRespawnWait=4.5f;f.Game.CTFRespawnWaitSmall=3.f;
        Check(f.Warm.RespawnTime==2.f,"fixture must reproduce stock warmup delay");
        f.Game.ApplyRegulationRespawnWait();
        Check(f.Game.RespawnWaitTime==1.f && f.State.RespawnWaitTime==1.f,
            "saCTF must override match-size and configured regulation delay");
        Check(f.Warm.RespawnWaitTime==0.f && f.Warm.RespawnTime==1.f && f.Warm.ForceRespawnTime==6.f,
            "warmup floor and current countdown must use live timing");
        Check(f.Warm.NetUpdates==1 && f.State.NetUpdates==1,"changed timing must request replication");
        Check(f.Fresh.RespawnWaitTime==0.f && f.Fresh.NetUpdates==0,"fresh players must stay unchanged");
        f.Warm.OnDeathsReceived();f.Fresh.OnDeathsReceived();
        Check(f.Warm.RespawnTime==1.f && f.Fresh.RespawnTime==1.f,"next death must allow both players at 1s");
        f.State.SetRespawnWaitTime(2.5f);f.Warm.OnDeathsReceived();
        Check(f.Warm.RespawnTime==2.5f,"overtime must retain its existing ability to raise the delay");
    }
    for(bool instagib:{false,true}) for(int capacity:{2,4,10}) {
        Fixture f;f.Game.Class=instagib ? &f.IC : &f.CT;f.Game.bIsInstagib=instagib;f.Session.MaxPlayers=capacity;
        f.Game.CTFRespawnWaitSmall=.75f;f.Game.CTFRespawnWait=1.75f;
        f.Game.ApplyRegulationRespawnWait();
        const float expected=instagib ? 1.f : (capacity<=2 ? .75f : 1.75f);
        Check(f.Game.RespawnWaitTime==expected && f.State.RespawnWaitTime==expected,
            "iCTF must use 1s while ordinary CTF retains its configured waits");
        Check(f.Warm.RespawnWaitTime==(instagib ? 0.f : 2.f)
            && f.Warm.RespawnTime==(instagib ? 1.f : 2.f) && f.Warm.NetUpdates==(instagib ? 1 : 0),
            "iCTF must clear warmup delays while ordinary CTF leaves them untouched");
        f.Warm.OnDeathsReceived();
        Check(f.Warm.RespawnTime==(instagib ? 1.f : 2.f),"iCTF next death retained warmup floor");
    }
    {
        Fixture f;f.Game.Class=&f.DerivedSA;f.Game.ApplyRegulationRespawnWait();
        Check(f.State.RespawnWaitTime==1.f && f.Warm.RespawnWaitTime==0.f,"derived saCTF BP not recognized");
    }
    {
        Fixture f;f.Game.Class=&f.CT;
        f.Game.Objects["BaseMutator"]=&f.OtherMutator;f.OtherMutator.Objects["NextMutator"]=&f.SaMutator;
        f.Game.ApplyRegulationRespawnWait();
        Check(f.State.RespawnWaitTime==1.f && f.Warm.RespawnWaitTime==0.f,"derived saCTF mutator in chain not recognized");
    }
    {
        Fixture f;f.Game.Authority=false;f.Game.ApplyRegulationRespawnWait();
        Check(f.State.RespawnWaitTime==2.f && f.Warm.RespawnWaitTime==2.f && f.State.NetUpdates==0,
            "non-authority call changed timing");
    }
    {
        Fixture f;f.Game.GameSession=nullptr;f.Game.ApplyRegulationRespawnWait();
        Check(f.State.RespawnWaitTime==1.f,"saCTF without a session must still use 1s");
    }
    {
        Fixture f;f.Game.Class=&f.CT;f.Game.GameSession=nullptr;f.Game.ApplyRegulationRespawnWait();
        Check(f.State.RespawnWaitTime==1.5f,"other modes' absent-session fallback changed");
    }
    {
        Fixture f;f.Game.CTFGameState=nullptr;f.Game.ApplyRegulationRespawnWait();
        Check(f.Game.RespawnWaitTime==1.f,"absent game state must not crash or skip mode timing");
    }
    Check(!NCSACTFPickupOpening::IsSACTF(nullptr),"null game classified as saCTF");
    std::cout<<"saCTF respawn scenarios passed\n";
}
'''


class SACTFRespawnTests(unittest.TestCase):
    def test_production_policy_and_stock_countdown(self):
        compiler, env, msvc = find_compiler()
        pickup = (PLUGIN / 'Source/Private/NCSACTFPickupOpening.cpp').read_text()
        mode = (PLUGIN / 'Source/Private/NCPlusCTFGameMode.cpp').read_text()
        stock = PLUGIN.parents[1] / 'Source/UnrealTournament/Private'
        ps = (stock / 'UTPlayerState.cpp').read_text()
        gs = (stock / 'UTGameState.cpp').read_text()
        init = native_function(mode, 'void ANCPlusCTFGameMode::InitGame(')
        warm = native_function(init, 'if (NCSACTFPickupOpening::IsSACTF(this))')
        self.assertLess(init.index('Super::InitGame('), init.index(warm))
        # Use the production restart guard and post-spawn callback, omitting only diagnostics.
        restart = native_function(mode, 'void ANCPlusCTFGameMode::RestartPlayer(')
        restart = restart.split('// Optional spawn diagnostics')[0] + '}'
        code = '\n'.join([
            native_function(pickup, 'bool HasClassPath('),
            native_function(pickup, 'UObject* ReadObject('),
            native_function(pickup, 'bool NCSACTFPickupOpening::IsSACTF('),
            native_function(gs, 'float AUTGameState::GetRespawnWaitTimeFor('),
            native_function(ps, 'void AUTPlayerState::OnRespawnWaitReceived()'),
            native_function(ps, 'void AUTPlayerState::OnDeathsReceived()'),
            'void ANCPlusCTFGameMode::InitWarmup() {' + warm +
            ' CTFGameState->SetRespawnWaitTime(RespawnWaitTime); }',
            native_function(mode, 'void ANCPlusCTFGameMode::UpdateSACTFWarmupWait('),
            native_function(mode, 'void ANCPlusCTFGameMode::Killed('),
            restart,
            native_function(mode, 'void ANCPlusCTFGameMode::ApplyRegulationRespawnWait()'),
        ])
        with tempfile.TemporaryDirectory(prefix='sactf-respawn-') as temp:
            path = Path(temp)
            cpp, exe = path / 'test.cpp', path / ('test.exe' if os.name == 'nt' else 'test')
            cpp.write_text(ADAPTER + code + CASES)
            cmd = ([compiler, '/nologo', '/EHsc', '/std:c++14', str(cpp), f'/Fe:{exe}'] if msvc else
                   [compiler, '-std=c++14', '-Wall', '-Wextra', str(cpp), '-o', str(exe)])
            result = subprocess.run(cmd, cwd=path, env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], cwd=path, capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_policy_runs_once_after_first_live_reset(self):
        source = (PLUGIN / 'Source/Private/NCPlusCTFGameMode.cpp').read_text()
        start = native_function(source, 'void ANCPlusCTFGameMode::HandleMatchHasStarted()')
        first_live = native_function(start, 'if (HasAuthority() && !RatingSystem.IsValid())')
        call = 'ApplyRegulationRespawnWait();'
        self.assertEqual(source.count(call), 1)
        self.assertIn(call, first_live)
        self.assertLess(start.index('Super::HandleMatchHasStarted();'), start.index(call))
        self.assertLess(first_live.index('RatingSystem = MakeUnique'), first_live.index(call))


if __name__ == '__main__':
    unittest.main()
