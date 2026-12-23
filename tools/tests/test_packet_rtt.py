"""Exercise the actual NCP readout against simulated HUD and connection states."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_wipeout_healing import PLUGIN, find_compiler, native_function


ADAPTER = r'''
#include "NCFireAnchorPolicy.h"
#include <cassert>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>
#define TEXT(s) s
using int32 = int;
const int INDEX_NONE = -1;
using FName = std::string;
using FText = std::string;
struct FString : std::string {
    using std::string::string;
    static FString Printf(const char* fmt, int n) {
        char result[64];
        std::snprintf(result, sizeof(result), fmt, n);
        return result;
    }
};
namespace FMath {
    bool IsFinite(float v) { return std::isfinite(v); }
    int RoundToInt(float v) { return int(std::round(v)); }
}
enum { NM_Client, NM_Standalone, NM_ListenServer, USOCK_Open, USOCK_Closed };
struct UNetConnection {
    int State = USOCK_Open;
    bool InternalAck = false;
    float AvgLag = 9999.f, LastRecvAckTime = 9.9f;
    unsigned IP = 0x7f000001;
    int GetAddrAsInt() { return int(IP); }
    FString LowLevelGetRemoteAddress(bool port) {
        assert(!port); return IP == 0x7f000001 ? "127.0.0.1" : "127.0.0.2";
    }
};
struct UNetDriver { UNetConnection* ServerConnection = nullptr; double Time = 10.; };
struct Demo { bool IsPlaying() { return true; } };
struct UWorld {
    Demo* DemoNetDriver = nullptr;
    UNetDriver Driver;
    int Mode = NM_Client;
    int GetNetMode() { return Mode; }
    UNetDriver* GetNetDriver() { return &Driver; }
};
struct PC { bool bCinematicMode = false, bShowNetInfo = false; };
struct UFont {};
struct AUTHUD {
    bool bShowUTHUD = true, bShowHUD = true;
    PC* UTPlayerOwner = nullptr;
    UFont* TinyFont = nullptr;
    UFont* SmallFont = nullptr;
    UWorld World;
    UWorld* GetWorld() { return &World; }
};
struct UCanvas { float ClipX = 1920.f, ClipY = 1080.f; };
struct FVector2D {
    float X, Y;
    FVector2D(float x=0, float y=0):X(x),Y(y) {}
    FVector2D operator*(float s) const { return {X*s,Y*s}; }
};
struct FLinearColor {
    FLinearColor(float,float,float,float) {}
    static const FLinearColor Black;
};
const FLinearColor FLinearColor::Black(0,0,0,1);
struct FNCPlusHUDElement {
    bool bHidden = false;
    FLinearColor GetExtraColor(const char*, FLinearColor color) const { return color; }
};
struct FNCPlusHUDLayout {
    FNCPlusHUDElement* Element = nullptr;
    static FNCPlusHUDLayout& GetLive() { static FNCPlusHUDLayout l; return l; }
    FNCPlusHUDElement* Find(FName name) { assert(name=="packet_rtt"); return Element; }
};
namespace NCPlusHUDFonts {
    UFont* Resolve(FName, AUTHUD*, UFont* f) { return f; }
    float ResolveScale(FName) { return 1.f; }
}
namespace NCPlusHUDAliases { FVector2D GetStockOffset(FName) { return {16,230}; } }
float GetScale(FName) { return 1.f; }
float GetOpacity(FName) { return 1.f; }
FVector2D ResolveScreenPos(FName,UCanvas*,FVector2D) { return {50,60}; }
void ResolveStableText(UCanvas*, UFont*, const FString& s, float, float, FText& t, float& w, float& h) {
    t=s; w=160; h=20;
}
FText Drawn;
FVector2D Pos;
void DrawOutlinedText(UCanvas*,UFont*,FText text,float x,float y,float,FLinearColor,FLinearColor,float) {
    Drawn=text; Pos={x,y};
}
'''

ICMP_ADAPTER = r'''
#define PLATFORM_WINDOWS 1
#define UE_SERVER 0
#define WITH_EDITOR 0
using uint32 = unsigned;
using uint64 = unsigned long long;
double now = 0;
struct FPlatformTime { static double Seconds() { return now; } };
template <typename T> struct TWeakObjectPtr {
    T* p = nullptr;
    void operator=(T* v) { p=v; }
    bool IsValid() { return p!=nullptr; }
    T* Get() { return p; }
};
enum class EIcmpResponseStatus { Success, Timeout };
struct FIcmpEchoResult {
    EIcmpResponseStatus Status;
    FString ReplyFrom;
    float Time;
};
using Reply = std::function<void(FIcmpEchoResult)>;
std::vector<Reply> pending;
struct FIcmp {
    static void IcmpEcho(FString host,float timeout,Reply reply) {
        assert((host=="127.0.0.1" || host=="127.0.0.2") && timeout==1.f);
        pending.push_back(reply);
    }
};
'''

ICMP_CASES = r'''
    // No reply, invalid peer, offline world and stale ACKs leave packet display intact.
    assert(pending.size()==1);
    hud.bShowHUD=true; owner.bCinematicMode=false;
    auto success = [&](float value) {
        pending.back()({EIcmpResponseStatus::Success,"127.0.0.1",value});
    };
    auto timeout = [&]() {
        pending.back()({EIcmpResponseStatus::Timeout,"",-1.f});
    };
    success(.020f);
    assert(read(true)=="Ping (ICMP)  20 ms");
    owner.bShowNetInfo=true;
    assert(read(false)=="Packet RTT  20 ms");
    assert(read(true)=="Ping (ICMP)  20 ms");
    owner.bShowNetInfo=false; pin.bHidden=false;
    assert(read(false)=="Packet RTT  20 ms" && Pos.X==50);
    pin.bHidden=true;
    for(int n=0;n<1000;++n){ now=n*.002; assert(read(false).empty()); }
    assert(pending.size()==1);
    now=2; read(false); assert(pending.size()==2);
    success(.030f); assert(read(true)=="Ping (ICMP)  25 ms");
    now=4; read(false); success(.800f);
    assert(read(true)=="Ping (ICMP)  30 ms");
    now=6; read(false); success(.010f);
    now=8; read(false); success(.050f);
    assert(read(true)=="Ping (ICMP)  30 ms");
    now=10; read(false); success(.060f);
    assert(read(true)=="Ping (ICMP)  50 ms");
    now=12; read(false); timeout();
    now=14; read(false); timeout();
    assert(read(true)=="Ping (ICMP)  50 ms");
    now=15.01; assert(read(true)=="Packet RTT  20 ms");
    now=16; read(false); success(0.f);
    assert(read(true)=="Ping (ICMP)  0 ms");
    now=18; read(false); auto old=pending.back();
    next.AvgLag=.064f; next.LastRecvAckTime=13.f;
    hud.World.Driver.ServerConnection=&next;
    assert(read(true)=="Packet RTT  64 ms");
    old({EIcmpResponseStatus::Success,"127.0.0.1",.008f});
    assert(read(true)=="Packet RTT  64 ms");
    success(.033f); assert(read(true)=="Ping (ICMP)  33 ms");
    next.IP=0x7f000002;
    assert(read(true)=="Packet RTT  64 ms");
    success(.020f); assert(read(true)=="Packet RTT  64 ms"); // wrong host
    now=20; read(true);
    pending.back()({EIcmpResponseStatus::Success,"127.0.0.2",std::numeric_limits<float>::quiet_NaN()});
    assert(read(true)=="Packet RTT  64 ms");
    now=22; read(true);
    const auto issued=pending.size();
    now=25; read(true); assert(pending.size()==issued); // no duplicate in flight
    pending.back()({EIcmpResponseStatus::Success,"127.0.0.2",.007f}); // too late
    assert(read(true)=="Packet RTT  64 ms");
    next.IP=0; assert(read(true)=="Packet RTT  64 ms");
    next.IP=0xffffffff; assert(read(true)=="Packet RTT  64 ms");
    assert(pending.size()==issued+1);
    assert(conn.AvgLag==.020f && next.AvgLag==.064f);
'''

CASES = r'''
int main() {
    AUTHUD hud; UCanvas canvas; PC owner; UFont font; UNetConnection conn;
    hud.UTPlayerOwner=&owner; hud.TinyFont=&font;
    auto read = [&](bool scores) {
        Drawn.clear(); DrawPacketRTT(&hud,&canvas,scores); return Drawn;
    };
    assert(read(true).empty());
    hud.World.Driver.ServerConnection=&conn;
    assert(read(true)=="Packet RTT  --");
    conn.AvgLag=0.f;
    assert(read(true)=="Packet RTT  0 ms");
    conn.AvgLag=0.1318f;
    assert(read(true)=="Packet RTT  132 ms" && Pos.X==1744 && Pos.Y==12);
    assert(read(false).empty());
    owner.bShowNetInfo=true;
    assert(read(false)=="Packet RTT  132 ms" && Pos.Y==230);
    owner.bShowNetInfo=false;
    FNCPlusHUDElement pin; FNCPlusHUDLayout::GetLive().Element=&pin;
    assert(read(false)=="Packet RTT  132 ms" && Pos.X==50 && Pos.Y==60);
    assert(read(true)=="Packet RTT  132 ms" && Pos.Y==12);
    pin.bHidden=true;
    assert(read(false).empty());
    hud.World.Driver.Time=13.;
    assert(read(true)=="Packet RTT  --");
    conn.LastRecvAckTime=13.f;
    assert(read(true)=="Packet RTT  132 ms");
    for (float lag : {-1.f, 5.f, 9999.f, std::numeric_limits<float>::quiet_NaN(),
                      std::numeric_limits<float>::infinity()}) {
        conn.AvgLag=lag; assert(read(true)=="Packet RTT  --");
    }
    conn.AvgLag=.020f;
    assert(read(true)=="Packet RTT  20 ms");
    UNetConnection next;
    hud.World.Driver.ServerConnection=&next;
    assert(read(true)=="Packet RTT  --");
    hud.World.Driver.ServerConnection=&conn;
    conn.State=USOCK_Closed; assert(read(true).empty()); conn.State=USOCK_Open;
    conn.InternalAck=true; assert(read(true).empty()); conn.InternalAck=false;
    Demo replay; hud.World.DemoNetDriver=&replay; assert(read(true).empty());
    hud.World.DemoNetDriver=nullptr;
    hud.World.Mode=NM_Standalone; assert(read(true).empty());
    hud.World.Mode=NM_ListenServer; assert(read(true).empty());
    hud.World.Mode=NM_Client; hud.bShowUTHUD=false; assert(read(true).empty());
    hud.bShowUTHUD=true; hud.bShowHUD=false; owner.bCinematicMode=true;
    assert(read(true).empty());
    // ICMP cases
}
'''


class PacketRTTTests(unittest.TestCase):
    def test_connection_and_display_states(self):
        self.run_hud(False)

    def test_scoreboard_network_ping(self):
        self.run_hud(True)

    def run_hud(self, icmp):
        compiler, env, msvc = find_compiler()
        source = (PLUGIN / 'Source/Private/NCPlusHUDLayout.cpp').read_text(encoding='utf-8-sig')
        draw = native_function(source, 'void DrawPacketRTT(')
        include = PLUGIN / 'Source/Public'
        with tempfile.TemporaryDirectory(prefix='ncp-packet-rtt-') as temp:
            cpp = Path(temp) / 'test.cpp'
            exe = Path(temp) / ('test.exe' if os.name == 'nt' else 'test')
            probe = ICMP_ADAPTER + (PLUGIN / 'Source/Private/NCNetworkPing.inl').read_text() if icmp else ''
            cases = CASES.replace('// ICMP cases', ICMP_CASES if icmp else '')
            cpp.write_text(ADAPTER + probe + draw + cases, encoding='utf-8')
            cmd = ([compiler, '/nologo', '/EHsc', '/std:c++14', f'/I{include}', str(cpp), f'/Fe:{exe}']
                   if msvc else [compiler, '-std=c++14', '-I', str(include), str(cpp), '-o', str(exe)])
            for args in (cmd, [str(exe)]):
                result = subprocess.run(args, cwd=temp, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
