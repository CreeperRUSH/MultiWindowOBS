// SPDX-License-Identifier: GPL-2.0-or-later
#include "cursor-image.hpp"
#include <iostream>
#include <stdexcept>
void check(bool ok,const char *message) { if(!ok) throw std::runtime_error(message); }
int main() {
    try {
        // 16x1 monochrome cursor: black, white, unchanged, inversion repeated.
        const unsigned char bits[]={0x33,0x33,0x55,0x55};
        ICONINFO info{}; info.hbmMask=CreateBitmap(16,2,1,1,bits);
        auto icon=CreateIconIndirect(&info); DeleteObject(info.hbmMask);
        check(icon!=nullptr,"create monochrome cursor");
        auto image=amwc::read_cursor_image(icon); DestroyIcon(icon);
        check(image && image->monochrome && image->width==16 && image->height==1,"SDK mask dimensions");
        const uint32_t expected[]={0xff000000,0xffffffff,0,0};
        for(size_t n=0;n<16;++n) check(image->pixels[n]==expected[n%4] && image->inversion[n]==(n%4==3?0xffffffffu:0),"Windows AND/XOR truth table");
        BITMAPINFO bitmap{}; bitmap.bmiHeader.biSize=sizeof(BITMAPINFOHEADER); bitmap.bmiHeader.biWidth=2;
        bitmap.bmiHeader.biHeight=-2; bitmap.bmiHeader.biPlanes=1; bitmap.bmiHeader.biBitCount=32;
        void *bytes=nullptr; info={}; info.xHotspot=1; info.yHotspot=1;
        info.hbmColor=CreateDIBSection(nullptr,&bitmap,DIB_RGB_COLORS,&bytes,nullptr,0);
        check(bytes!=nullptr,"color DIB"); auto pixels=static_cast<uint32_t*>(bytes);
        pixels[0]=0xff112233; pixels[1]=0x80445566; pixels[2]=0; pixels[3]=0xffabcdef;
        info.hbmMask=CreateBitmap(2,2,1,1,nullptr); icon=CreateIconIndirect(&info);
        DeleteObject(info.hbmColor); DeleteObject(info.hbmMask);
        image=amwc::read_cursor_image(icon);
        check(image && !image->monochrome && image->hot_x==1 && image->hot_y==1,"color image and hotspot");
        check(image->pixels[0]==0xff112233 && image->pixels[1]==0x80445566 && image->pixels[2]==0 && image->pixels[3]==0xffabcdef,"top-down BGRA and alpha preserved");
        const auto before=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS);
        for(unsigned n=0;n<500;++n) check(amwc::read_cursor_image(icon)!=nullptr,"repeated cursor read");
        const auto after=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS); DestroyIcon(icon);
        check(after==before,"cursor bitmap/DC resources released");
        std::cout<<"PASS cursor color, hotspot, monochrome AND/XOR and 500 reads; GDI objects "<<before<<" -> "<<after<<"\n";
        return 0;
    } catch(const std::exception &e) { std::cerr<<e.what()<<"\n"; return 1; }
}
