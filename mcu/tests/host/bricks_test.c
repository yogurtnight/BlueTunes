// The brick game, played by a careful player, a clumsy one and nobody.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "lang.h"
#include "nvs.h"
#include "audio_ui.h"
#include "../../components/osd/system/bricks.c"

static bool Visible = true, IsFast;
static uint16_t Held;
static lv_obj_t *Screen;
bool OSD_IsVisible(void) { return Visible; }
void OSD_SetFast(bool On) { IsFast = On; }
uint16_t Button_GetHeld(void) { return Held; }
const AudioUIBackend_t *AudioUI_GetBackend(void) { return NULL; }
// The saved high score of Bricks
static uint16_t SavedScore;
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { (void)a; (void)b; *c = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_u16(nvs_handle_t h, const char *k, uint16_t *p) { (void)h; assert(strcmp(k, "bricks") == 0); *p = SavedScore; return ESP_OK; }
esp_err_t nvs_set_u16(nvs_handle_t h, const char *k, uint16_t v) { (void)h; assert(strcmp(k, "bricks") == 0); SavedScore = v; return ESP_OK; }

static void Pass(void) { Draw(Screen, lv_color_hex(0xff3399)); }
static bool Press(Button_t Button) { const bool Stays = OnButton(Button); if (Stays) Pass(); return Stays; }

static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pPixels)
{
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x)
            Frame[y * 160 + x] = *pPixels++;
    lv_disp_flush_ready(pDrv);
}

static void Snapshot(const char *Name)
{
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512];
    snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, Name);
    FILE *pFile = fopen(Path, "wb");
    assert(pFile);
    fprintf(pFile, "P6\n160 144\n255\n");
    for (int i = 0; i < 160 * 144; ++i)
    {
        const uint32_t c = lv_color_to32(Frame[i]);
        const unsigned char Rgb[3] = {(c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF};
        fwrite(Rgb, 1, 3, pFile);
    }
    fclose(pFile);
}

static lv_obj_t *Text(lv_obj_t *pObj, const char *Value)
{
    lv_obj_update_layout(pObj);     // LONG_DOT labels shorten their text until laid out
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) &&
        strcmp(lv_label_get_text(pObj), Value) == 0) return pObj;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i)
    {
        lv_obj_t *pFound = Text(lv_obj_get_child(pObj, i), Value);
        if (pFound != NULL) return pFound;
    }
    return NULL;
}

static void CheckPicture(void)      // what was drawn piece by piece is what a full redraw gives
{
    static lv_color_t Pieces[160 * 144];
    lv_refr_now(NULL);
    memcpy(Pieces, Frame, sizeof(Pieces));
    lv_obj_invalidate(Screen);
    lv_refr_now(NULL);
    assert(memcmp(Pieces, Frame, sizeof(Pieces)) == 0);
}


static int Bricks(void) { int n = 0; for (int r = 0; r < kRows; ++r) for (int c = 0; c < kColumns; ++c) n += (G.Wall[r] >> c) & 1; return n; }

// Follows the ball, Miss pixels off at most; until the game is over or level Most.
static unsigned PlayGame(int Miss, unsigned Most, unsigned Frame_ms, long *pTime)
{
    long Frames = 0; float Off = 0; unsigned Level = 0; float LastY = 0;
    *pTime = 0;
    assert(Press(kButton_A) && G.State == kState_Ready && G.Score == 0 && G.Lives == kLives && G.Level == 1 && IsFast);
    while (G.State != kState_Over && G.Level <= Most)
    {
        if (G.Level != Level)
        {
            char Name[30]; Level = G.Level;
            assert(G.State == kState_Ready && Bricks() > 20);
            snprintf(Name, sizeof(Name), "b-level-%02u", Level); if (Level <= 6 && Miss == 0) Snapshot(Name);
        }
        if (G.State == kState_Ready) assert(Press(kButton_A) && G.State == kState_Playing);
        if (G.SpeedY < 0 && LastY >= 0) Off = (float)(rand() % 21 - 10) + (Miss ? (float)(rand() % (2 * Miss + 1) - Miss) : 0);
        LastY = G.SpeedY;
        const float Want = G.BallX + kBall / 2.0f + Off - kPaddleW / 2.0f;
        Held = Want < G.PaddleX - 2 ? 1u << kButton_Left : Want > G.PaddleX + 2 ? 1u << kButton_Right : 0;
        const int Before = Bricks(); const uint32_t Points = G.Score; const unsigned Was = G.Level;
        lv_tick_inc(Frame_ms); *pTime += Frame_ms;
        Pass();
        if (G.Level == Was) assert(Bricks() <= Before && (Bricks() < Before) == (G.Score > Points));
        assert(G.PaddleX >= 0 && G.PaddleX <= kOSD_Width_px - kPaddleW && G.BallX >= 0 && G.BallX <= kOSD_Width_px - kBall && G.BallY >= kTop && G.BallY < kBottom + 4);
        assert(G.State != kState_Playing || (G.SpeedY != 0 && G.SpeedY <= kTopSpeed && G.SpeedY >= -kTopSpeed));
        if (++Frames % 41 == 0) CheckPicture();
        if (Frames == 700 && Miss == 0) Snapshot("b-playing");
        assert(*pTime < 6000000);
    }
    Held = 0;
    return G.Level;
}

int main(void)
{
    lv_init();
    OSD_Common_Init();
    static lv_disp_draw_buf_t DrawBuffer;
    lv_disp_draw_buf_init(&DrawBuffer, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t Driver;
    lv_disp_drv_init(&Driver);
    Driver.hor_res = 160; Driver.ver_res = 144; Driver.draw_buf = &DrawBuffer; Driver.flush_cb = Flush;
    lv_disp_drv_register(&Driver);
    Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0x000000), 0);

    char Name[30]; long Time;
    assert(Open()); Pass();
    assert(G.State == kState_Start && !IsFast && Text(Screen, "Bricks"));
    // Careful: through every kind of wall
    for (int k = 0; k < 3; ++k)
    {
        const unsigned Level = PlayGame(0, 11, k == 0 ? 16 : k == 1 ? 20 : 33, &Time);
        printf("careful: level %u, %u points, %ld s\n", Level, (unsigned)G.Score, Time / 1000);
        assert(Level >= 6);
        const uint16_t Points = (uint16_t)G.Score, Old = SavedScore;
        Close(); assert(!IsFast && SavedScore == (Points > Old ? Points : Old));
        assert(Open()); Pass(); assert(G.Best == SavedScore);
    }
    Snapshot("b-start");
    for (int k = 0; k < 4; ++k)
    {
        const unsigned Level = PlayGame(14 + 2 * k, 99, 20, &Time);
        printf("clumsy (%d px): level %u, %u points, %ld s\n", 14 + 2 * k, Level, (unsigned)G.Score, Time / 1000);
        assert(G.State == kState_Over && !IsFast && strstr(lv_label_get_text(G.pText), G.NewBest ? "New best!" : "Game over") != NULL);
    }
    SavedScore = 10; Close(); assert(Open()); Pass();
    assert(Press(kButton_A));
    while (G.State != kState_Over) { if (G.State == kState_Ready) (void)Press(kButton_A); lv_tick_inc(20); Pass(); }   // nobody at the paddle
    assert(G.NewBest && SavedScore == G.Score && strstr(lv_label_get_text(G.pText), "New best!") != NULL); Snapshot("b-best");
    // Pauses
    assert(Press(kButton_A) && Press(kButton_A) && G.State == kState_Playing);
    for (int k = 0; k < 40; ++k) { lv_tick_inc(20); Pass(); }
    for (int Way = 0; Way < 3; ++Way)
    {
        if (Way < 2) assert(Press(Way == 0 ? kButton_B : kButton_Start));
        else { Visible = false; for (int k = 0; k < 20; ++k) { lv_tick_inc(20); Pass(); } Visible = true; }
        assert(G.State == kState_Paused && !IsFast && Text(Screen, "Paused"));
        if (Way == 0) Snapshot("b-paused");
        const float X = G.BallX, Y = G.BallY;
        for (int k = 0; k < 50; ++k) { lv_tick_inc(100); Pass(); }
        assert(G.BallX == X && G.BallY == Y && Press(kButton_A) && G.State == kState_Playing);
        CheckPicture();
    }
    assert(Press(kButton_B) && !OnButton(kButton_B));
    Close(); Close();
    assert(lv_obj_get_child_cnt(Screen) == 0);
    for (int L = 0; L < kNumLangs; ++L)
    {
        OSD_SetLanguage(L); SavedScore = 12340; assert(Open()); Pass(); (void)Press(kButton_A);
        snprintf(Name, sizeof(Name), "b-ready-%02d", L); Snapshot(Name);
        while (G.State != kState_Over) { if (G.State == kState_Ready) (void)Press(kButton_A); lv_tick_inc(20); Pass(); }
        snprintf(Name, sizeof(Name), "b-over-%02d", L); Snapshot(Name);
        Close();
    }
    puts("PASS: brick game");
    return 0;
}
