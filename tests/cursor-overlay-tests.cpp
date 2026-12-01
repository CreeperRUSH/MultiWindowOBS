// SPDX-License-Identifier: GPL-2.0-or-later
// Tiny offscreen GPU test. No windows, WGC, encoder, network or mouse movement.
#include "cursor-overlay.hpp"
#include <graphics/vec4.h>
#include <cmath>
#include <iostream>
#include <array>
using namespace amwc;
float half(uint16_t bits) {
    const int sign=(bits&0x8000)?-1:1; const int exponent=(bits>>10)&31; const int mantissa=bits&1023;
    return sign*std::ldexp(exponent?1.0f+float(mantissa)/1024.0f:float(mantissa)/1024.0f,exponent?exponent-15:-14);
}
int main(int argc,char **argv) {
    if(argc!=2) return 2;
    const std::string root=argv[1]; SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    if(!obs_startup("en-US",nullptr,nullptr)) return 3;
    obs_video_info info{}; info.graphics_module="libobs-d3d11"; info.base_width=info.output_width=64; info.base_height=info.output_height=64;
    info.fps_num=10; info.fps_den=1; info.output_format=VIDEO_FORMAT_RGBA; info.colorspace=VIDEO_CS_709; info.range=VIDEO_RANGE_FULL;
    if(obs_reset_video(&info)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 4; }
    obs_set_video_levels(300.0f,1000.0f);
    int result=0; obs_enter_graphics();
    for(auto space:{GS_CS_709_EXTENDED,GS_CS_709_SCRGB}) for(bool mono:{false,true}) for(bool stale:{false,true}) for(bool transparent:{false,true}) {
        auto image=std::make_shared<CursorImage>(); image->width=4; image->height=1; image->hot_x=1;
        image->monochrome=mono; image->pixels=mono?std::vector<uint32_t>{0xff000000,0xffffffff,0,0}:
            std::vector<uint32_t>{0xff000000,0xffffffff,0,0xffffffff};
        if(mono) image->inversion={0,0,0,0xffffffff};
        CursorSnapshot cursor{nullptr,{2,2},GetTickCount64(),image}; if(stale) cursor.sampled_ms-=1000;
        CursorTextures texture; std::shared_ptr<const CursorImage> cached;
        auto target=gs_texrender_create(GS_RGBA16F,GS_ZS_NONE); auto stage=gs_stagesurface_create(8,8,GS_RGBA16F);
        std::array<float,8> red{},alpha{}; bool mapped=false;
        if(gs_texrender_begin_with_color_space(target,8,8,space)) {
            vec4 background{transparent?0.0f:0.25f,transparent?0.0f:0.25f,transparent?0.0f:0.25f,transparent?0.0f:1.0f}; gs_clear(GS_CLEAR_COLOR,&background,0,0); gs_ortho(0,8,0,8,-100,100);
            // Negative desktop coordinates + crop the first (black) cursor pixel.
            cursor.position.x-=100; cursor.position.y-=100;
            render_cursor_image(texture,cached,cursor,{-98,-100,6,8},{-100,-100,8,8});
            gs_texrender_end(target); gs_stage_texture(stage,gs_texrender_get_texture(target));
            uint8_t *bytes=nullptr; uint32_t stride=0;
            if(gs_stagesurface_map(stage,&bytes,&stride)) {
                for(size_t x=0;x<8;++x) { red[x]=half(reinterpret_cast<const uint16_t*>(bytes+2*stride)[x*4]);
                    alpha[x]=half(reinterpret_cast<const uint16_t*>(bytes+2*stride)[x*4+3]); }
                gs_stagesurface_unmap(stage); mapped=true;
            }
        }
        const auto white=space==GS_CS_709_SCRGB?obs_get_video_sdr_white_level()/80.0f:1.0f;
        for(size_t x=0;x<8;++x) {
            const float base=transparent?0.0f:0.25f;
            const auto expected=stale?base:x==2?white:x==4?(mono?white-base:white):base;
            const float expected_alpha=(!stale && (x==2 || x==4)) || !transparent?1.0f:0.0f;
            if(!mapped || std::abs(red[x]-expected)>0.01f || std::abs(alpha[x]-expected_alpha)>0.01f) {
                std::cerr<<"FAIL space="<<space<<" mono="<<mono<<" stale="<<stale<<" x="<<x<<" actual="<<red[x]<<" expected="<<expected<<" alpha="<<alpha[x]<<" expected_alpha="<<expected_alpha<<"\n"; result=1;
            }
        }
        texture.reset(); gs_stagesurface_destroy(stage); gs_texrender_destroy(target);
    }
    obs_leave_graphics(); obs_shutdown();
    if(!result) std::cout<<"PASS GPU cursor color/AND-XOR, extended/scRGB white level, crop, negative origin and stale suppression\n";
    return result;
}
