#include "gfx.h"

#include "osd.h"
#include "countdown.h"

static lv_style_t Background;
static lv_obj_t *pDisplayObj;

#define BG_COLOR 0xFF00FF

typedef struct
{
    lv_obj_t *pScreen;
} TimerCtx_t;

static TimerCtx_t _Ctx;

// The display now redraws only what changed (see the strip rendering in
// main.c), but other code can show the menu over a stale FPGA framebuffer.
// Repaint everything when the menu appears, and all of it again about twice a
// second while it's up: one strip at a time, so a button press never waits for
// a whole repaint.
enum { kStripRows = 16, kStrips = kOSD_Height_px / kStripRows, kStripPeriod_ms = 500 / kStrips };

static void anim_timer_cb(lv_timer_t *timer)
{
    TimerCtx_t *timer_ctx = (TimerCtx_t *) timer->user_data;
    lv_obj_t *pScreen = timer_ctx->pScreen;
    static bool WasVisible;
    static uint32_t LastRepaint;

    OSD_HandleInputs();
    OSD_Draw(pScreen);
    Countdown_Poll(lv_layer_top());

    const bool Visible = OSD_IsVisible();
    static uint8_t NextStrip;
    if (Visible && !WasVisible)
    {
        lv_obj_invalidate(lv_scr_act());
        LastRepaint = lv_tick_get();
    }
    else if (Visible && lv_tick_elaps(LastRepaint) >= kStripPeriod_ms)
    {
        const lv_area_t Strip = { 0, NextStrip * kStripRows, kOSD_Width_px - 1, (NextStrip + 1) * kStripRows - 1 };
        lv_obj_invalidate_area(lv_scr_act(), &Strip);
        NextStrip = (uint8_t)((NextStrip + 1) % kStrips);
        LastRepaint = lv_tick_get();
    }
    WasVisible = Visible;
}

void Gfx_Start(lv_obj_t *const pScreen)
{
    // Initialize a tile that act as pages
    pDisplayObj = lv_tileview_create(pScreen);
    lv_obj_align(pDisplayObj, LV_ALIGN_TOP_RIGHT, 0, 0);

    // Create style to manipulate objects characteristics implicitly
    lv_style_init(&Background);

    // Change background color
    lv_obj_add_style(pDisplayObj, &Background, 0);
    lv_style_set_bg_color(&Background, lv_color_hex(BG_COLOR));

    _Ctx.pScreen = pScreen;

    // Create timer for animation
    lv_timer_create(anim_timer_cb, 20, &_Ctx);
}
