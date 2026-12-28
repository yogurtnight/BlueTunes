#pragma once

// Drawing for the EXTRAS that draw themselves (games, the calculator, the clocks): plain
// rectangles and seven-segment characters, in a LV_EVENT_DRAW_MAIN handler.
// All positions are screen pixels.

#include "lvgl.h"

enum { kPx_CharW = 9, kPx_CharH = 18, kPx_CharStep = 12 };

// A full-screen black box that takes over from the menu; fnDraw paints it.
lv_obj_t *Px_Screen(lv_obj_t *pParent, lv_event_cb_t fnDraw);

void Px_Fill(lv_draw_ctx_t *pDraw, int X, int Y, int Width, int Height, lv_color_t Color);

// 0-9, '-', and the letters of "Error"; anything else is empty.
void Px_Char(lv_draw_ctx_t *pDraw, int X, int Y, char Char, lv_color_t Color);

// The same in any size: strokes of Stroke pixels. ':' is two dots in the middle.
void Px_CharSized(lv_draw_ctx_t *pDraw, int X, int Y, int Width, int Height, int Stroke, char Char, lv_color_t Color);

// One byte a row, the left pixel in bit 7.
void Px_Bitmap(lv_draw_ctx_t *pDraw, int X, int Y, const uint8_t *pRows, int Rows, lv_color_t Color);

// Paints a part again (a few changed parts cost less than all of it).
void Px_Changed(lv_obj_t *pScreen, int X, int Y, int Width, int Height);
// Something that was drawn at *pX, *pY is at X, Y now.
void Px_Moved(lv_obj_t *pScreen, int *pX, int *pY, int X, int Y, int Width, int Height);

// An empty label across the screen in the name font, on black.
lv_obj_t *Px_Label(lv_obj_t *pScreen, int Y, uint32_t Color);
// NULL or "": hidden.
void Px_SetLabel(lv_obj_t *pLabel, const char *pText);
