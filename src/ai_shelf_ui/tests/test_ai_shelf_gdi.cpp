// Real Win32 GDI drawing on an in-memory bitmap. No external window/input.
#include "ai_shelf_layout.hpp"
#include "ai_shelf_renderer.hpp"
#include <iostream>

#define VERIFY(x) do { if (!(x)) { std::cerr<<"GDI fixture failed line "<<__LINE__<<": "<<#x<<"\n"; return 1; }} while(0)
int main() {
    using namespace hagemi::ai_shelf_ui;
    HDC dc = CreateCompatibleDC(nullptr);
    VERIFY(dc);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = 620;
    info.bmiHeader.biHeight = -400;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
    VERIFY(bitmap && pixels);
    HGDIOBJ oldBitmap = SelectObject(dc,bitmap);
    VERIFY(oldBitmap && oldBitmap != HGDI_ERROR);
    HGDIOBJ oldFont = SelectObject(dc,GetStockObject(DEFAULT_GUI_FONT));
    VERIFY(oldFont && oldFont != HGDI_ERROR);
    const auto pen = GetCurrentObject(dc,OBJ_PEN);
    const auto brush = GetCurrentObject(dc,OBJ_BRUSH);
    constexpr COLORREF sentinel = RGB(18,52,86);
    RECT whole{0,0,620,400};
    HBRUSH fill = CreateSolidBrush(sentinel);
    VERIFY(fill);
    Win32GdiShelfBackend backend(dc);
    for (const int dpi : {96,120,144}) {
        for (auto mode : {ShelfThemeMode::Light,ShelfThemeMode::Dark}) {
            VERIFY(FillRect(dc,&whole,fill));
            VERIFY(SetTextColor(dc,RGB(20,30,40)) != CLR_INVALID);
            VERIFY(SetBkMode(dc,OPAQUE) != 0);
            AiShelfConfig cfg; cfg.origin_x=12; cfg.origin_y=12; cfg.dpi=dpi;
            cfg.max_width_px_at_96=300; cfg.theme=mode;
            const auto layout=compute_ai_shelf_layout({{"Sample one","1",true},{"Sample two","2",true}},cfg);
            VERIFY(layout.visible && layout.items.size()==2);
            render_ai_shelf(layout,backend);
            GdiFlush();
            VERIFY(GetPixel(dc,layout.outer_rect.x+3,layout.outer_rect.y+3)==
                rgb_to_colorref(layout.palette.bg_rgb));
            const auto& row=layout.items.front();
            VERIFY(GetPixel(dc,row.badge_rect.x+2,row.badge_rect.y+2)==
                rgb_to_colorref(layout.palette.badge_bg_rgb));
            VERIFY(GetPixel(dc,0,0)==sentinel);
            bool glyph=false;
            for (int y=row.text_rect.y+2;y<row.text_rect.bottom()-2&&!glyph;++y)
                for (int x=row.text_rect.x+2;x<row.text_rect.right()-2;++x)
                    if (GetPixel(dc,x,y)!=rgb_to_colorref(layout.palette.item_bg_rgb)) { glyph=true; break; }
            VERIFY(glyph);
            VERIFY(GetCurrentObject(dc,OBJ_PEN)==pen && GetCurrentObject(dc,OBJ_BRUSH)==brush);
            VERIFY(GetTextColor(dc)==RGB(20,30,40) && GetBkMode(dc)==OPAQUE);
            VERIFY(FillRect(dc,&whole,fill));
            render_ai_shelf(compute_ai_shelf_layout({},cfg),backend);
            GdiFlush();
            VERIFY(GetPixel(dc,layout.outer_rect.x+3,layout.outer_rect.y+3)==sentinel);
        }
    }
    SelectObject(dc,oldFont);
    SelectObject(dc,oldBitmap);
    DeleteObject(bitmap); DeleteObject(fill); DeleteDC(dc);
    std::cout<<"GDI shelf bitmap pixels, glyphs, hidden rendering and HDC state PASS (3 DPI, 2 palettes)\n";
    return 0;
}
