// SPDX-License-Identifier: GPL-2.0-or-later
#include "cursor-image.hpp"
#include <algorithm>
namespace amwc {
namespace {
// GetDIBits converts both color and 1-bit SDK masks to bounded, top-down BGRA.
// A memory DC is sufficient; no display DC, screen pixels or PrintWindow.
bool bitmap(HDC dc,HBITMAP handle,std::vector<uint32_t> &pixels,uint32_t &width,uint32_t &height) {
    BITMAP details{};
    if(!handle || !GetObjectW(handle,sizeof(details),&details) || details.bmWidth<=0 || details.bmWidth>512 ||
       details.bmHeight<=0 || details.bmHeight>1024) return false;
    width=uint32_t(details.bmWidth); height=uint32_t(details.bmHeight);
    BITMAPINFO info{}; info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=LONG(width); info.bmiHeader.biHeight=-LONG(height);
    info.bmiHeader.biPlanes=1; info.bmiHeader.biBitCount=32; info.bmiHeader.biCompression=BI_RGB;
    pixels.resize(size_t(width)*height);
    return GetDIBits(dc,handle,0,height,pixels.data(),&info,DIB_RGB_COLORS)==int(height);
}
}
std::shared_ptr<const CursorImage> read_cursor_image(HCURSOR cursor) {
    struct Resources {
        HICON icon{}; ICONINFO info{}; HDC dc{};
        ~Resources() { if(dc) DeleteDC(dc); if(info.hbmColor) DeleteObject(info.hbmColor);
            if(info.hbmMask) DeleteObject(info.hbmMask); if(icon) DestroyIcon(icon); }
    } owned;
    owned.icon=CopyIcon(cursor);
    if(!owned.icon || !GetIconInfo(owned.icon,&owned.info)) return {};
    owned.dc=CreateCompatibleDC(nullptr); if(!owned.dc) return {};
    auto result=std::make_shared<CursorImage>();
    result->hot_x=owned.info.xHotspot; result->hot_y=owned.info.yHotspot;
    std::vector<uint32_t> mask; uint32_t mw=0,mh=0;
    if(owned.info.hbmColor) {
        if(!bitmap(owned.dc,owned.info.hbmColor,result->pixels,result->width,result->height) || result->height>512) return {};
        const bool alpha=std::any_of(result->pixels.begin(),result->pixels.end(),[](uint32_t pixel){return (pixel>>24)!=0;});
        if(!alpha) {
            if(!bitmap(owned.dc,owned.info.hbmMask,mask,mw,mh) || mw!=result->width || mh!=result->height) return {};
            for(size_t n=0;n<mask.size();++n)
                result->pixels[n]=(mask[n]&0xffffff)?0:(result->pixels[n]|0xff000000);
        }
    } else {
        if(!bitmap(owned.dc,owned.info.hbmMask,mask,mw,mh) || (mh%2)!=0) return {};
        result->monochrome=true; result->width=mw; result->height=mh/2;
        const size_t count=size_t(mw)*result->height; result->pixels.resize(count);
        // Separate ordinary opaque pixels and inverse pixels. This preserves
        // cursor alpha even over transparent captured-window decorations.
        result->inversion.resize(count); bool inverse=false;
        for(size_t n=0;n<count;++n) {
            const bool and_bit=(mask[n]&0xffffff)!=0, xor_bit=(mask[n+count]&0xffffff)!=0;
            result->pixels[n]=and_bit?0:(xor_bit?0xffffffff:0xff000000);
            result->inversion[n]=and_bit && xor_bit?0xffffffff:0;
            inverse=inverse || result->inversion[n]!=0;
        }
        if(!inverse) result->inversion.clear();
    }
    if(result->hot_x>=result->width || result->hot_y>=result->height) return {};
    return result;
}
}
