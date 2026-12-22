"""Run after the x64 taskbar build from a Visual Studio developer shell.

Exercise the actual embedded shaders and renderer on a transparent D3D11
target. No live Start window, desktop capture, or installed DLL is needed.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TASKBAR = ROOT / "OpenGlassTaskbar"
OBJ = ROOT / "Build/taskbar/obj"

PROGRAM = r"""
#define NOMINMAX
#include <windows.h>
#include "GlassMotion.h"
#include <cstdio>
#include <set>
#include <vector>
using Microsoft::WRL::ComPtr;
#define OK(call) do { HRESULT hr=(call); if(FAILED(hr)){printf("line %d: %08x\n",__LINE__,unsigned(hr));return 1;} }while(0)

/* FROST */

int main(){
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    OK(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&context));
    GlassMotion::Renderer renderer;
    OK(renderer.Initialize(device.Get()));
    constexpr UINT W=600,H=312,w=239,h=248;
    D3D11_TEXTURE2D_DESC desc{W,H,1,1,DXGI_FORMAT_B8G8R8A8_UNORM,{1,0},D3D11_USAGE_DEFAULT,D3D11_BIND_RENDER_TARGET};
    ComPtr<ID3D11Texture2D> target,stage;
    ComPtr<ID3D11RenderTargetView> view;
    OK(device->CreateTexture2D(&desc,nullptr,&target));
    OK(device->CreateRenderTargetView(target.Get(),nullptr,&view));
    desc.BindFlags=0;
    desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    desc.Usage=D3D11_USAGE_STAGING;
    OK(device->CreateTexture2D(&desc,nullptr,&stage));
    std::vector<UINT32> still(w*h);
    for(UINT y=0;y<h;y++) for(UINT x=0;x<w;x++){
        bool icon=x%40<12 && y%44<12;
        still[y*w+x]=icon?0xfff0d7b4u:0xff23182bu+((x/2)<<16)+y/3;
    }
    UINT32 colors[FrostSize*FrostSize];
    FrostColors(still.data(),w,h,colors);
    for(bool soft:{false,true}){
        UINT width=soft?FrostSize:w, height=soft?FrostSize:h;
        D3D11_TEXTURE2D_DESC src{width,height,1,1,DXGI_FORMAT_B8G8R8A8_UNORM,{1,0},
            D3D11_USAGE_DEFAULT,D3D11_BIND_SHADER_RESOURCE};
        D3D11_SUBRESOURCE_DATA data{soft?colors:still.data(),width*4,0};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> surface;
        OK(device->CreateTexture2D(&src,&data,&texture));
        OK(device->CreateShaderResourceView(texture.Get(),nullptr,&surface));
        std::set<UINT> hashes;
        int tested=0;
        for(UINT style=0;style<OpenGlass::MotionSettings::StyleCount;style++){
            for(float phase:{0.f,.08f,.25f,.40f,.60f,.80f,.94f,1.f}){
                const float clear[4]{};
                context->ClearRenderTargetView(view.Get(),clear);
                OK(renderer.Draw(context.Get(),view.Get(),W,H,surface.Get(),{181,18,w,h},{212,285},
                    GlassMotion::FoldLayer(style),phase,1.f,nullptr,true));
                context->CopyResource(stage.Get(),target.Get());
                D3D11_MAPPED_SUBRESOURCE map{};
                OK(context->Map(stage.Get(),0,D3D11_MAP_READ,0,&map));
                UINT visible=0,invalid=0,hash=2166136261u;
                // At these two poses the ring is complete and the taskbar stroke is gone.
                // The spray must die out before the tightest possible surface boundary.
                bool portal=style==OpenGlass::MotionSettings::Portal && (phase==.40f || phase==.60f);
                UINT outside=0;
                for(UINT y=0;y<H;y++){
                    auto* row=reinterpret_cast<UINT32*>(static_cast<BYTE*>(map.pData)+y*map.RowPitch);
                    for(UINT x=0;x<W;x++){
                        UINT px=row[x],a=px>>24;
                        if(a) ++visible;
                        if(portal && a && (x<=181 || x>=181+w-1 || y<=18 || y>=18+h-1)) ++outside;
                        if((px&255)>a || ((px>>8)&255)>a || ((px>>16)&255)>a) ++invalid;
                        hash=(hash^px)*16777619u;
                    }
                }
                context->Unmap(stage.Get(),0);
                if(portal && (outside || visible<w*h/4)){
                    printf("Portal soft=%d phase=%f outside=%u visible=%u\n",soft,phase,outside,visible);
                    return 4;
                }
                if(phase==.40f) hashes.insert(hash);
                if((phase<.6f && visible<30) || (phase==1.f && visible) || invalid){
                    printf("soft=%d style=%u phase=%f visible=%u invalid=%u\n",soft,style,phase,visible,invalid);
                    return 2;
                }
                ++tested;
            }
        }
        printf("Start: soft=%d frames=%d distinct folds=%zu\n",soft,tested,hashes.size());
        if(hashes.size()!=OpenGlass::MotionSettings::StyleCount) return 3;
    }
}
"""


def main():
    lens = (TASKBAR / "startlens.h").read_text(encoding="utf-8-sig")
    frost = lens[lens.index("static constexpr UINT FrostSize"):lens.index("bool UseFrostedSurface()")]
    with tempfile.TemporaryDirectory() as work:
        source = Path(work) / "render.cpp"
        source.write_text(PROGRAM.replace("/* FROST */", frost), encoding="utf-8")
        subprocess.run(["cl.exe", "/nologo", "/EHsc", "/std:c++20", "/O2", "/utf-8",
                        "/I" + str(TASKBAR), "/I" + str(OBJ), source, TASKBAR / "GlassMotion.cpp",
                        OBJ / "MotionAtlas.res", "d3d11.lib", "/Ferender.exe"], cwd=work, check=True)
        subprocess.run([Path(work) / "render.exe"], cwd=work, check=True)


if __name__ == "__main__":
    main()
