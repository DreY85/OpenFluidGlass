"""Run from an x64 Visual Studio developer shell. No installed components required.

Compile the production matching, snapshot and cue methods with synthetic inputs.
Source boundaries are intentional. A renamed method must fail this check, never
silently test an old copy. The harness does not interact with the live desktop.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def section(path, start, end):
    text = (ROOT / path).read_text(encoding="utf-8-sig")
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


HANDLER = "OpenGlass/Architecture/Legacy/WindowMotionHandler.cpp"
CUES = "OpenGlassTaskbar/appmotion.h"
LENS = "OpenGlassTaskbar/startlens.h"
TEMPLATE = r"""
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <map>
#include <set>
#include <cstdio>
#include <cstdint>
#include <cassert>
struct D2D1_RECT_F {float left,top,right,bottom;};
struct D2D1_SIZE_U {unsigned width,height;};
#include <vector>
#include <chrono>
#include <thread>
#include "MotionSettings.hpp"
#include "startshare.h"
namespace Shared {
/* TIMING */
}
namespace WindowMotionHandler {
void Log(PCWSTR, ...) {}
LONGLONG QpcNow() {return 10000;}
LONGLONG QpcFrequency() {return 1000;}
namespace CustomThemeAtlasLoader {bool MotionDiagnosticsEnabled(){return false;}}
/* RECORDS */
/* CLAIM */
}
int folds{}, seams{};
int clockMs = 1000;
namespace MotionCue {
enum Kind {Fold, Seam};
void Send(Kind k, LONG x) {(k==Fold ? folds : seams)++;printf("cue at %d: %s x=%ld\n",clockMs,k==Fold?"Fold":"Seam",x);}
}
struct Sim {
    DWORD eventTime = 0, dropletMs = 400;
    bool cueOnly = true;
    std::map<HWND,ULONGLONG> recentMinimize, recentSeam, recentRestore;
    std::map<HWND,LONG> buttonX;
    std::set<HWND> shown, minimized, published;
    /* PENDING */
    DWORD GetTickCount(){return clockMs;}
    ULONGLONG GetTickCount64(){return clockMs;}
    bool IsAppWindow(HWND,bool,bool){return true;}
    bool IsWindow(HWND){return true;}
    bool IsWindowVisible(HWND){return true;}
    bool IsIconic(HWND){return false;}
    bool IsCloaked(HWND){return false;}
    bool SystemParametersInfoW(UINT, UINT, ANIMATIONINFO* a, UINT){a->iMinAnimate=1;return true;}
    int CueTimerProc = 0;
    UINT_PTR SetTimer(HWND,UINT_PTR,UINT delay,int){printf("timer due %u\n",clockMs+delay);return 1;}
    void ForgetButton(HWND){}
    void PublishButton(HWND,LONG){}
    void NoteCue(...){}
    int ButtonX(HWND,LONG& x,bool){x=512;return 1;}
    void KillTimer(HWND,UINT_PTR) {}
    /* CANCEL */
    /* TIMER */
    /* EVENTS */
};
namespace GlassMotion {
DWORD randomMode=1, favorites=0;
LSTATUS RegGetValueW(HKEY root,PCWSTR path,PCWSTR key,DWORD,LPDWORD,DWORD* value,DWORD* size){
    assert(!wcscmp(path,L"Software\\Microsoft\\Windows\\DWM") && *size==sizeof(DWORD));
    if(!wcscmp(key,L"FluidGlassMotionStyle")) *value=12;
    else if(!wcscmp(key,L"FluidGlassMotionRandom")) *value=root==HKEY_CURRENT_USER?randomMode:0;
    else if(!wcscmp(key,L"FluidGlassMotionFavorites")) *value=favorites;
    else return ERROR_FILE_NOT_FOUND;
    return ERROR_SUCCESS;
}
/* LAYERS */
}

// Only the close handshake is exercised. No real XAML tree or shell process.
struct FakeCommit {
    enum class StatusCode {Started, Completed, Error};
    bool active{};
    StatusCode status{StatusCode::Started};
    FakeCommit(std::nullptr_t=nullptr){}
    explicit FakeCommit(bool start):active(start){}
    explicit operator bool() const {return active;}
    StatusCode Status() const {return status;}
};
struct FakeVisual {
    bool* shown{};
    FakeVisual(bool* value=nullptr):shown(value){}
    explicit operator bool() const {return shown!=nullptr;}
    bool IsVisible() const {return *shown;}
    void IsVisible(bool value) const {*shown=value;}
    FakeVisual XamlRoot() const {return *this;}
    FakeVisual Content() const {return *this;}
    FakeVisual Compositor() const {return *this;}
    FakeCommit RequestCommitAsync() const {return FakeCommit(true);}
};
struct Tap {
    StartShare share{};
    StartShare* m_share=&share;
    HANDLE m_moved{};
    HWND m_glassHwnd{};
    LONG m_closeToken{};
    bool shown=true;
    FakeVisual m_outline{&shown}, m_closeRoot;
    FakeCommit m_closeCommit;
    /* CLOSE_HANDOFF */
};
// Start announces that it hides its menu, and waits for the host's picture, but never long.
void testAwaitPicture(){
    const HWND glass=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,1,1,nullptr,nullptr,nullptr,nullptr);
    const auto run=[&](Tap& tap,LONG_PTR data,int answersAfter){
        SetWindowLongPtrW(glass,GWLP_USERDATA,data);
        tap.m_glassHwnd=glass;
        tap.m_moved=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        std::thread host([&]{
            if(answersAfter<0 || WaitForSingleObject(tap.m_moved,1000)!=WAIT_OBJECT_0) return;
            assert(tap.share.closeAck==-StartCloseToken(data));
            std::this_thread::sleep_for(std::chrono::milliseconds(answersAfter));
            SetWindowLongPtrW(glass,GWLP_USERDATA,data|StartGlassHideBit);
        });
        const auto began=std::chrono::steady_clock::now();
        tap.AwaitPicture();
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-began).count();
        host.join();
        CloseHandle(tap.m_moved);
        return ms;
    };
    const LONG_PTR ready=StartCloseRequest(77)|StartGlassCloseReadyBit;
    Tap answered, silent, unarmed, already;
    const double quick=run(answered,ready,0), limit=run(silent,ready,-1);
    assert(answered.share.closeAck==-77 && (quick<StartPictureWait || (GetWindowLongPtrW(glass,GWLP_USERDATA)&StartGlassHideBit)==0));
    assert(silent.share.closeAck==-77 && limit>=StartPictureWait && limit<StartPictureWait+40);
    run(unarmed,StartGlassCloseReadyBit,-1);
    run(already,ready|StartGlassHideBit,-1);
    assert(!unarmed.share.closeAck && !already.share.closeAck);
    DestroyWindow(glass);
    printf("Start: waits for the picture %.1f ms, without an answer %.1f ms, and not at all when there is nothing to wait for\n",quick,limit);
}
void testCommit(){
    testAwaitPicture();
    Tap tap;
    tap.SyncCloseCommit(1);
    assert(!tap.shown && tap.share.closeAck==-1); // hiding, not done yet
    tap.m_closeCommit.status=FakeCommit::StatusCode::Completed;
    tap.SyncCloseCommit(2); // a new gesture supersedes the completed request
    assert(!tap.shown && tap.share.closeAck==-2);
    tap.m_closeCommit.status=FakeCommit::StatusCode::Completed;
    tap.SyncCloseCommit(2);
    assert(tap.share.closeAck==2 && !(tap.share.sequence&1));
    tap.EndCloseCommit();
    assert(tap.shown && !tap.share.closeAck);
    tap.SyncCloseCommit(3);
    tap.m_closeCommit.status=FakeCommit::StatusCode::Error;
    tap.SyncCloseCommit(3);
    assert(tap.share.closeAck==-3); // never confirmed
    tap.EndCloseCommit();
    assert(tap.shown && !tap.share.closeAck);
    tap.shown=false;
    tap.SyncCloseCommit(4);
    tap.EndCloseCommit();
    assert(!tap.shown);
    printf("Start: delayed, superseded and failed commits, native visibility restoration passed\n");
}

/* PRESS */
// The glass against Search's own slide. A 30 fps recording has its outline 2, 34, 168 and 572 px down at these frames.
namespace SearchSlide {
    /* CLOSE_CURVE */
    struct Surface { HWND window{}; RECT rect{}; bool onScreen{}; DWORD cloaked{}; };
    double CloseAt(double ms){return 950*(std::exp(ms/CloseEase)-1)/(std::exp(CloseLength/CloseEase)-1);}
    BOOL ScreenInfo(HMONITOR,MONITORINFO* info){info->rcMonitor={0,0,1920,1080};return TRUE;}
    HMONITOR ScreenOf(const RECT*,DWORD){return nullptr;}
    UINT ScreenDpi(HWND){return 96;}
    // seen: every how many ms the TAP hears of the menu, 0 never. late: how old its word is by the end of the slide.
    // Returns the largest distance between glass and menu.
    double Run(bool startShown, bool knowsParked, int seen, double lag, bool& ended, double late=0){
        const RECT menu{543,154,1377,1020};
        Surface start, search;
        Surface& flyout=startShown?start:search;
        flyout.window=reinterpret_cast<HWND>(1);
        flyout.rect=menu;
        flyout.onScreen=true;
        (startShown?search:start).cloaked=2;
        RECT parked=knowsParked?RECT{543,1104,1377,1970}:RECT{}, last=menu, slideFrom{}, slideTo{}, place{};
        bool slideOfStart{}, closing=true, wasClosing=false, resumeSlide=false, shown=true, show=false;
        double slideAt{}, nativeCloseAt=1000;
        LONG slideSeen{};
        const double frame=1000.0/75;
        const HWND now=reinterpret_cast<HWND>(2);
        const auto sameSize = [](const RECT& one, const RECT& other) { return one.left == other.left && one.right == other.right && one.bottom - one.top == other.bottom - other.top; };
        double worst=0;
        for(double ms=1000;ms<1000+lag+200;ms+=4){
            const double at=std::clamp(ms-1000-lag,0.,200.);
            const LONG told=LONG(CloseAt(at-late*at/200));
            if(seen && int(ms-1000)%seen==0) flyout.rect={menu.left,menu.top+told,menu.right,menu.bottom+told};
            show=false;
            place=flyout.rect;
            /* CLOSE_SLIDE */
            wasClosing=true;
            if(ms-1000-lag<170) assert(show);
            // What is on screen with the next frame.
            if(show && ms-1000-lag+frame<186) worst=(std::max)(worst,std::abs(place.top-(menu.top+CloseAt(std::clamp(ms-1000-lag+frame,0.,200.)))));
            shown=show;
            if(show) last=place;
        }
        flyout.cloaked=2;
        const double ms=1000+lag+204;
        show=false;
        /* CLOSE_SLIDE */
        ended=!show && !slideAt;
        return worst;
    }
}
void testSearchSlide(){
    using namespace SearchSlide;
    double least=1e9, most=-1e9;
    for(auto [frame,px] : {std::pair{490,2.},{492,34.},{493,168.},{495,572.}}){
        double ms=0;
        while(CloseAt(ms)<px) ms+=.1;
        least=(std::min)(least,ms-(frame-490)*1000/30.);
        most=(std::max)(most,ms-(frame-490)*1000/30.);
    }
    assert(most-least<1000/30.);    // one start time fits all four within half a frame either way
    bool ended{};
    for(bool start:{true,false}) for(bool parked:{true,false}) for(int seen:{0,16}) for(double doubt:{-8.,0.,8.}){
        if(start && !parked) continue;    // Start always parked its menu before
        const double lag=(start?CloseDelay:SearchCloseDelay)+doubt;
        const double off=Run(start,parked,seen,lag,ended);
        assert(ended);
        printf("%s%s glass off by at most %.0f px, close %.0f ms after the focus went%s\n",start?"Start":"Search",parked?"":" before Start's first opening",off,lag,seen?"":", menu unseen");
        fflush(stdout);
        assert(off<=(seen ? 6 : doubt==0 ? 1 : 190));    // unseen, 8 ms of doubt are that much at the very end
    }
    // Search's TAP was 47 ms behind by the end of a recorded close, and the glass followed it: 345 px behind the outline.
    for(double lag:{50.,66.,75.,90.,100.}){
        const double off=Run(false,true,16,lag,ended,47);
        printf("Search glass off by at most %.0f px with a late TAP, close %.0f ms after the focus went\n",off,lag);
        fflush(stdout);
        assert(ended && off<=950-CloseAt(CloseLength-1000/150.));    // half a 75 Hz frame, at the very end
    }
}

struct Snapshot {
    RECT m_keptRect{};
    float m_keptScale=1.f;
    ULONGLONG m_keptAt{};
    bool m_shotStale{};
    std::vector<UINT32> m_keptPixels, m_firstPixels;
    RECT m_firstRect{}, m_shotRect{};
    float m_firstScale=1.f, m_shotScale=1.f;
    ULONGLONG m_shotAt{};
    bool m_keptLight{}, m_firstLight{}, m_shotLight{}, m_keptFirst{};
    static inline bool light{};
    static bool LightMode(){return light;}
    /* KEEP */
    ULONGLONG GetTickCount64() const { return clockMs; }
    /* KEPT */
    /* INVALIDATE */
    struct Clock {
        using time_point=std::chrono::steady_clock::time_point;
        static time_point now(){return time_point{std::chrono::milliseconds(clockMs)};}
    };
    Clock::time_point m_begin{};
    enum class Mode {Idle, Opening, Closing};
    Mode m_mode{Mode::Idle};
    bool m_waitForHide{}, m_previewVisible{}, flat{}, m_finishing{}, m_overlay{}, m_chain{}, visible{};
    bool m_preparing{}, m_pictureFirst{}, m_slideStarted{}, m_glassOnly{}, m_frosted{};
    bool UseFrostedSurface(){m_frosted=true;return failStep!=7;}
    /* FROST */
    int m_finishFrames{}, failStep{}, captures{}, uploads{}, intros{}, fades{};
    DWORD selected{4}, m_sequence{}, m_style{};
    bool m_hasStyle{};
    GlassMotion::Layer m_layer{};
    bool m_dissolve{};
    Clock::time_point m_revealAt{};
    static constexpr float kOpenDurationMs=360.f;
    float m_scale{}, m_fromPhase{}, m_curPhase{}, m_durationMs{}, m_anchorX{};
    static constexpr float kCloseDurationMs=340.f;
    /* CLOSE_TIMES */
    RECT m_rest{}, m_bounds{};
    bool EnsureDevice(HINSTANCE){return failStep!=1;}
    void Stop(){m_mode=Mode::Idle;visible=false;m_frosted=false;}
    bool CaptureRect(RECT,float,std::vector<UINT32>& data){
        ++captures;
        if(failStep==2) return false;
        data.push_back(1);
        return true;
    }
    RECT ComputeBounds(RECT r,float){return r;}
    bool EnsureSurface(HINSTANCE,RECT,int,int){return failStep!=3;}
    void DestroyAll(){Stop();}
    bool UploadIntroGlass(int,int){++intros;return failStep!=4;}
    bool UploadPixels(const std::vector<UINT32>& data,int,int){++uploads;return !data.empty() && failStep!=4;}
    bool DrawPhase(float,bool isFlat,float opacity=1.f){
        flat=isFlat;
        if(opacity<1.f){++fades;assert(isFlat && m_finishing && opacity>=0.f);}
        return failStep!=5;
    }
    bool m_landing{}, gpuDone{true};
    int marks{};
    void MarkFrame(){++marks;}
    bool FrameDone(int) const {return gpuDone;}
    void ResetDevice(){Stop();}
    bool ShowOverlay(){visible=failStep!=6; return visible;}
    void WaitShown(){assert(visible); ++waits;}
    int waits{};
    void HideOverlay(){visible=false;}
    template <typename Fn>
    /* BEGIN_CLOSE */
    /* BEGIN_OPEN */
    template <typename Fn>
    /* TICK */
};
void testOpeningPicture(const RECT& rest, const RECT& other){
    Snapshot menu;
    const auto shoot=[&](UINT32 mark,bool first){
        std::vector<UINT32> pixels{mark};
        menu.m_shotRect=rest;menu.m_shotLight=Snapshot::light;menu.m_shotAt=clockMs;
        menu.Keep(pixels,first);
    };
    const auto opens=[&](){const auto* p=menu.OpeningPicture(rest,1.f);return p?p->front():0u;};
    assert(!opens());
    shoot(1,true);assert(opens()==1);
    shoot(2,false);shoot(3,false);
    assert(opens()==1 && menu.m_keptPixels.front()==3);    // later ones may be scrolled
    clockMs+=3600000;
    assert(opens()==1 && !menu.HasKept(rest,1.f));
    shoot(4,true);assert(opens()==4);
    menu.DropRecent();assert(opens()==1 && !menu.HasKept(rest,1.f));    // over to Search right after it
    shoot(5,true);menu.AgeSnapshot();
    assert(opens()==5 && !menu.HasKept(rest,1.f));    // new wallpaper: opens with it, does not close with it
    Snapshot::light=true;assert(!opens());
    Snapshot::light=false;assert(opens()==5);
    assert(!menu.OpeningPicture(other,1.f) && !menu.OpeningPicture(rest,1.25f));
    assert(menu.BeginOpen(nullptr,rest,225,1.f) && menu.m_dissolve && !menu.intros);
    menu.Stop();
    shoot(6,true);
    assert(menu.BeginOpen(nullptr,rest,225,1.f) && !menu.m_dissolve);    // fresh: nothing to dissolve
    menu.Stop();
    shoot(7,false);
    assert(opens()==6 && menu.HasKept(rest,1.f) && menu.BeginOpen(nullptr,rest,225,1.f) && menu.m_dissolve);
    menu.Stop();
    menu.InvalidateSnapshot();assert(!opens());
    clockMs=1000;
    printf("Start: opens with the first picture of the last visit, whatever its age\n");
}
// The window droplet's own curves, straight from the shader.
namespace Droplet {
    float t{};
    float saturate(double v){return float(std::clamp(v,0.,1.));}
    float smoothstep(double a,double b,double x){const double u=std::clamp((x-a)/(b-a),0.,1.);return float(u*u*(3-2*u));}
    /* DROPLET_REST */
}
void testDropletRest(){
    using namespace Droplet;
    float last=0, speed=0;
    for(int i=0;i<=1000;++i){
        t=i/1000.f;
        const float gone=LeaveRest(t);
        assert(t>leaveFor || gone==0);    // no motion until DWM's frame has gone
        assert(t<leaveFor || LeaveMeet()<1e-4f);
        assert(t<.25f || gone==t);
        assert(gone>=last && gone<=t+1e-6f);
        assert(i<2 || std::abs(gone-last-speed)<1.2e-4f);    // no jump in speed either
        speed=gone-last;last=gone;
        assert(t>restFor || ComeToRest(t)==0);
        assert(RestMeet()<1e-4f || ComeToRest(1-t)==0);
    }
    printf("Windows: still while DWM's frame hands over, then on time from a quarter on\n");
}
int main(){
    testCommit();
    testDropletRest();
    using namespace WindowMotionHandler;
    using namespace OpenGlass::MotionSettings;
    for (DWORD i=0; i<StyleCount; ++i) assert(Style(i)==i);
    assert(Style(StyleCount)==0 && Style(MAXDWORD)==0);
    for (int legacy : {0,1}) for (int native : {-1,0,1}) {
        auto read=[=](const wchar_t* name,DWORD fallback) -> DWORD {
            if (!wcscmp(name,L"FluidGlassAppMotion")) return legacy;
            if (!wcscmp(name,L"FluidGlassWindowDroplet") && native!=-1) return native;
            return fallback;
        };
        assert(AppWindows(read)==bool(NativeBuild() && native!=-1 ? native : legacy));
    }
    using G=GlassMotion::Layer;
    const G layers[]{G::Fold,G::PrismFold,G::CrackedFold,G::BirefringentFold,G::SoapFold,G::OrigamiFold,G::DiamondFold,
        G::TidalFold,G::SilkFold,G::FrostFold,G::AmberFold,G::OpalFold,G::GyroFold,G::PearlFold,G::GoldFold,G::PortalFold,G::IncursionFold};
    static_assert(std::size(layers)==StyleCount);
    Snapshot snap;
    const RECT rest{100,200,600,900}, other{101,200,601,900};
    for (DWORD id=0;id<StyleCount;++id){
        for (int scenario=0;scenario<5;++scenario){
            Snapshot menu;
            menu.selected=id;
            menu.m_keptRect=scenario==3?other:rest;
            menu.m_keptScale=scenario==4?1.5f:1.f;
            menu.m_keptAt=clockMs;
            if (scenario!=0) menu.m_keptPixels.push_back(1);
            if (scenario==2) clockMs+=15001;
            assert(menu.BeginOpen(nullptr,rest,225,1.f));
            assert(menu.m_layer==layers[id] && menu.captures==0);
            assert(menu.m_durationMs==360.f && menu.m_fromPhase==(id==4?0.68f:0.98f));
            const bool pictureIn=scenario==1 || scenario==2;    // one older than 15 s still opens Start, no empty plate
            assert(menu.intros==!pictureIn && menu.uploads==int(pictureIn) && menu.m_dissolve==(scenario!=1));
            menu.selected=(id+1)%StyleCount;
            int reveals=0;
            auto reveal=[&](){++reveals;};
            menu.m_begin-=std::chrono::milliseconds(400);
            menu.gpuDone=false;
            // The live menu waits for the straight picture, however late the GPU is with it.
            for (int late=0;late<3;++late) assert(menu.Tick(reveal,false) && !reveals && menu.flat && !menu.m_finishing && menu.marks==1);
            menu.gpuDone=true;
            assert(menu.Tick(reveal,false) && !reveals && menu.flat);    // DWM still has to show it
            assert(menu.Tick(reveal,false) && reveals==1 && menu.m_finishing && !menu.m_landing && menu.m_layer==layers[id]);
            assert(menu.Tick(reveal,false) && !menu.fades);
            menu.m_revealAt-=std::chrono::milliseconds(40);
            assert(menu.Tick(reveal,false)==menu.m_dissolve && menu.fades==int(menu.m_dissolve) && reveals==1);
            menu.m_revealAt-=std::chrono::milliseconds(60);
            assert(!menu.Tick(reveal,false) && reveals==1);
            menu.selected=id;
            int hide=0;
            assert(menu.BeginClose(nullptr,rest,225,1.f,1.f,[&](){++hide;}));
            assert(menu.m_layer==layers[id] && hide==1);
            const bool pictured=menu.visible;
            assert(pictured==menu.HasKept(rest,1.f) && !menu.waits);
            assert(menu.m_waitForHide && menu.flat && menu.m_curPhase==0.f);
            menu.m_begin-=std::chrono::milliseconds(16);
            assert(menu.Tick(reveal,false) && menu.m_waitForHide && menu.flat && menu.visible==pictured);
            const int uploads=menu.uploads;
            assert(menu.Tick(reveal,true) && !menu.m_waitForHide && menu.flat && menu.visible);
            assert(menu.uploads==uploads);
            menu.m_begin-=std::chrono::milliseconds(30);
            assert(menu.Tick(reveal,false) && !menu.flat && menu.m_curPhase>0.f && menu.m_curPhase<0.4f);
            menu.m_begin-=std::chrono::milliseconds(340);
            assert(!menu.Tick(reveal,false) && menu.m_mode==Snapshot::Mode::Idle && reveals==1);
            clockMs=1000;
        }
        Snapshot reverse;
        reverse.selected=id;
        assert(reverse.BeginOpen(nullptr,rest,225,1.f));
        reverse.m_overlay=reverse.m_chain=true;
        reverse.selected=(id+1)%StyleCount;
        assert(reverse.BeginClose(nullptr,rest,225,1.f,1.f,[](){}));
        assert(reverse.captures==0 && reverse.m_layer==layers[id]);
        assert(!reverse.m_waitForHide && reverse.m_curPhase==reverse.m_fromPhase);
        reverse.m_begin-=std::chrono::milliseconds(15);
        assert(reverse.Tick([](){assert(false);},false) && reverse.m_curPhase>reverse.m_fromPhase);
        reverse.Stop();
        // Closed again while the last frame of the opening is on its way: it folds from the straight picture.
        assert(reverse.BeginOpen(nullptr,rest,225,1.f));
        reverse.gpuDone=false;
        reverse.m_begin-=std::chrono::milliseconds(400);
        assert(reverse.Tick([](){assert(false);},false) && reverse.m_landing);
        assert(reverse.BeginClose(nullptr,rest,225,1.f,1.f,[](){}));
        assert(!reverse.m_landing && !reverse.m_waitForHide && reverse.m_fromPhase==0.f);
        assert(reverse.Tick([](){assert(false);},false) && reverse.m_mode==Snapshot::Mode::Closing);
    }
    printf("Start: 17 styles x 5 snapshot states and 17 reversals passed\n");
    auto settings=[](DWORD random,DWORD mask){
        return Selection([=](PCWSTR name,DWORD fallback) -> DWORD {
            if(!wcscmp(name,L"FluidGlassMotionRandom")) return random;
            if(!wcscmp(name,L"FluidGlassMotionFavorites")) return mask;
            if(!wcscmp(name,L"FluidGlassMotionStyle")) return 12u;
            return fallback;
        });
    };
    const DWORD all=settings(1,0);
    assert((all>>8)==AllStyles && settings(1,1u<<30)==all);
    assert(settings(0,AllStyles)==12 && Pick(settings(1,4),7,2)==2);
    PairHistory history;
    DWORD last=StyleCount, seen=0;
    for(DWORD n=1;n<=512;++n){
        const DWORD id=history.Resolve(n,all,true,1000*n,n);
        assert(id<StyleCount && id!=last);
        assert(history.Resolve(n,all,true,1000*n+30,n+1)==id);
        assert(history.Resolve(n,all,false,1000*n+400,n+2)==id);
        last=id;
        seen|=1u<<id;
    }
    assert(seen==AllStyles);
    puts("Random: fixed, single, invalid, empty and 512 window pairs passed");
    enum class Gesture {Open,Close,Minimize,Restore};
    assert(GlassMotion::ReadSelection()==all);
    Snapshot emptyPool;
    emptyPool.selected=GlassMotion::ReadSelection();
    last=StyleCount;
    seen=0;
    for(DWORD n=1;n<=256;++n){
        assert(emptyPool.BeginOpen(nullptr,rest,225,1.f));
        const auto id=emptyPool.m_style;
        assert(id!=last && id<StyleCount);
        seen|=1u<<id;
        last=id;
        emptyPool.Stop();
        assert(emptyPool.BeginClose(nullptr,rest,225,1.f,1.f,[](){}));
        assert(emptyPool.m_style==id);
        emptyPool.Stop();
        HWND wnd=reinterpret_cast<HWND>(static_cast<ULONG_PTR>(n));
        auto open=GlassMotion::ChooseStyle(wnd,Gesture::Open);
        auto fold=GlassMotion::ChooseStyle(wnd,Gesture::Minimize);
        assert(GlassMotion::ChooseStyle(wnd,Gesture::Restore)==fold);
        assert(GlassMotion::ChooseStyle(wnd,Gesture::Close)==open);
    }
    assert(seen==AllStyles);
    GlassMotion::randomMode=0;
    assert(GlassMotion::ReadSelection()==12);
    GlassMotion::randomMode=1;
    GlassMotion::favorites=(1u<<8)|(1u<<11)|(1u<<14);
    puts("Random: 256 Start cycles, all 17 styles, nested minimize/restore and close passed");
    Snapshot randomStart;
    randomStart.selected = GlassMotion::ReadSelection();
    std::set<G> used;
    last=StyleCount;
    for(int n=0;n<64;++n){
        assert(randomStart.BeginOpen(nullptr,rest,225,1.f));
        assert(randomStart.m_style!=last);
        last=randomStart.m_style;
        const G first=randomStart.m_layer;
        assert(first==G::SilkFold || first==G::OpalFold || first==G::GoldFold);
        used.insert(first);
        randomStart.Stop();
        assert(randomStart.BeginClose(nullptr,rest,225,1.f,1.f,[](){}));
        assert(randomStart.m_layer==first);
        clockMs+=1000;
    }
    assert(used.size()==3);
    printf("Start: 64 random favorite pairs passed\n");
    clockMs=1000;
    for(int fail : {1,3,4,5,6}){
        Snapshot menu;
        menu.failStep=fail;
        assert(!menu.BeginOpen(nullptr,rest,225,1.f));
        assert(!menu.visible && menu.m_mode==Snapshot::Mode::Idle);
    }
    snap.m_keptPixels.push_back(1);
    snap.m_keptRect=rest;
    snap.m_keptAt=clockMs;
    assert(snap.HasKept(rest,1.f));
    assert(!snap.HasKept(other,1.f) && !snap.HasKept(rest,1.25f));
    clockMs+=15001;
    assert(!snap.HasKept(rest,1.f));
    clockMs=1000;
    snap.InvalidateSnapshot();
    assert(!snap.HasKept(rest,1.f) && snap.m_shotStale);
    testOpeningPicture(rest,other);
    for(int fail=0;fail<=6;++fail){
        Snapshot close;
        close.failStep=fail;
        int hide=0;
        bool started=close.BeginClose(nullptr,rest,225,1.f,1.f,[&](){assert(!close.visible);++hide;});
        assert(started==(fail==0 || fail==6) && hide==int(started));
        if(started){
            assert(close.Tick([](){assert(false);},true)==(fail==0));
            assert(close.visible==(fail==0));
        }
        assert(!close.HasKept(rest,1.f));
    }
    snap.m_keptPixels.push_back(1);
    snap.m_keptAt=clockMs;
    assert(snap.BeginClose(nullptr,rest,225,1.f,1.f,[](){}));
    assert(snap.captures==0);
    snap.m_begin-=std::chrono::milliseconds(341);
    assert(!snap.Tick([](){assert(false);},false) && !snap.visible && snap.m_mode==Snapshot::Mode::Idle);
    assert(StartDismissed(true,false,false,false,false));
    assert(!StartDismissed(true,true,true,false,false));
    assert(StartDismissed(false,false,true,true,false));
    assert(!StartDismissed(false,false,true,true,true));
    assert(!StartDismissed(false,false,false,true,false));
    for(auto color : {0xff000000u,0xff0000ffu,0xff00ff00u,0xffff0000u,0xffddaa77u,0xffffffffu}){
        std::vector<UINT32> src(387*491,color);
        UINT32 dst[Snapshot::FrostSize*Snapshot::FrostSize];
        Snapshot::FrostColors(src.data(),387,491,dst);
        for(auto px:dst){
            assert((px>>24)==192);
            for(unsigned shift:{0,8,16}) assert(((px>>shift)&255)==((color>>shift)&255)*3/4);
        }
    }
    StartPress press;
    assert(!press.Update(1,true,false,true,false) && !press.holding);
    assert(!press.Update(2,true,true,true,false)); // drag onto the button
    press.Update(3,false,false,true,false);
    assert(press.Update(4,true,true,true,false));
    assert(!press.Update(8,true,false,false,false) && !press.holding);
    press.Update(9,false,false,true,false);
    assert(press.Update(10,true,true,true,false));
    assert(!press.Update(310,true,true,false,false) && !press.holding);
    assert(!press.Update(311,true,true,true,false)); // no re-arm while down
    press.Update(312,false,false,true,false);
    assert(press.Update(320,true,true,true,false));
    assert(!press.Update(350,false,true,false,false) && press.holding);
    assert(!press.Update(446,false,true,false,false) && !press.holding);
    for(DWORD style=0;style<StyleCount;++style) for(int scenario=0;scenario<5;++scenario){
        Snapshot m;
        m.selected=style;
        m.m_keptPixels={42};
        m.m_keptAt=clockMs;
        m.m_keptRect=rest;
        assert(m.BeginClose(nullptr,rest,225,1.f,1.f,[](){},false,scenario==0));
        // At a press the picture is on screen before Start is asked to hide. At any other dismissal it goes up with the request.
        const bool pressed=scenario==0;
        assert(m.visible && m.flat && m.waits==int(pressed) && !m.captures && m.uploads==1);
        auto noReveal=[](){assert(false);};
        clockMs+=16;
        assert(m.Tick(noReveal,false,false,false,pressed) && m.visible && m.flat);
        if(scenario==0){
            assert(press.Update(clockMs,true,true,true,false));
            assert(m.Tick(noReveal,true,false,false,press.holding));
            assert(m.visible && m.flat && m.m_waitForHide);
            clockMs+=96;
            press.Update(clockMs,false,true,false,false);
            assert(press.holding && m.Tick(noReveal,true,false,false,true) && m.m_curPhase==0);
            clockMs+=16;
            press.Update(clockMs,false,true,false,true);
            assert(!press.holding && m.Tick(noReveal,true,false,true,press.holding));
            assert(!m.m_waitForHide && m.m_curPhase==0 && m.m_layer==layers[style]);
            clockMs+=33;
            assert(m.Tick(noReveal,false,true,true) && m.m_curPhase>0 && m.visible);
        } else {
            // The menu moves with its icons still on it, so the picture goes from under it.
            assert(m.Tick(noReveal,false,false,true) && !m.visible && m.m_waitForHide);
            if(scenario==4) m.failStep=6;
            if(scenario==3){
                // No reply at all: nothing shows while Start's own icons may still be on screen.
                clockMs+=100;
                assert(m.Tick(noReveal,false,false,true) && !m.visible && m.m_waitForHide);
                clockMs+=60;
            }
            bool ok=m.Tick(noReveal,scenario==1 || scenario==4,scenario==2,scenario==1);
            if(scenario==4) assert(!ok && !m.visible && m.m_mode==Snapshot::Mode::Idle);
            else {
                assert(ok && m.visible && m.m_frosted && !m.flat && m.m_layer==layers[style]);
                // The fold starts from the full shape and still ends within 340 ms of the dismissal.
                assert(m.m_curPhase==0 && !m.m_waitForHide);
                clockMs+=90;
                assert(m.Tick(noReveal,false) && m.m_curPhase>0 && m.m_curPhase<1);
                clockMs+=340;
                assert(!m.Tick(noReveal,false) && !m.visible);
            }
        }
        assert(!m.captures && m.uploads==1 && m.m_keptPixels[0]==42);
    }
    puts("Start: button hold, release, cancellation, slide, departure, timeout and failed handoff passed");
    // Closes at 75 Hz. Start hears the request after `hears` ms and hides its menu, which the compositor reports `takes` ms
    // later. The menu itself visibly slides from 37 ms on, whatever its thread does.
    int closes=0;
    for(DWORD style=0;style<StyleCount;++style) for(int hears : {0, 8, 20, 45, 60, 130, 1000}) for(int takes : {8, 27, 66, 1000}){
        Tap tap;
        Snapshot m;
        m.selected=style;
        m.m_keptPixels={42};
        m.m_keptAt=clockMs;
        m.m_keptRect=rest;
        const int began=clockMs;
        assert(m.BeginClose(nullptr,rest,225,1.f,1.f,[](){}) && m.visible && m.flat);
        int folds=-1, bare=0;
        float left=0.f;
        for(int ms=4;ms<=520;ms+=4){
            clockMs=began+ms;
            if(ms>=hears+takes) tap.m_closeCommit.status=FakeCommit::StatusCode::Completed;
            if(ms>=hears) tap.SyncCloseCommit(123);
            const bool asked=tap.share.closeAck==-123, committed=tap.share.closeAck==123;
            assert((asked || committed)==(ms>=hears));
            const bool parked=ms>=220, moved=ms>=37;
            const bool more=m.Tick([](){assert(false);},committed,parked,moved,false,asked || committed);
            // Icons over the picture while they move would show as a second menu.
            assert(!(m.visible && moved && ms<hears && ms<160));
            if(folds<0 && !m.m_waitForHide && m.visible){
                folds=ms;
                left=(std::max)(180.f,340.f-ms);
                assert(m.m_curPhase==0.f && m.m_layer==layers[style]);
                assert(m.m_frosted==(hears>37));    // the picture never left, so it stays sharp
            }
            else if(folds>=0){
                assert(m.visible==(ms-folds<left) && more==m.visible);
                if(m.visible) assert(!m.flat && std::abs(m.m_curPhase-(ms-folds)/left)<0.001f);
            }
            if(folds<0 && !m.visible) ++bare;
        }
        assert(m.uploads==1 && !m.captures && !m.waits && m.m_mode==Snapshot::Mode::Idle);
        // Answered before the menu moves, the picture stands in for it without a gap. A lost reply still folds.
        if(hears<37) assert(!bare && folds<=104);
        else assert(folds<=164);
        tap.EndCloseCommit();
        assert(tap.shown && !tap.share.closeAck);
        clockMs+=1000;
        ++closes;
    }
    clockMs=1000;
    printf("Start: %d simulated closes including late or missing replies passed\n",closes);
    for(DWORD style=0;style<StyleCount;++style) for(bool cached:{true,false}){
        Snapshot late;
        late.selected=style;
        if(cached){
            late.m_keptAt=clockMs;
            late.m_keptRect=rest;
            late.m_keptPixels={42};
        }
        assert(late.BeginClose(nullptr,rest,225,1.f,1.f,[](){},true));
        assert(late.Tick([](){assert(false);},false,false,true) && !late.visible);
        clockMs+=60;
        assert(late.Tick([](){assert(false);},false,true,true));
        assert(late.visible && !late.captures && late.m_frosted==cached && late.intros==!cached);
        assert(late.m_curPhase==0);
        clockMs+=100;
        assert(late.Tick([](){assert(false);},true,true,true) && late.m_curPhase>0 && !late.flat);
        assert(late.m_layer==layers[style]);
        clockMs+=180;
        assert(!late.Tick([](){assert(false);},true,true,true) && !late.visible);
    }
    puts("Start: all 30 already sliding cases with or without a still passed");
    for(DWORD style=0;style<StyleCount;++style) for(int fps:{60,120,144}){
        Snapshot held;
        held.m_keptAt=clockMs;
        held.m_keptRect=rest;
        held.m_keptPixels={42};
        held.selected=style;
        // The picture goes up under the still menu before Start is asked to hide, and away again if the release comes
        // before the reply.
        int asked=0;
        assert(held.BeginClose(nullptr,rest,225,1.f,1.f,[&](){assert(held.visible && held.flat && held.waits==1); ++asked;},false,true));
        assert(asked==1);
        assert(held.Tick([](){assert(false);},false,false,false,true));
        assert(held.visible && held.flat);
        clockMs+=180;
        assert(held.Tick([](){assert(false);},false,false,false,true));
        assert(held.visible && held.m_curPhase==0);
        const int release=clockMs;
        int shownAt=-1;
        for(int frame=0;frame<=fps/2;++frame){
            const int ms=frame*1000/fps;
            clockMs=release+ms;
            held.Tick([](){assert(false);},ms>=100,ms>=180,true,false);
            if(shownAt<0 && held.visible) shownAt=ms;
            assert(held.visible==(ms>=100 && ms<340));
            if(held.visible){
                assert(held.m_layer==layers[style] && held.m_frosted);
                assert(std::abs(held.m_curPhase-(ms-shownAt)/(340.f-shownAt))<.001f);
            }
        }
        assert(!held.captures && held.uploads==1);
    }
    puts("Start: 51 held presses with late hide at 60/120/144 Hz passed");
    {
        // Released before the compositor's word, but Start already hides its menu: the picture stays.
        Snapshot quick;
        quick.m_keptAt=clockMs;
        quick.m_keptRect=rest;
        quick.m_keptPixels={42};
        assert(quick.BeginClose(nullptr,rest,225,1.f,1.f,[](){},false,true) && quick.visible);
        auto noReveal=[](){assert(false);};
        clockMs+=20;
        assert(quick.Tick(noReveal,false,false,false,true,true) && quick.visible);
        clockMs+=10;
        assert(quick.Tick(noReveal,false,false,true,false,true) && quick.visible && quick.flat);
        clockMs+=30;
        assert(quick.Tick(noReveal,true,false,true,false,true) && quick.visible && !quick.m_waitForHide && !quick.m_frosted);
    }
    puts("Start: quick click keeps the picture passed");
    testSearchSlide();
    clockMs=1000;
    for(LONG token : {0L,1L,100L,StartCloseMask}){
        const LONG_PTR low=(LONG_PTR(1)<<40)-1;
        assert((StartCloseRequest(token)&low)==0);
        assert(StartCloseToken(StartCloseRequest(token)|low)==token);
    }
    printf("Start: hidden first frame, commit wait, timeout cancellation and request fields passed\n");
    for (int i=0;i<2;++i){
        auto& a=g_anchors[i];
        a.createdAt=9950;
        a.kind=c_openAnimation;
        a.glassKey=10+i;
        a.bodyInPicture[2]=a.pictureWidth=1200;
        a.bodyInPicture[3]=a.pictureHeight=800;
    }
    bool accepted=ClaimPictureGlass({0,0,1200,800},0.7f,true,{1200,800});
    printf("one cached draw: accepted=%d A=%d B=%d\n",accepted,int(g_anchors[0].haveGlass.load()),int(g_anchors[1].haveGlass.load()));

    assert(!accepted && !g_anchors[0].haveGlass && !g_anchors[1].haveGlass);
    assert(!g_pictureGlassNext);
    const auto claim=[](){return ClaimPictureGlass({0,0,1200,800},0.7f,true,{1200,800});};
    auto& a=g_anchors[0];
    auto& b=g_anchors[1];
    b.createdAt=0;
    assert(!ClaimPictureGlass({0,0,1200,800},0.7f,true,{2560,1440}));
    assert(!ClaimPictureGlass({128,128,1328,928},0.7f,false,{1200,800}));
    assert(claim() && a.haveGlass && !b.haveGlass);
    b.createdAt=9970;b.glassKey=10;
    assert(claim() && b.haveGlass);
    b.createdAt=0;a.createdAt=6000;assert(!claim());
    a.createdAt=9240; a.startedAt=9300; a.lastMarkerAt=9700; assert(!claim());
    a.kind=c_restoreAnimation;assert(!claim());
    a.openMs=1200;assert(claim());
    a.iconic=true;assert(!claim());
    Sim e;
    HWND h=reinterpret_cast<HWND>(10);
    e.OnDropletEvent(EVENT_SYSTEM_MINIMIZESTART,h);
    assert(e.pendingCues.size()==1);
    clockMs=1100;
    e.OnDropletEvent(EVENT_SYSTEM_MINIMIZEEND,h);
    assert(e.pendingCues.empty() && seams==1);
    clockMs=1185;
    e.FireCue(1);
    assert(folds==0);
    e.OnDropletEvent(EVENT_SYSTEM_MINIMIZEEND,h);
    assert(seams==1);
    e.OnDropletEvent(EVENT_SYSTEM_MINIMIZESTART,h);
    e.FireCue(1);
    assert(!folds && e.pendingCues.size()==1);
    clockMs=1370;
    e.FireCue(1);e.FireCue(1);
    assert(folds==1 && e.pendingCues.empty());
    e.OnDropletEvent(EVENT_SYSTEM_MINIMIZESTART,h);
    e.CancelCues(nullptr);assert(e.pendingCues.empty());
    printf("all motion regression checks passed\n");
}
"""


def main():
    parts = {
        "CLOSE_HANDOFF": section("OpenGlassTaskbar/starttap.cpp", "void PublishCloseAck(", "void SetMenuOpacity(")
            .replace("wux::Hosting::ElementCompositionPreview::GetElementVisual(content)", "content")
            .replace("winrt::Windows::Foundation::AsyncStatus", "FakeCommit::StatusCode"),
        "TIMING": section("OpenGlass/Shared.hpp", "constexpr DWORD c_windowDropletDefaultMs", "inline D2D1_COLOR_F g_color"),
        "RECORDS": section(HANDLER, "constexpr int c_openAnimation", "LONGLONG QpcFrequency()"),
        "CLAIM": section(HANDLER, "bool WindowMotionHandler::ClaimPictureGlass", "bool WindowMotionHandler::GetGlassUnder").replace("WindowMotionHandler::", ""),
        "PENDING": section(CUES, "struct PendingCue", "std::map<HWND, ULONGLONG> recentSeam"),
        "CANCEL": section(CUES, "void CancelCues", "void ReadMotionMode"),
        "TIMER": section(CUES, "void QueueCue", "void NoteCue"),
        "EVENTS": section(CUES, "void OnDropletEvent", "void OnEvent"),
        "LAYERS": section("OpenGlassTaskbar/GlassMotion.h", "enum class Layer", "struct Rect {"),
        "BEGIN_OPEN": section(LENS, "bool BeginOpen(", "// Prepare the snapshot off screen"),
        "CLOSE_CURVE": section("OpenGlassTaskbar/startglass.h", "constexpr double CloseEase", "\n")
            + "\n" + section("OpenGlassTaskbar/startglass.h", "constexpr double CloseDelay", "constexpr ULONGLONG UnparkedWait"),
        "CLOSE_SLIDE": section("OpenGlassTaskbar/startglass.h", "if (closing && (!wasClosing || resumeSlide) && shown)", "\n\t\t\t}\n\t\t\t// While cloaked, the glass waits")
            .replace("GetMonitorInfoW", "ScreenInfo").replace("MonitorFromRect", "ScreenOf").replace("GetDpiForWindow", "ScreenDpi"),
        "PRESS": section("OpenGlassTaskbar/startglass.h", "struct StartPress", "inline bool OverStartButton"),
        "FROST": section(LENS, "static constexpr UINT FrostSize", "bool UseFrostedSurface()"),
        "TICK": section(LENS, "bool Tick(", "private:"),
        "CLOSE_TIMES": section(LENS, "inline constexpr float kShortCloseMs", "inline constexpr float kOverlayPadLogical").replace("inline constexpr", "static constexpr"),
        "KEPT": section(LENS, "bool HasKept", "bool ReadyForClose"),
        "KEEP": section(LENS, "void Keep(", "// Starts the matching style Open animation"),
        "DROPLET_REST": section("OpenGlass/WindowDroplet.PS.hlsl", "static const float restFor", "// Both copies hold"),
        "BEGIN_CLOSE": section(LENS, "bool BeginClose(", "// Advances Open or Close"),
        "INVALIDATE": section(LENS, "void InvalidateSnapshot", "// Hides the reusable overlay"),
    }
    code = TEMPLATE
    for name, body in parts.items():
        code = code.replace("/* " + name + " */", body)
    # Replace just the registry source. The style and pair selection code remains production code.
    code = code.replace("const DWORD selection = GlassMotion::ReadSelection()", "const DWORD selection = selected")
    with tempfile.TemporaryDirectory() as work:
        source = Path(work) / "motion.cpp"
        source.write_text(code, encoding="utf-8")
        subprocess.run(["cl.exe", "/nologo", "/EHsc", "/std:c++20", "/utf-8", "/UNDEBUG",
                        "/I" + str(ROOT / "Common"), "/I" + str(ROOT / "OpenGlassTaskbar"), source, "user32.lib"], cwd=work, check=True)
        subprocess.run([Path(work) / "motion.exe"], cwd=work, check=True)


if __name__ == "__main__":
    main()
