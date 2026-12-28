#include "px_draw.h"

#include "osd.h"
#include "osd_shared.h"

lv_obj_t *Px_Screen(lv_obj_t *pParent, lv_event_cb_t fnDraw)
{
    lv_obj_t *p = lv_obj_create(pParent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, 0, 0);
    lv_obj_set_size(p, kOSD_Width_px, kOSD_Height_px);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(p, fnDraw, LV_EVENT_DRAW_MAIN, NULL);
    return p;
}

void Px_Fill(lv_draw_ctx_t *pDraw, int X, int Y, int Width, int Height, lv_color_t Color)
{
    if (Width <= 0 || Height <= 0) return;
    const lv_area_t Area = { (lv_coord_t)X, (lv_coord_t)Y, (lv_coord_t)(X + Width - 1), (lv_coord_t)(Y + Height - 1) };
    lv_draw_rect_dsc_t Dsc;
    lv_draw_rect_dsc_init(&Dsc);
    Dsc.bg_color = Color;
    lv_draw_rect(pDraw, &Dsc, &Area);
}

void Px_CharSized(lv_draw_ctx_t *pDraw, int X, int Y, int Width, int Height, int Stroke, char Char, lv_color_t Color)
{
    //  aaa
    // f   b
    //  ggg
    // e   c
    //  ddd
    enum { a = 1, b = 2, c = 4, d = 8, e = 16, f = 32, g = 64 };
    static const uint8_t kDigits[10] = {
        a|b|c|d|e|f, b|c, a|b|g|e|d, a|b|g|c|d, f|g|b|c, a|f|g|c|d, a|f|g|e|c|d, a|b|c, a|b|c|d|e|f|g, a|b|c|d|f|g,
    };
    const int Half = Height / 2;
    if (Char == ':')
    {
        Px_Fill(pDraw, X + (Width - Stroke) / 2, Y + Half / 2, Stroke, Stroke, Color);
        Px_Fill(pDraw, X + (Width - Stroke) / 2, Y + Height - Half / 2 - Stroke, Stroke, Stroke, Color);
        return;
    }
    const uint8_t On = Char >= '0' && Char <= '9' ? kDigits[Char - '0'] : Char == '-' ? g :
                       Char == 'E' ? a|f|g|e|d : Char == 'r' ? e|g : Char == 'o' ? c|d|e|g : 0;
    if (On & a) Px_Fill(pDraw, X, Y, Width, Stroke, Color);
    if (On & g) Px_Fill(pDraw, X, Y + Half - Stroke / 2, Width, Stroke, Color);
    if (On & d) Px_Fill(pDraw, X, Y + Height - Stroke, Width, Stroke, Color);
    if (On & f) Px_Fill(pDraw, X, Y, Stroke, Half, Color);
    if (On & b) Px_Fill(pDraw, X + Width - Stroke, Y, Stroke, Half, Color);
    if (On & e) Px_Fill(pDraw, X, Y + Half, Stroke, Half, Color);
    if (On & c) Px_Fill(pDraw, X + Width - Stroke, Y + Half, Stroke, Half, Color);
}

void Px_Char(lv_draw_ctx_t *pDraw, int X, int Y, char Char, lv_color_t Color)
{
    Px_CharSized(pDraw, X, Y, kPx_CharW, kPx_CharH, 2, Char, Color);
}

void Px_Bitmap(lv_draw_ctx_t *pDraw, int X, int Y, const uint8_t *pRows, int Rows, lv_color_t Color)
{
    for (int Row = 0; Row < Rows; ++Row)
        for (int Col = 0; Col < 8; ++Col)
        {
            int End = Col;
            while (End < 8 && (pRows[Row] & (0x80 >> End)) != 0) ++End;
            Px_Fill(pDraw, X + Col, Y + Row, End - Col, 1, Color);
            Col = End;
        }
}

void Px_Changed(lv_obj_t *pScreen, int X, int Y, int Width, int Height)
{
    const lv_area_t Area = { (lv_coord_t)X, (lv_coord_t)Y, (lv_coord_t)(X + Width - 1), (lv_coord_t)(Y + Height - 1) };
    lv_obj_invalidate_area(pScreen, &Area);
}

void Px_Moved(lv_obj_t *pScreen, int *pX, int *pY, int X, int Y, int Width, int Height)
{
    if (*pX == X && *pY == Y) return;
    Px_Changed(pScreen, *pX, *pY, Width, Height);
    Px_Changed(pScreen, X, Y, Width, Height);
    *pX = X;
    *pY = Y;
}

lv_obj_t *Px_Label(lv_obj_t *pScreen, int Y, uint32_t Color)
{
    enum { kX = 14 };
    lv_obj_t *pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    lv_obj_set_style_text_color(pLabel, lv_color_hex(Color), 0);
    lv_obj_set_style_text_align(pLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(pLabel, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(pLabel, LV_OPA_COVER, 0);
    lv_obj_set_pos(pLabel, kX, Y);
    lv_obj_set_width(pLabel, kOSD_Width_px - 2 * kX);
    lv_label_set_text(pLabel, "");
    lv_obj_add_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
    return pLabel;
}

void Px_SetLabel(lv_obj_t *pLabel, const char *pText)
{
    if (pText == NULL || pText[0] == '\0')
    {
        lv_obj_add_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    OSD_SetText(pLabel, pText);
    lv_obj_clear_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
}
