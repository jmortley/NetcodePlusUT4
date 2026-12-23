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
#include <string>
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
}
'''


class PacketRTTTests(unittest.TestCase):
    def test_connection_and_display_states(self):
        compiler, env, msvc = find_compiler()
        source = (PLUGIN / 'Source/Private/NCPlusHUDLayout.cpp').read_text(encoding='utf-8-sig')
        draw = native_function(source, 'void DrawPacketRTT(')
        include = PLUGIN / 'Source/Public'
        with tempfile.TemporaryDirectory(prefix='ncp-packet-rtt-') as temp:
            cpp = Path(temp) / 'test.cpp'
            exe = Path(temp) / ('test.exe' if os.name == 'nt' else 'test')
            cpp.write_text(ADAPTER + draw + CASES, encoding='utf-8')
            cmd = ([compiler, '/nologo', '/EHsc', '/std:c++14', f'/I{include}', str(cpp), f'/Fe:{exe}']
                   if msvc else [compiler, '-std=c++14', '-I', str(include), str(cpp), '-o', str(exe)])
            for args in (cmd, [str(exe)]):
                result = subprocess.run(args, cwd=temp, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
