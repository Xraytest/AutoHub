#include <winsock2.h>
#include "../src/pixel_paint.hpp"
#include <cstdio>
#include <cstring>
using namespace pixel_paint;
static Image white_img(int w,int h){ Image im; im.w=w; im.h=h; im.bgra.assign((size_t)w*h*4,255); return im; }
static void setpx(Image& im,int x,int y,unsigned char r,unsigned char g,unsigned char b){ unsigned char* p=&im.bgra[((size_t)y*im.w+x)*4]; p[0]=b;p[1]=g;p[2]=r;p[3]=255; }
int main(){
    int fails=0;
    { // demo: 24x24 white + 4 black cells, None dither
        Image im=white_img(24,24);
        for(int x=0;x<4;++x) setpx(im,x,0,34,34,34);
        Prepared pr=prepare(im,true);
        Options o; o.dither="None";
        ConvertResult r=convert(pr,o);
        bool ok = r.ok && r.groups.size()==1 && r.groups[0].color==0 && r.groups[0].points.size()==4 && r.painted_cells==4;
        if(ok){ for(int x=0;x<4;++x) if(r.groups[0].points[x].first!=x || r.groups[0].points[x].second!=0) ok=false; }
        if(!ok){ printf("FAIL demo groups=%zu painted=%d\n", r.groups.size(), r.painted_cells); fails++; }
        else printf("PASS demo\n");
        std::string js=build_task_payload_json(r,true,0);
        const char* exp="{\"task_names\":[\"MiniGame@PixelPaint@Begin\"],\"params\":{\"pixel_paint\":{\"swipe\":true,\"grid_delay\":0,\"groups\":[{\"color\":0,\"points\":[[0,0],[1,0],[2,0],[3,0]]}]}}}";
        if(js!=exp){ printf("FAIL json: %s\n", js.c_str()); fails++; } else printf("PASS json\n");
        auto pv=render_preview(r);
        if(pv.size()!=216*216*4 || pv[0]!=34 || pv[1]!=34 || pv[2]!=34){ printf("FAIL preview\n"); fails++; } else printf("PASS preview\n");
    }
    { // trim border
        Image im=white_img(10,10);
        for(int y=4;y<6;++y) for(int x=4;x<6;++x) setpx(im,x,y,211,47,54);
        Prepared pr=prepare(im,true);
        if(pr.image.w!=2 || pr.image.h!=2){ printf("FAIL trim %dx%d\n", pr.image.w, pr.image.h); fails++; } else printf("PASS trim\n");
        Options o; o.dither="Illustration";
        ConvertResult r=convert(pr,o);
        if(r.groups.empty()){ printf("FAIL trim convert\n"); fails++; } else printf("PASS trim convert\n");
    }
    { // palette exact color + preview
        Image im=white_img(24,24);
        setpx(im,3,5,211,47,54); // palette 4
        Prepared pr=prepare(im,true);
        Options o; o.dither="None"; o.paint_white=true;
        ConvertResult r=convert(pr,o);
        if(r.matrix[5][3]!=4){ printf("FAIL palette exact idx=%d\n", r.matrix[5][3]); fails++; } else printf("PASS palette exact\n");
    }
    { // all dither modes smoke + text render
        Image txt=render_text_to_image(L"MAA");
        if(!txt.valid()){ printf("FAIL text render\n"); fails++; }
        Prepared pr=prepare(txt,true);
        const char* modes[]={"Illustration","None","FloydSteinberg","Atkinson"};
        for(const char* m:modes){
            Options o; o.dither=m;
            ConvertResult r=convert(pr,o);
            if(!r.ok || r.groups.empty()){ printf("FAIL text convert %s\n", m); fails++; }
        }
        printf("PASS text+dithers\n");
    }
    printf(fails? "PIXELPAINT FAIL %d\n":"PIXELPAINT ALL OK\n", fails);
    return fails?1:0;
}
