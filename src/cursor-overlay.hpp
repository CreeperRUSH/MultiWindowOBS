// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "cursor-image.hpp"
#include "core/rules.hpp"
#include <obs-module.h>
namespace amwc {
// Caller owns the graphics context and explicitly resets these GPU resources.
struct CursorTextures {
    gs_texture_t *color{},*inverse{};
    void reset() { gs_texture_destroy(color); gs_texture_destroy(inverse); color=inverse=nullptr; }
};
// One cursor, above the captured windows. Clip the icon to its eligible image
// and the output viewport. WGC/GDI child images never contain another cursor.
inline void render_cursor_image(CursorTextures &textures,std::shared_ptr<const CursorImage> &cached,
    const CursorSnapshot &cursor,Rect clip,Rect display) {
    const auto &image=cursor.image;
    if(!image || GetTickCount64()-cursor.sampled_ms>250) return;
    const Rect bounds{int64_t(cursor.position.x)-image->hot_x,int64_t(cursor.position.y)-image->hot_y,image->width,image->height};
    auto visible=intersect(bounds,clip); if(!visible) return;
    if(cached!=image || !textures.color) {
        textures.reset(); cached.reset();
        auto pixels=reinterpret_cast<const uint8_t*>(image->pixels.data());
        textures.color=gs_texture_create(image->width,image->height,GS_BGRA,1,&pixels,0);
        if(!image->inversion.empty()) {
            pixels=reinterpret_cast<const uint8_t*>(image->inversion.data());
            textures.inverse=gs_texture_create(image->width,image->height,GS_BGRA,1,&pixels,0);
        }
        if(!textures.color || (!image->inversion.empty() && !textures.inverse)) { textures.reset(); return; }
        cached=image;
    }
    const bool srgb=gs_framebuffer_srgb_enabled(); gs_enable_framebuffer_srgb(true);
    gs_blend_state_push(); gs_enable_blending(true);
    auto effect=obs_get_base_effect(OBS_EFFECT_DEFAULT);
    const float white=gs_get_color_space()==GS_CS_709_SCRGB?obs_get_video_sdr_white_level()/80.0f:1.0f;
    gs_matrix_push(); gs_matrix_translate3f(float(visible->x-display.x),float(visible->y-display.y),0);
    const auto draw=[&](gs_texture_t *texture,float multiplier) {
        // Ending an OBS effect loop resets bindings: bind for every pass.
        gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect,"image"),texture);
        gs_effect_set_float(gs_effect_get_param_by_name(effect,"multiplier"),multiplier);
        while(gs_effect_loop(effect,"DrawMultiply"))
            gs_draw_sprite_subregion(texture,0,uint32_t(visible->x-bounds.x),uint32_t(visible->y-bounds.y),uint32_t(visible->width),uint32_t(visible->height));
    };
    gs_blend_function_separate(GS_BLEND_SRCALPHA,GS_BLEND_INVSRCALPHA,GS_BLEND_ONE,GS_BLEND_INVSRCALPHA);
    draw(textures.color,white);
    if(textures.inverse) {
        gs_blend_function_separate(GS_BLEND_INVDSTCOLOR,GS_BLEND_INVSRCALPHA,GS_BLEND_ONE,GS_BLEND_INVSRCALPHA);
        draw(textures.inverse,1.0f);
        if(white!=1.0f) {
            // 1-dst + (white-1) = white-dst at the configured scRGB white.
            gs_blend_function_separate(GS_BLEND_ONE,GS_BLEND_ONE,GS_BLEND_ZERO,GS_BLEND_ONE);
            draw(textures.inverse,white-1.0f);
        }
    }
    gs_matrix_pop(); gs_blend_state_pop(); gs_enable_framebuffer_srgb(srgb);
}
}
