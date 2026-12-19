#pragma once
#include "util.hpp"
#include "json.hpp"
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#pragma comment(lib,"windowscodecs.lib")
#pragma comment(lib,"ole32.lib")

namespace maa_login {
using Microsoft::WRL::ComPtr;
struct Gray { UINT w=0,h=0; std::vector<BYTE> data; };
inline bool decode(IWICImagingFactory* factory, IWICBitmapDecoder* d, Gray& out, bool screen) {
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(d->GetFrame(0,&frame)) || FAILED(frame->GetSize(&out.w,&out.h)) || !out.w || !out.h) return false;
    IWICBitmapSource* src=frame.Get();
    if (screen) {
        if (out.w>8192 || out.h>8192 || out.w*9 != out.h*16) return false;
        out.w=1280; out.h=720;
        if (FAILED(factory->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(src,out.w,out.h,WICBitmapInterpolationModeLinear))) return false;
        src=scaler.Get();
    } else if(out.w>240 || out.h>100 || out.w<40 || out.h<10) return false;
    if (FAILED(factory->CreateFormatConverter(&conv)) || FAILED(conv->Initialize(src,GUID_WICPixelFormat8bppGray,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom))) return false;
    out.data.resize(out.w*out.h);
    return SUCCEEDED(conv->CopyPixels(nullptr,out.w,out.w*out.h,out.data.data()));
}
// Only recognize the core's own StartToWakeUp template, in its native 1280x720 ROI.
inline double similarity(std::string& png,const std::wstring& pattern) {
    if (png.empty() || png.size()>32*1024*1024) return 0;
    struct Apartment { HRESULT hr=CoInitializeEx(nullptr,COINIT_MULTITHREADED); ~Apartment(){if(SUCCEEDED(hr))CoUninitialize();} } scope;
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> a,b;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&f))) ||
        FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory((BYTE*)png.data(),(DWORD)png.size())) ||
        FAILED(f->CreateDecoderFromStream(stream.Get(),nullptr,WICDecodeMetadataCacheOnLoad,&a)) ||
        FAILED(f->CreateDecoderFromFilename(pattern.c_str(),nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,&b))) return 0;
    Gray screen,t;
    if(!decode(f.Get(),a.Get(),screen,true) || !decode(f.Get(),b.Get(),t,false)) return 0;
    double best=0,ts=0,tq=0,n=0;
    for(UINT y=0;y<t.h;y+=2) for(UINT x=0;x<t.w;x+=2){double v=t.data[y*t.w+x];ts+=v;tq+=v*v;++n;}
    double var=tq-ts*ts/n;
    if(var<1) return 0;
    for(UINT top=460;top+t.h<=560;++top) for(UINT left=520;left+t.w<=760;++left){
        double s=0,q=0,c=0;
        for(UINT y=0;y<t.h;y+=2) for(UINT x=0;x<t.w;x+=2){
            double v=screen.data[(top+y)*1280+left+x];s+=v;q+=v*v;c+=v*t.data[y*t.w+x];
        }
        double v=q-s*s/n;
        if(v>1)best=(std::max)(best,(c-s*ts/n)/std::sqrt(var*v));
    }
    return best;
}
inline bool at_login(const mj::Value& cfg) {
    if(cfg.get_str("package_name","")!="com.hypergryph.arknights" || cfg.get_path_str("connect.mode","")!="adb") return false;
    auto address=cfg.get_path_str("adb.address","");
    auto path=cfg.get_path_str("adb.adb_path","");
    if(path.empty() || address.rfind("127.0.0.1:",0)!=0 || address.find_first_not_of("0123456789",10)!=std::string::npos) return false;
    auto cmd=L"\""+util::utf8_to_wide(path)+L"\" -s "+util::utf8_to_wide(address)+L" exec-out screencap -p";
    std::string png,err;
    if(!util::run_capture(cmd,png,4500,&err))return false;
    double score=similarity(png,util::utf8_to_wide(cfg.get_str("install_dir","")+"\\resource\\template\\WakeUp\\StartToWakeUp.png"));
    if(score>=0.85)util::trace("[exec] StartToWakeUp matched score="+std::to_string(score));
    return score>=0.85;
}
}
