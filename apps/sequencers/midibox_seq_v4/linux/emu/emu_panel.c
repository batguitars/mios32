// $Id$
/*
 * Linux emulation: SDL2 front panel
 *
 * Draws the two 2x40 LCDs, the 16 GP encoders with buttons and dual-colour
 * LEDs, the datawheel, the BPM encoder and the control buttons with LEDs.
 *
 * Buttons and LEDs are looked up at runtime in the firmware's hardware
 * configuration (seq_hwcfg_button / seq_hwcfg_led, set up by seq_hwcfg.c
 * and optionally changed by MBSEQ_HW.V4). A button which isn't connected
 * (DIN pin not inside the scanned SR chain, or no wired BLM8X8 matrix) is
 * hidden (EMU_PANEL_ShowUnconnected(1), --show-unconnected: greyed out
 * instead); its LED is still shown if the LED is connected.
 *
 * Below the panel, the virtual 16x4 BLM, the TPD and (right of the TPD) the
 * tempo encoder with the 4 digit BPM display are shown when they are
 * enabled (--blm/--tpd/--bpm or MBSEQ_HW.V4, see emu_matrix.c).
 *
 * Mouse:
 *   left button on a button     press while held
 *   right button on a button    latch / unlatch (to hold e.g. SELECT or FAST
 *                               while clicking another button)
 *   wheel over an encoder       turn (one step per notch)
 *   drag an encoder up/down     turn
 *
 * Keyboard (keys hold the button while pressed, so combinations like
 * SELECT + GP work; F12 or ? shows the list in the window):
 *   Space        Play / Stop (toggles)
 *   1..8, Q..I   GP buttons 1..16
 *   F1..F4       Track 1..4,  Shift+F1..F4  Group 1..4
 *   Esc / Enter / Tab   Exit / Select / Menu
 *   Left/Right   datawheel,  Up/Down  Up/Down buttons
 *   + / -        tempo (typed characters, any keyboard layout)
 *   Shift        Fast (tap if FAST toggles - the default -, else held)
 *   Ctrl+C / Ctrl+V / Del   Copy / Paste / Clear
 *
 * Runs in the main thread; the firmware runs in the task threads. LEDs and
 * LCD contents are read without locking (display only, like the hardware
 * which samples the shift registers asynchronously).
 */

#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <SDL.h>

#include <mios32.h>
#include "seq_hwcfg.h"
#include <seq_bpm.h>
#include "tasks.h"

#include "emu.h"

extern volatile u8 mios32_srio_dout[MIOS32_SRIO_NUM_DOUT_PAGES][MIOS32_SRIO_NUM_SR];


/////////////////////////////////////////////////////////////////////////////
// Geometry (logical pixels; the window can be resized, it is scaled)
/////////////////////////////////////////////////////////////////////////////

#define LCD_DOT        2                     // size of one LCD pixel
#define LCD_CHAR_W     (6*LCD_DOT)           // 5 dots + gap
#define LCD_CHAR_H     (9*LCD_DOT)           // 8 dots + gap
#define LCD_BORDER     8
#define LCD_W          (2*LCD_BORDER + EMU_LCD_COLUMNS*LCD_CHAR_W)
#define LCD_H          (2*LCD_BORDER + EMU_LCD_LINES*LCD_CHAR_H)
#define LCD_GAP        24
#define MARGIN_X       40
#define LCD_Y          24

#define COL_PITCH      (5*LCD_CHAR_W)        // one GP column = 5 LCD characters
#define BTN_W          52
#define BTN_H          28
#define ENC_R          17
#define WHEEL_R        34

#define GP_ENC_Y       (LCD_Y + LCD_H + 44)
#define GP_LED_Y       (GP_ENC_Y + ENC_R + 16)
#define GP_BTN_Y       (GP_LED_Y + 12)
// selection row (DIRECT_TRACK1..16, e.g. MIDIphy) below the GP buttons:
// only shown if connected (sel_row_h = 0 otherwise)
#define SEL_LED_Y      (GP_BTN_Y + BTN_H + 14)
#define SEL_BTN_Y      (SEL_LED_Y + 9)
#define SEL_BTN_H      22
#define SEL_ROW_H      46
static int sel_row_h;
#define ROW_Y(r)       (GP_BTN_Y + BTN_H + 64 + sel_row_h + (r)*58)
// 4th button row (EXTRA_ROW: Loop, Record, Live, ... of the MIDIphy and Wilba
// configs): only shown if one of its buttons/LEDs is connected
#define EXTRA_ROW      3
static int extra_row;                 // 1 if shown

#define PANEL_W        (2*MARGIN_X + 2*LCD_W + LCD_GAP)
#define PANEL_BASE_H   (ROW_Y(3 + extra_row) + 16)

// virtual BLM/TPD section below the panel
#define EXT_Y          (PANEL_BASE_H + 30)
#define EXT_H          (30 + 4*BLM_PITCH + 24)
#define BLM_PITCH      28
#define BLM_CELL       22
#define BLM_X          (MARGIN_X + LCD_BORDER + 24)
#define TPD_PITCH      14
#define TPD_X          (MARGIN_X + LCD_W + LCD_GAP + LCD_BORDER + 24)
#define TEMPO_X        (TPD_X + 16*TPD_PITCH + 44)   // right of the TPD
#define TEMPO_Y        (EXT_Y + 30 + 2*BLM_PITCH - 10) // centre line

static int panel_h;                   // set by EMU_PANEL_Init()
static int ext_visible;
static int ext_reserved;              // the window has room for the BLM/TPD section
#define PANEL_H        panel_h

// CV/gate monitor (--cv) at the bottom: 2 rows of 16 channels, clock outputs
static int cv_visible;
#define CV_Y           ((ext_reserved ? (EXT_Y + EXT_H) : PANEL_BASE_H) + 30)
#define CV_GRID_Y      (CV_Y + 24)
#define CV_PITCH       ((PANEL_W - 2*MARGIN_X) / 16)
#define CV_CELL_H      60
#define CV_CLK_Y       (CV_GRID_Y + 2*CV_CELL_H + 6)
#define CV_H           (30 + 24 + 2*CV_CELL_H + 6 + 26) // incl. the gap above

// window height for the visible sections
static int content_h(void)
{
  return (ext_reserved ? (EXT_Y + EXT_H) : PANEL_BASE_H) + (cv_visible ? CV_H : 0);
}

// x centre of column 0..15 (aligned with the GP encoders below the LCDs)
static int col_x(float col)
{
  int lcd = col >= 8 ? 1 : 0;
  return MARGIN_X + lcd*(LCD_W + LCD_GAP) + LCD_BORDER + (int)((col - lcd*8) * COL_PITCH) + COL_PITCH/2;
}


/////////////////////////////////////////////////////////////////////////////
// Panel elements
/////////////////////////////////////////////////////////////////////////////

typedef struct {
  const char *label;
  const u16 *din;    // &seq_hwcfg_button.xxx
  const u16 *led;    // &seq_hwcfg_led.xxx or NULL
  float col;
  int row;           // -1: GP button row, 0..2: control rows
  int gp;            // GP button number (0..15) for the GP LED, else -1
  int blm_row;       // BLM cell: row 0..3 and column 0..15 (din == NULL)
  int blm_col;
  // state
  SDL_Rect rect;
  int pressed;       // currently held by the mouse
  int latched;       // held by right click
  u32 press_ms;
  int release_pending;
} panel_button_t;

typedef struct {
  const char *label;
  u32 encoder;       // 0 = datawheel, 1..16 = GP, 17 = BPM
  int x, y, r;
  float angle;       // visual feedback
} panel_encoder_t;

#define B(label, field, ledfield, col, row) \
  { label, &seq_hwcfg_button.field, ledfield, col, row, -1 }

static panel_button_t buttons[] = {
  // row 0
  B("Group1", group[0], &seq_hwcfg_led.group[0], 0, 0),
  B("Group2", group[1], &seq_hwcfg_led.group[1], 1, 0),
  B("Group3", group[2], &seq_hwcfg_led.group[2], 2, 0),
  B("Group4", group[3], &seq_hwcfg_led.group[3], 3, 0),
  B("Edit",   edit,     &seq_hwcfg_led.edit,     4, 0),
  B("Mute",   mute,     &seq_hwcfg_led.mute,     5, 0),
  B("Pattern",pattern,  &seq_hwcfg_led.pattern,  6, 0),
  B("Song",   song,     &seq_hwcfg_led.song,     7, 0),
  B("Utility",utility,  &seq_hwcfg_led.utility,  8, 0),
  B("Copy",   copy,     &seq_hwcfg_led.copy,     9, 0),
  B("Paste",  paste,    &seq_hwcfg_led.paste,   10, 0),
  B("Clear",  clear,    &seq_hwcfg_led.clear,   11, 0),
  B("Menu",   menu,     &seq_hwcfg_led.menu,    12, 0),
  B("Select", select,   &seq_hwcfg_led.select,  13, 0),
  B("Exit",   exit,     &seq_hwcfg_led.exit,    14, 0),
  // row 1
  B("Track1", track[0], &seq_hwcfg_led.track[0], 0, 1),
  B("Track2", track[1], &seq_hwcfg_led.track[1], 1, 1),
  B("Track3", track[2], &seq_hwcfg_led.track[2], 2, 1),
  B("Track4", track[3], &seq_hwcfg_led.track[3], 3, 1),
  B("Solo",   solo,     &seq_hwcfg_led.solo,     4, 1),
  B("Fast",   fast,     &seq_hwcfg_led.fast,     5, 1),
  B("All",    all,      &seq_hwcfg_led.all,      6, 1),
  B("StepVw", step_view,&seq_hwcfg_led.step_view,7, 1),
  B("Scrub",  scrub,    &seq_hwcfg_led.scrub,    8, 1),
  B("Metro",  metronome,&seq_hwcfg_led.metronome,9, 1),
  B("Tempo",  tempo_preset,&seq_hwcfg_led.tempo_preset,10, 1),
  B("Mixer",  mixer,    &seq_hwcfg_led.mixer,   11, 1),
  B("Bookmk", bookmark, &seq_hwcfg_led.bookmark,12, 1),
  B("Fast2",  fast2,    &seq_hwcfg_led.fast2,   13, 1),
  B("Up",     up,       &seq_hwcfg_led.up,      14, 1),
  // row 2
  B("Par A",  par_layer[0], &seq_hwcfg_led.par_layer[0], 0, 2),
  B("Par B",  par_layer[1], &seq_hwcfg_led.par_layer[1], 1, 2),
  B("Par C",  par_layer[2], &seq_hwcfg_led.par_layer[2], 2, 2),
  B("ParSel", par_layer_sel,&seq_hwcfg_led.par_layer_sel,3, 2),
  B("Trg A",  trg_layer[0], &seq_hwcfg_led.trg_layer[0], 4, 2),
  B("Trg B",  trg_layer[1], &seq_hwcfg_led.trg_layer[1], 5, 2),
  B("Trg C",  trg_layer[2], &seq_hwcfg_led.trg_layer[2], 6, 2),
  B("TrgSel", trg_layer_sel,&seq_hwcfg_led.trg_layer_sel,7, 2),
  B("TrkSel", track_sel,    &seq_hwcfg_led.track_sel,    8, 2),
  B("Rew",    rew,      &seq_hwcfg_led.rew,      9, 2),
  B("Fwd",    fwd,      &seq_hwcfg_led.fwd,     10, 2),
  B("Stop",   stop,     &seq_hwcfg_led.stop,    11, 2),
  B("Pause",  pause,    &seq_hwcfg_led.pause,   12, 2),
  B("Play",   play,     &seq_hwcfg_led.play,    13, 2),
  B("Down",   down,     &seq_hwcfg_led.down,    14, 2),
  // row 3 (EXTRA_ROW, only shown if connected)
  B("Phrase", phrase,   &seq_hwcfg_led.phrase,   4, 3),
  B("InsSel", ins_sel,  &seq_hwcfg_led.ins_sel,  5, 3),
  B("Move",   move,     &seq_hwcfg_led.move,     6, 3),
  B("Scroll", scroll,   &seq_hwcfg_led.scroll,   7, 3),
  B("Loop",   loop,     &seq_hwcfg_led.loop,     9, 3),
  B("Record", record,   &seq_hwcfg_led.record,  10, 3),
  B("Live",   live,     &seq_hwcfg_led.live,    11, 3),
  B("SaveAll",save_all, NULL,                   13, 3),
};
#define NUM_BUTTONS ((int)(sizeof(buttons)/sizeof(buttons[0])))

static panel_button_t gp_buttons[16];
static panel_button_t sel_buttons[16];  // DIRECT_TRACK1..16 (only if sel_row_h)
static panel_button_t blm_cells[4*16];
static panel_encoder_t encoders[18];

static int help_visible;              // keyboard help overlay (F12)
static int show_unconnected;          // greyed out instead of hidden (--show-unconnected)
static void draw_help(void);

static SDL_Window *window;
static SDL_Renderer *renderer;
static int panel_ready;

// textures: drawing thousands of small rectangles per frame would take CPU
// time away from the sequencer threads
static SDL_Texture *font_tex;               // 16x16 glyphs of 6x8 pixels, white
static SDL_Texture *lcd_tex[EMU_LCD_NUM];   // streaming, LCD_W x LCD_H
#define NUM_CIRCLES 8
static struct { int r; SDL_Texture *tex; } circles[NUM_CIRCLES];

// mouse interaction
static panel_button_t *mouse_button;     // button held by the left mouse button
static panel_encoder_t *drag_encoder;
static int drag_last_y;
static int mouse_x = -1, mouse_y = -1; // last position (logical coordinates)

#define MIN_PRESS_MS 30  // a click must survive at least one SRIO scan + debouncing


static int button_available(panel_button_t *b)
{
  if( !b->din )
    return ext_visible && EMU_MATRIX_BLMActive();
  return EMU_INPUT_ButtonAvailable(*b->din);
}

static u32 now_ms(void)
{
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (u32)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}


/////////////////////////////////////////////////////////////////////////////
// Drawing helpers
/////////////////////////////////////////////////////////////////////////////

static void color(u8 r, u8 g, u8 b)
{
  SDL_SetRenderDrawColor(renderer, r, g, b, 255);
}

static void fill_rect(int x, int y, int w, int h)
{
  SDL_Rect rc = { x, y, w, h };
  SDL_RenderFillRect(renderer, &rc);
}

// white anti-aliased disc, cached per radius, tinted with the draw colour
static SDL_Texture *circle_texture(int r)
{
  int i;
  for(i=0; i<NUM_CIRCLES && circles[i].tex; ++i)
    if( circles[i].r == r )
      return circles[i].tex;
  if( i >= NUM_CIRCLES )
    return NULL;

  int size = 2*r + 2;
  SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
  if( !surf )
    return NULL;
  for(int y=0; y<size; ++y)
    for(int x=0; x<size; ++x) {
      // 4x4 supersampling
      int cover = 0;
      for(int sy=0; sy<4; ++sy)
        for(int sx=0; sx<4; ++sx) {
          float fx = x + (sx + 0.5f)/4 - (r + 1), fy = y + (sy + 0.5f)/4 - (r + 1);
          if( fx*fx + fy*fy <= (float)(r*r) + r )
            ++cover;
        }
      ((u32 *)((u8 *)surf->pixels + y*surf->pitch))[x] = ((u32)(cover*255/16) << 24) | 0xffffff;
    }
  circles[i].tex = SDL_CreateTextureFromSurface(renderer, surf);
  circles[i].r = r;
  SDL_FreeSurface(surf);
  SDL_SetTextureBlendMode(circles[i].tex, SDL_BLENDMODE_BLEND);
  return circles[i].tex;
}

static void fill_circle(int cx, int cy, int r)
{
  SDL_Texture *tex = circle_texture(r);
  u8 cr, cg, cb, ca;
  if( !tex )
    return;
  SDL_GetRenderDrawColor(renderer, &cr, &cg, &cb, &ca);
  SDL_SetTextureColorMod(tex, cr, cg, cb);
  SDL_Rect dst = { cx - r - 1, cy - r - 1, 2*r + 2, 2*r + 2 };
  SDL_RenderCopy(renderer, tex, NULL, &dst);
}

// text with the 5x8 LCD font
static int text_width(const char *s, int scale)
{
  return (int)strlen(s) * 6 * scale - scale;
}

static SDL_Texture *font_texture_create(void)
{
  u8 rows[8];
  SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, 16*6, 16*8, 32, SDL_PIXELFORMAT_ARGB8888);
  SDL_Texture *tex;
  if( !surf )
    return NULL;
  SDL_FillRect(surf, NULL, 0x00ffffff);
  for(int c=0; c<256; ++c) {
    EMU_LCD_FontGlyphGet((u8)c, rows);
    for(int row=0; row<8; ++row)
      for(int col=0; col<5; ++col)
        if( rows[row] & (0x10 >> col) ) {
          SDL_Rect px = { (c % 16)*6 + col, (c / 16)*8 + row, 1, 1 };
          SDL_FillRect(surf, &px, 0xffffffff);
        }
  }
  tex = SDL_CreateTextureFromSurface(renderer, surf);
  SDL_FreeSurface(surf);
  if( tex )
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
  return tex;
}

static void draw_text(const char *s, int x, int y, int scale)
{
  u8 cr, cg, cb, ca;
  if( !font_tex )
    return;
  SDL_GetRenderDrawColor(renderer, &cr, &cg, &cb, &ca);
  SDL_SetTextureColorMod(font_tex, cr, cg, cb);
  for(; *s; ++s, x += 6*scale) {
    u8 c = (u8)*s;
    SDL_Rect src = { (c % 16)*6, (c / 16)*8, 6, 8 };
    SDL_Rect dst = { x, y, 6*scale, 8*scale };
    SDL_RenderCopy(renderer, font_tex, &src, &dst);
  }
}

static void draw_text_centered(const char *s, int cx, int y, int scale)
{
  draw_text(s, cx - text_width(s, scale)/2, y, scale);
}

// -1: no LED, 0: off, 1: on
static int led_get(u16 pin)
{
  if( pin >= 256 )
    return EMU_MATRIX_Blm8x8LedGet(pin); // BLM8X8 matrix
  if( pin >= 8*MIOS32_SRIO_NUM_SR )
    return -1;
  s32 v = MIOS32_DOUT_PinGet(pin);
  return v < 0 ? -1 : v;
}

// GP LEDs: one SR for each 8 LEDs; sr is 1-based, 0 = disabled
static int gp_led_get(u16 sr_l, u16 sr_r, int gp)
{
  u16 sr = (gp < 8) ? sr_l : sr_r;
  if( !sr || sr > MIOS32_SRIO_NUM_SR )
    return -1;
  s32 v = MIOS32_DOUT_SRGet(sr-1);
  return v < 0 ? -1 : ((v >> (gp & 7)) & 1);
}


/////////////////////////////////////////////////////////////////////////////
// Layout
/////////////////////////////////////////////////////////////////////////////

// selection row: if a DIRECT_TRACK button is connected, or the selection
// LEDs exist (BLM8X8_DOUT_GP_MAPPING 3); returns its height
static int sel_row_wanted(void)
{
  for(int i=0; i<16; ++i) {
    int g, r;
    if( EMU_INPUT_ButtonAvailable(seq_hwcfg_button.direct_track[i]) || EMU_MATRIX_SelLedGet(i, &g, &r) == 0 )
      return SEL_ROW_H;
  }
  return 0;
}

// extra button row: if one of its buttons or LEDs is connected (or all
// buttons are shown, --show-unconnected)
static int led_get(u16 pin);
static int extra_row_wanted(void)
{
  if( show_unconnected )
    return 1;
  for(int i=0; i<NUM_BUTTONS; ++i)
    if( buttons[i].row == EXTRA_ROW &&
        (EMU_INPUT_ButtonAvailable(*buttons[i].din) || (buttons[i].led && led_get(*buttons[i].led) >= 0)) )
      return 1;
  return 0;
}

static void layout(void)
{
  for(int i=0; i<NUM_BUTTONS; ++i) {
    panel_button_t *b = &buttons[i];
    b->gp = -1;
    b->rect.x = col_x(b->col) - BTN_W/2;
    b->rect.y = ROW_Y(b->row);
    b->rect.w = BTN_W;
    b->rect.h = BTN_H;
  }

  for(int i=0; i<16; ++i) {
    panel_button_t *b = &gp_buttons[i];
    static char labels[16][4];
    snprintf(labels[i], sizeof(labels[i]), "%d", i+1);
    b->label = labels[i];
    b->din = &seq_hwcfg_button.gp[i];
    b->led = NULL;
    b->col = i;
    b->row = -1;
    b->gp = i;
    b->rect.x = col_x(i) - BTN_W/2;
    b->rect.y = GP_BTN_Y;
    b->rect.w = BTN_W;
    b->rect.h = BTN_H;

    encoders[1+i] = (panel_encoder_t){ NULL, 1+i, col_x(i), GP_ENC_Y, ENC_R, 0 };

    b = &sel_buttons[i];
    static char sel_labels[16][8];
    snprintf(sel_labels[i], sizeof(sel_labels[i]), "Sel%d", i+1);
    memset(b, 0, sizeof(*b));
    b->label = sel_labels[i];
    b->din = &seq_hwcfg_button.direct_track[i];
    b->led = NULL;
    b->col = i;
    b->row = -1;
    b->gp = -1;
    b->rect.x = col_x(i) - BTN_W/2;
    b->rect.y = SEL_BTN_Y;
    b->rect.w = BTN_W;
    b->rect.h = SEL_BTN_H;
  }

  for(int row=0; row<4; ++row)
    for(int col=0; col<16; ++col) {
      panel_button_t *b = &blm_cells[row*16 + col];
      memset(b, 0, sizeof(*b));
      b->label = "";
      b->din = NULL;
      b->gp = -1;
      b->blm_row = row;
      b->blm_col = col;
      b->rect.x = BLM_X + col*BLM_PITCH;
      b->rect.y = EXT_Y + 30 + row*BLM_PITCH;
      b->rect.w = BLM_CELL;
      b->rect.h = BLM_CELL;
    }

  // datawheel right of Up/Down, BPM encoder in row 1
  encoders[0]  = (panel_encoder_t){ "Data", 0, col_x(15), (ROW_Y(1) + ROW_Y(2) + BTN_H)/2, WHEEL_R, 0 };
  encoders[17] = (panel_encoder_t){ "BPM", 17, TEMPO_X + 4*15 + 40, TEMPO_Y, ENC_R + 4, 0 };
}


/////////////////////////////////////////////////////////////////////////////
// Rendering
/////////////////////////////////////////////////////////////////////////////

static void draw_lcd(int device, int x0, int y0)
{
  u8 bg[3], fg[3], rows[8];
  void *pixels;
  int pitch;

  if( !lcd_tex[device] || SDL_LockTexture(lcd_tex[device], NULL, &pixels, &pitch) != 0 )
    return;

  EMU_LCD_ColorsGet(device, bg, fg);
  u32 bg_px  = 0xff000000 | (bg[0] << 16) | (bg[1] << 8) | bg[2];
  u32 fg_px  = 0xff000000 | (fg[0] << 16) | (fg[1] << 8) | fg[2];
  // dimmed dots for "off" pixels, like a real LCD
  u32 off_px = 0xff000000 | (((bg[0]*7 + fg[0])/8) << 16) | (((bg[1]*7 + fg[1])/8) << 8) | ((bg[2]*7 + fg[2])/8);

  for(int y=0; y<LCD_H; ++y) {
    u32 *line = (u32 *)((u8 *)pixels + y*pitch);
    for(int x=0; x<LCD_W; ++x)
      line[x] = bg_px;
  }

  for(int line=0; line<EMU_LCD_LINES; ++line)
    for(int column=0; column<EMU_LCD_COLUMNS; ++column) {
      EMU_LCD_GlyphGet(device, line, column, rows);
      int cx = LCD_BORDER + column*LCD_CHAR_W;
      int cy = LCD_BORDER + line*LCD_CHAR_H;
      for(int row=0; row<8; ++row)
        for(int col=0; col<5; ++col) {
          u32 px = (rows[row] & (0x10 >> col)) ? fg_px : off_px;
          // dot with a 1 pixel gap
          for(int dy=0; dy<LCD_DOT - (LCD_DOT > 1); ++dy) {
            u32 *p = (u32 *)((u8 *)pixels + (cy + row*LCD_DOT + dy)*pitch) + cx + col*LCD_DOT;
            for(int dx=0; dx<LCD_DOT - (LCD_DOT > 1); ++dx)
              p[dx] = px;
          }
        }
    }

  SDL_UnlockTexture(lcd_tex[device]);
  SDL_Rect dst = { x0, y0, LCD_W, LCD_H };
  SDL_RenderCopy(renderer, lcd_tex[device], NULL, &dst);
}

static void draw_led(int cx, int cy, int state, u8 r, u8 g, u8 b)
{
  if( state < 0 )
    return;
  color(40, 40, 40);
  fill_circle(cx, cy, 5);
  if( state )
    color(r, g, b);
  else
    color(r/5, g/5, b/5);
  fill_circle(cx, cy, 4);
}

void EMU_PANEL_ShowUnconnected(int enable)
{
  show_unconnected = enable;
}

void EMU_PANEL_ShowCV(int enable)
{
  cv_visible = enable;
}

static void draw_button(panel_button_t *b)
{
  int available = button_available(b);
  int down = b->pressed || b->latched;

  if( b->row == EXTRA_ROW && !extra_row )
    return; // row not shown

  // LED above the button (also if only the LED is wired)
  if( b->led )
    draw_led(b->rect.x + b->rect.w/2, b->rect.y - 9, led_get(*b->led), 255, 60, 40);

  // unconnected buttons are hidden, like on a front panel without them
  // (or greyed out with --show-unconnected)
  if( !available && !show_unconnected )
    return;

  if( !available )
    color(45, 45, 48);
  else if( down )
    color(150, 150, 160);
  else
    color(95, 95, 105);
  SDL_RenderFillRect(renderer, &b->rect);

  if( b->latched ) {
    color(240, 200, 60);
    SDL_RenderDrawRect(renderer, &b->rect);
  }

  if( available )
    color(down ? 20 : 235, down ? 20 : 235, down ? 20 : 235);
  else
    color(90, 90, 90);
  draw_text_centered(b->label, b->rect.x + b->rect.w/2, b->rect.y + (b->rect.h - 8)/2, 1);
}

static void draw_encoder(panel_encoder_t *e)
{
  color(25, 25, 28);
  fill_circle(e->x, e->y, e->r + 2);
  color(70, 70, 78);
  fill_circle(e->x, e->y, e->r);

  // indicator
  float a = e->angle - (float)M_PI/2;
  color(230, 230, 230);
  SDL_RenderDrawLine(renderer, e->x + (int)(cosf(a)*e->r*0.3f), e->y + (int)(sinf(a)*e->r*0.3f),
                               e->x + (int)(cosf(a)*(e->r-2)),    e->y + (int)(sinf(a)*(e->r-2)));

  if( e->label ) {
    color(200, 200, 200);
    draw_text_centered(e->label, e->x, e->y + e->r + 6, 1);
  }
}

// 7-segment digit: segments as SEQ_LED_DigitPatternGet() (bit 6..0 = a..g, bit 7 = dot)
static void draw_7seg(int x, int y, u8 seg)
{
  const int w = 11, h = 22, t = 2;
  struct { int bit, x, y, w, h; } s[8] = {
    { 6, t, 0, w-2*t, t },           // a
    { 5, w-t, t, t, h/2-t },         // b
    { 4, w-t, h/2+1, t, h/2-t },     // c
    { 3, t, h, w-2*t, t },           // d
    { 2, 0, h/2+1, t, h/2-t },       // e
    { 1, 0, t, t, h/2-t },           // f
    { 0, t, h/2, w-2*t, t },         // g
    { 7, w+2, h, t, t },             // dot
  };
  for(int i=0; i<8; ++i) {
    if( seg & (1 << s[i].bit) )
      color(255, 40, 30);
    else
      color(38, 12, 11);
    fill_rect(x + s[i].x, y + s[i].y, s[i].w, s[i].h);
  }
}

static void draw_bpm_display(void)
{
  // right of the TPD, left of the tempo encoder
  int x0 = TEMPO_X, y0 = TEMPO_Y - 11;
  color(200, 200, 200);
  draw_text("Tempo", TEMPO_X - 2, EXT_Y + 8, 1);
  color(10, 10, 12);
  fill_rect(x0 - 4, y0 - 4, 4*15 + 6, 32);
  for(int d=0; d<4; ++d)
    draw_7seg(x0 + d*15, y0, EMU_MATRIX_BPMDigitGet(d));
}

static void draw_matrix_section(void)
{
  color(55, 56, 62);
  fill_rect(MARGIN_X, EXT_Y - 16, PANEL_W - 2*MARGIN_X, 2);

  if( EMU_MATRIX_BLMActive() ) {
    color(200, 200, 200);
    draw_text("BLM 16x4", BLM_X, EXT_Y + 8, 1);
    for(int row=0; row<4; ++row) {
      char label[4];
      snprintf(label, sizeof(label), "%d", row+1);
      color(160, 160, 160);
      draw_text(label, BLM_X - 16, EXT_Y + 30 + row*BLM_PITCH + (BLM_CELL-8)/2, 1);
      for(int col=0; col<16; ++col) {
        panel_button_t *b = &blm_cells[row*16 + col];
        int led = EMU_MATRIX_BLMLedGet(row, col);
        // the LED shines through the button: green, red, both = yellow
        u8 r = (led & 2) ? 255 : 0, g = (led & 1) ? 210 : 0;
        if( !led ) { r = 70; g = 70; }
        color(r, g, led ? 30 : 76);
        SDL_RenderFillRect(renderer, &b->rect);
        if( b->pressed || b->latched ) {
          color(240, 240, 240);
          SDL_RenderDrawRect(renderer, &b->rect);
          SDL_Rect inner = { b->rect.x+1, b->rect.y+1, b->rect.w-2, b->rect.h-2 };
          if( b->latched ) color(240, 200, 60);
          SDL_RenderDrawRect(renderer, &inner);
        }
      }
    }
  }

  if( EMU_MATRIX_TPDActive() ) {
    color(200, 200, 200);
    draw_text("TPD", TPD_X, EXT_Y + 8, 1);
    color(10, 10, 12);
    fill_rect(TPD_X - 6, EXT_Y + 24, 16*TPD_PITCH + 12, 8*TPD_PITCH + 12);
    for(int row=0; row<8; ++row)
      for(int col=0; col<16; ++col) {
        int led = EMU_MATRIX_TPDLedGet(row, col);
        if( led == 3 )      color(255, 210, 40);
        else if( led == 2 ) color(255, 50, 40);
        else if( led == 1 ) color(60, 230, 60);
        else                color(40, 40, 44);
        fill_circle(TPD_X + col*TPD_PITCH + TPD_PITCH/2, EXT_Y + 30 + row*TPD_PITCH + TPD_PITCH/2, 5);
      }
  }
}

// CV/gate monitor: nominal voltage of each channel (bar 0..10.67 V), note
// (V/Oct) or curve, gate LED; clock outputs below
static void draw_cv_note(char *buf, size_t size, int value)
{
  static const char note_tab[12][3] = { "c-", "c#", "d-", "d#", "e-", "f-", "f#", "g-", "g#", "a-", "a#", "b-" };
  int note = (value + 256) >> 9; // 0..128, like the firmware's SEQ_LCD_PrintNote()
  if( note > 127 )
    note = 127;
  int octave = note / 12;
  char c0 = note_tab[note % 12][0];
  if( octave >= 2 )
    c0 += 'A' - 'a';
  snprintf(buf, size, "%c%c%c", c0, note_tab[note % 12][1], octave == 0 ? '2' : octave == 1 ? '1' : '0' + (octave - 2));
}

static void draw_cv_section(void)
{
  color(55, 56, 62);
  fill_rect(MARGIN_X, CV_Y - 16, PANEL_W - 2*MARGIN_X, 2);
  color(200, 200, 200);
  draw_text("CV / Gate", MARGIN_X + 6, CV_Y + 4, 1);

  int n = EMU_CV_NumChannels();
  if( n <= 0 ) {
    color(150, 150, 150);
    draw_text("no AOUT interface configured (CV menu, or CV_AOUT_Type in MBSEQ_GC.V4)", MARGIN_X + 6, CV_GRID_Y + 20, 1);
  }

  for(int i=0; i<n && i<32; ++i) {
    int x0 = MARGIN_X + (i % 16)*CV_PITCH, y0 = CV_GRID_Y + (i / 16)*CV_CELL_H;
    char buf[16];

    color(28, 29, 34);
    fill_rect(x0 + 2, y0, CV_PITCH - 4, CV_CELL_H - 6);

    color(200, 200, 200);
    snprintf(buf, sizeof(buf), "%d", i + 1);
    draw_text(buf, x0 + 6, y0 + 4, 1);
    draw_led(x0 + CV_PITCH - 12, y0 + 8, EMU_CV_GateGet(i), 60, 255, 60);

    // bar
    int value = EMU_CV_ValueGet(i);
    float volt = (float)value / 6144.0f;
    int bar_h = CV_CELL_H - 24, bar_y = y0 + 16;
    color(12, 12, 14);
    fill_rect(x0 + 6, bar_y, 8, bar_h);
    int fill = (int)((float)value * bar_h / 65535.0f + 0.5f);
    color(255, 150, 40);
    fill_rect(x0 + 6, bar_y + bar_h - fill, 8, fill);

    // voltage, note or curve
    color(220, 220, 220);
    snprintf(buf, sizeof(buf), volt >= 9.995f ? "%.1fV" : "%.2fV", volt);
    draw_text(buf, x0 + 19, y0 + 18, 1);
    int curve = EMU_CV_CurveGet(i);
    color(150, 150, 150);
    if( curve & 1 )
      snprintf(buf, sizeof(buf), "Hz/V");
    else
      draw_cv_note(buf, sizeof(buf), value);
    draw_text(buf, x0 + 19, y0 + 30, 1);
    if( curve & 2 )
      draw_text("inv", x0 + 19, y0 + 42, 1);
  }

  // clock outputs (hidden if not connected)
  static const char *clk_label[EMU_CV_NUM_CLOCKS] = { "1", "2", "3", "4", "5", "6", "7", "8", "Run" };
  color(200, 200, 200);
  draw_text("Clock", MARGIN_X + 6, CV_CLK_Y + 4, 1);
  for(int i=0; i<EMU_CV_NUM_CLOCKS; ++i) {
    int state = EMU_CV_ClockGet(i);
    if( state < 0 )
      continue;
    int x = MARGIN_X + 60 + i*96;
    draw_led(x, CV_CLK_Y + 8, state, 255, 200, 40);
    color(200, 200, 200);
    draw_text(clk_label[i], x + 9, CV_CLK_Y + 4, 1);
    int rate = (i < 8) ? EMU_CV_ClockRateGet(i) : 0;
    if( rate > 0 ) {
      char buf[16];
      snprintf(buf, sizeof(buf), "%d ppq", rate);
      color(150, 150, 150);
      draw_text(buf, x + 24, CV_CLK_Y + 4, 1);
    }
  }
}

static void render_frame(void)
{
  color(32, 33, 38);
  SDL_RenderClear(renderer);

  for(int d=0; d<EMU_LCD_NUM; ++d)
    draw_lcd(d, MARGIN_X + d*(LCD_W + LCD_GAP), LCD_Y);

  // beat LED top right of the right LCD
  color(200, 200, 200);
  draw_text("Beat", PANEL_W - MARGIN_X - 22, LCD_Y - 16, 1);
  draw_led(PANEL_W - MARGIN_X - 30, LCD_Y - 12, led_get(seq_hwcfg_led.beat), 60, 255, 60);

  // GP section
  for(int i=0; i<16; ++i) {
    draw_encoder(&encoders[1+i]);
    // dual colour LED: 1st colour green, 2nd colour red, both = yellow
    int g, r;
    if( EMU_MATRIX_GPLedGet(i, &g, &r) < 0 ) { // not on a BLM8X8 matrix
      g = gp_led_get(seq_hwcfg_led.gp_dout_l_sr,  seq_hwcfg_led.gp_dout_r_sr,  i);
      r = gp_led_get(seq_hwcfg_led.gp_dout_l2_sr, seq_hwcfg_led.gp_dout_r2_sr, i);
    }
    if( g >= 0 || r >= 0 ) {
      int on = (g > 0) || (r > 0);
      u8 cr = (r > 0) ? 255 : (on ? 0 : 255);
      u8 cg = (g > 0) ? 230 : (on ? 0 : 230);
      draw_led(col_x(i), GP_LED_Y, on, on ? cr : 120, on ? cg : 110, on ? 40 : 40);
    }
    draw_button(&gp_buttons[i]);
  }

  // selection row: dual colour LEDs like the GP LEDs
  if( sel_row_h ) {
    for(int i=0; i<16; ++i) {
      int g, r;
      if( EMU_MATRIX_SelLedGet(i, &g, &r) == 0 ) {
        int on = g || r;
        u8 cr = r ? 255 : (on ? 0 : 255);
        u8 cg = g ? 230 : (on ? 0 : 230);
        draw_led(col_x(i), SEL_LED_Y, on, on ? cr : 120, on ? cg : 110, 40);
      }
      draw_button(&sel_buttons[i]);
    }
  }

  // separator
  color(55, 56, 62);
  fill_rect(MARGIN_X, GP_BTN_Y + BTN_H + 26 + sel_row_h, PANEL_W - 2*MARGIN_X, 2);

  for(int i=0; i<NUM_BUTTONS; ++i)
    draw_button(&buttons[i]);

  draw_encoder(&encoders[0]);
  if( ext_visible && EMU_MATRIX_BPMEncoderVisible() )
    draw_encoder(&encoders[17]);
  if( ext_visible && EMU_MATRIX_BPMDisplayActive() )
    draw_bpm_display();

  if( ext_visible )
    draw_matrix_section();

  if( cv_visible )
    draw_cv_section();

  if( help_visible )
    draw_help();
}

// everything the picture depends on; a frame is only drawn when it changes
// (saves most of the CPU time: while playing the LEDs change ~10 times per second)
typedef struct {
  u8 lcd[EMU_LCD_NUM][EMU_LCD_LINES][EMU_LCD_COLUMNS][8];
  u8 dout[MIOS32_SRIO_NUM_SR];
  u8 buttons[NUM_BUTTONS + 32];
  float enc_angle[18];
  u8 ext_visible;
  u8 blm[64];          // LED | pressed/latched
  u8 tpd[8*16];
  u8 bpm[5];
  u8 help;
  u16 cv[32];          // CV monitor: values, curves, gates, clocks
  u8 cv_curve[32];
  u32 cv_gates;
  u16 cv_clocks;
  u8 cv_clk_rate[8];
  u8 cv_num;
} panel_snapshot_t;

static panel_snapshot_t snapshot_prev;
static int redraw_request = 1;

static void snapshot_take(panel_snapshot_t *snap)
{
  memset(snap, 0, sizeof(*snap));
  // the firmware writes the LCDs under MUTEX_LCD (seq_lcd.c): no torn characters
  TASKS_LCDSemaphoreTake();
  for(int d=0; d<EMU_LCD_NUM; ++d)
    for(int y=0; y<EMU_LCD_LINES; ++y)
      for(int x=0; x<EMU_LCD_COLUMNS; ++x)
        EMU_LCD_GlyphGet(d, y, x, snap->lcd[d][y][x]);
  TASKS_LCDSemaphoreGive();
  for(int sr=0; sr<MIOS32_SRIO_NUM_SR; ++sr)
    snap->dout[sr] = __atomic_load_n(&mios32_srio_dout[0][sr], __ATOMIC_RELAXED); // written by the RT thread
  for(int i=0; i<NUM_BUTTONS; ++i)
    snap->buttons[i] = buttons[i].pressed | (buttons[i].latched << 1) | (button_available(&buttons[i]) << 2);
  for(int i=0; i<16; ++i)
    snap->buttons[NUM_BUTTONS+i] = gp_buttons[i].pressed | (gp_buttons[i].latched << 1) | (button_available(&gp_buttons[i]) << 2);
  for(int i=0; i<16 && sel_row_h; ++i)
    snap->buttons[NUM_BUTTONS+16+i] = sel_buttons[i].pressed | (sel_buttons[i].latched << 1) | (button_available(&sel_buttons[i]) << 2);
  for(int i=0; i<18; ++i)
    snap->enc_angle[i] = encoders[i].angle;
  snap->help = help_visible;
  for(int d=0; d<4; ++d)
    snap->bpm[d] = EMU_MATRIX_BPMDigitGet(d);
  snap->bpm[4] = EMU_MATRIX_BPMDisplayActive() | (EMU_MATRIX_BPMEncoderVisible() << 1);
  snap->ext_visible = ext_visible | (EMU_MATRIX_BLMActive() << 1) | (EMU_MATRIX_TPDActive() << 2);
  if( ext_visible ) {
    for(int i=0; i<64; ++i)
      snap->blm[i] = EMU_MATRIX_BLMLedGet(i/16, i%16) | (blm_cells[i].pressed << 2) | (blm_cells[i].latched << 3);
    for(int i=0; i<8*16; ++i)
      snap->tpd[i] = EMU_MATRIX_TPDLedGet(i/16, i%16);
  }
  if( cv_visible ) {
    snap->cv_num = (u8)EMU_CV_NumChannels();
    for(int i=0; i<snap->cv_num; ++i) {
      snap->cv[i] = (u16)EMU_CV_ValueGet(i);
      snap->cv_curve[i] = (u8)EMU_CV_CurveGet(i);
      if( EMU_CV_GateGet(i) )
        snap->cv_gates |= 1u << i;
    }
    for(int i=0; i<EMU_CV_NUM_CLOCKS; ++i)
      if( EMU_CV_ClockGet(i) > 0 )
        snap->cv_clocks |= 1u << i;
    for(int i=0; i<8; ++i)
      snap->cv_clk_rate[i] = (u8)EMU_CV_ClockRateGet(i);
  }
}

// no button pressed, latched or waiting for its release
static int panel_idle(void)
{
  panel_button_t *all[4] = { buttons, gp_buttons, blm_cells, sel_buttons };
  int num[4] = { NUM_BUTTONS, 16, 64, 16 };
  for(int k=0; k<4; ++k)
    for(int i=0; i<num[k]; ++i)
      if( all[k][i].pressed || all[k][i].latched || all[k][i].release_pending )
        return 0;
  return mouse_button == NULL;
}

void EMU_PANEL_Render(void)
{
  static panel_snapshot_t snap;

  if( !panel_ready )
    return;

  // the BLM/TPD section appears when the firmware enables the devices
  // (after MBSEQ_HW.V4 has been read): grow the window
  // (normally the window has the right size from the beginning: it is
  // created after MBSEQ_HW.V4 has been read, see emu_main.c)
  // the same for the selection row (if MBSEQ_HW.V4 changes it later)
  // and the extra button row
  int want_sel = sel_row_wanted();
  int want_extra = extra_row_wanted();
  if( (want_sel != sel_row_h || want_extra != extra_row) && panel_idle() ) { // layout() resets the button states
    int new_h = panel_h + (want_sel - sel_row_h) + (want_extra - extra_row) * (ROW_Y(1) - ROW_Y(0));
    int w, h;
    SDL_GetWindowSize(window, &w, &h);
    SDL_SetWindowSize(window, w, (int)((float)h * new_h / panel_h + 0.5f));
    sel_row_h = want_sel;
    extra_row = want_extra;
    layout();
    panel_h = new_h;
    SDL_RenderSetLogicalSize(renderer, PANEL_W, panel_h);
    redraw_request = 1;
  }

  int want_ext = EMU_MATRIX_BLMActive() || EMU_MATRIX_TPDActive() ||
                 EMU_MATRIX_BPMDisplayActive() || EMU_MATRIX_BPMEncoderVisible();
  if( want_ext != ext_visible ) {
    ext_reserved = want_ext || EMU_MATRIX_Forced();
    int new_h = content_h();
    if( new_h != panel_h ) {
      int w, h;
      SDL_GetWindowSize(window, &w, &h);
      SDL_SetWindowSize(window, w, (int)((float)h * new_h / panel_h + 0.5f));
      panel_h = new_h;
      SDL_RenderSetLogicalSize(renderer, PANEL_W, panel_h);
    }
    ext_visible = want_ext;
    redraw_request = 1;
  }

  // max. 30 frames per second: enough for LEDs and LCDs, and while playing
  // (TPD meters) nearly every frame changes - this halves the CPU time taken
  // from the sequencer threads
  static u32 last_frame_ms;
  u32 t = now_ms();
  if( !redraw_request && (u32)(t - last_frame_ms) < 33 )
    return;

  snapshot_take(&snap);
  if( !redraw_request && memcmp(&snap, &snapshot_prev, sizeof(snap)) == 0 )
    return;
  last_frame_ms = t;
  snapshot_prev = snap;
  redraw_request = 0;

  render_frame();
  SDL_RenderPresent(renderer);
}


/////////////////////////////////////////////////////////////////////////////
// Input
/////////////////////////////////////////////////////////////////////////////

/////////////////////////////////////////////////////////////////////////////
// Keyboard
/////////////////////////////////////////////////////////////////////////////

static panel_button_t *key_held[SDL_NUM_SCANCODES]; // button held by a key
static int fast_by_shift;                           // FAST held by the Shift key
static int shift_alone;                             // Shift pressed, no other key since

static panel_button_t *button_by_label(const char *label)
{
  for(int i=0; i<NUM_BUTTONS; ++i)
    if( strcmp(buttons[i].label, label) == 0 )
      return &buttons[i];
  for(int i=0; i<16 && sel_row_h; ++i)
    if( strcmp(sel_buttons[i].label, label) == 0 )
      return &sel_buttons[i];
  return NULL;
}

static void button_update_pin(panel_button_t *b);
static void encoder_turn(panel_encoder_t *e, int inc);

static void key_button_press(SDL_Scancode sc, panel_button_t *b, u32 t)
{
  if( !b || !button_available(b) )
    return;
  key_held[sc] = b;
  b->pressed = 1;
  b->press_ms = t;
  b->release_pending = 0;
  button_update_pin(b);
}

// still held by the mouse or another key? (e.g. Shift = FAST + click on FAST)
static int button_held(const panel_button_t *b)
{
  if( b == mouse_button )
    return 1;
  for(int sc=0; sc<SDL_NUM_SCANCODES; ++sc)
    if( key_held[sc] == b )
      return 1;
  return 0;
}

static void key_button_release(SDL_Scancode sc)
{
  panel_button_t *b = key_held[sc];
  if( b ) {
    key_held[sc] = NULL;
    if( !button_held(b) )
      b->release_pending = 1; // after MIN_PRESS_MS (see EMU_PANEL_Poll)
  }
}

static void keys_release_all(void)
{
  for(int sc=0; sc<SDL_NUM_SCANCODES; ++sc)
    key_button_release((SDL_Scancode)sc);
  fast_by_shift = 0;
  shift_alone = 0;
}

static void key_down(const SDL_KeyboardEvent *k, u32 t)
{
  SDL_Scancode sc = k->keysym.scancode;
  SDL_Keymod mod = SDL_GetModState();
  int shift = (mod & KMOD_SHIFT) != 0, ctrl = (mod & KMOD_CTRL) != 0;
  int is_shift = (sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT);

  if( !is_shift )
    shift_alone = 0; // Shift is used for a combination

  // encoders: key repeat turns further
  switch( sc ) {
  case SDL_SCANCODE_LEFT:        encoder_turn(&encoders[0], -1); return;
  case SDL_SCANCODE_RIGHT:       encoder_turn(&encoders[0], +1); return;
  default: break;
  }

  if( k->repeat )
    return;

  // help overlay
  if( sc == SDL_SCANCODE_F12 ) {
    help_visible = !help_visible;
    return;
  }
  if( help_visible && sc == SDL_SCANCODE_ESCAPE ) {
    help_visible = 0;
    return;
  }

  // Shift = FAST. The FAST button is either held (momentary) or toggles
  // with each press (MBSEQ_HW.V4: BUTTON_BEH FAST, toggle by default).
  // Momentary: held with Shift, released if Shift is used for a combination.
  // Toggle: only a Shift tap (no other key in between) presses FAST, so that
  // Shift+F1 or ? don't switch the fast mode.
  if( is_shift ) {
    shift_alone = 1;
    if( !seq_hwcfg_button_beh.fast && !fast_by_shift ) {
      fast_by_shift = 1;
      key_button_press(sc, button_by_label("Fast"), t);
    }
    return;
  }

  panel_button_t *b = NULL;
  static const SDL_Scancode gp_keys[16] = {
    SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
    SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8,
    SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
    SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I,
  };
  for(int i=0; i<16; ++i)
    if( sc == gp_keys[i] )
      b = &gp_buttons[i];

  if( sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F4 ) {
    char label[8];
    int n = sc - SDL_SCANCODE_F1 + 1;
    if( shift ) {
      // Shift+F1..F4 = Group: don't hold FAST at the same time
      key_button_release(SDL_SCANCODE_LSHIFT);
      key_button_release(SDL_SCANCODE_RSHIFT);
      snprintf(label, sizeof(label), "Group%d", n);
    } else {
      snprintf(label, sizeof(label), "Track%d", n);
    }
    b = button_by_label(label);
  }

  switch( sc ) {
  case SDL_SCANCODE_SPACE:
    b = button_by_label(SEQ_BPM_IsRunning() ? "Stop" : "Play");
    break;
  case SDL_SCANCODE_ESCAPE:   b = button_by_label("Exit"); break;
  case SDL_SCANCODE_RETURN:
  case SDL_SCANCODE_KP_ENTER: b = button_by_label("Select"); break;
  case SDL_SCANCODE_TAB:      b = button_by_label("Menu"); break;
  case SDL_SCANCODE_UP:       b = button_by_label("Up"); break;
  case SDL_SCANCODE_DOWN:     b = button_by_label("Down"); break;
  case SDL_SCANCODE_DELETE:   b = button_by_label("Clear"); break;
  case SDL_SCANCODE_C:        if( ctrl ) b = button_by_label("Copy"); break;
  case SDL_SCANCODE_V:        if( ctrl ) b = button_by_label("Paste"); break;
  default: break;
  }

  key_button_press(sc, b, t);
}

// characters which are on different keys depending on the layout:
// + / - (tempo; '=' counts as '+' for US keyboards) and ? (help)
static void text_input(const char *text)
{
  for(; *text; ++text) {
    switch( *text ) {
    case '+': case '=': encoder_turn(&encoders[17], +1); break;
    case '-':           encoder_turn(&encoders[17], -1); break;
    case '?':
      help_visible = !help_visible;
      // Shift was pressed for '?': don't keep FAST held
      key_button_release(SDL_SCANCODE_LSHIFT);
      key_button_release(SDL_SCANCODE_RSHIFT);
      break;
    }
  }
}

static void key_up(const SDL_KeyboardEvent *k, u32 t)
{
  SDL_Scancode sc = k->keysym.scancode;
  if( sc == SDL_SCANCODE_LSHIFT || sc == SDL_SCANCODE_RSHIFT ) {
    fast_by_shift = 0;
    key_button_release(SDL_SCANCODE_LSHIFT);
    key_button_release(SDL_SCANCODE_RSHIFT);
    if( seq_hwcfg_button_beh.fast && shift_alone ) { // toggle mode: tap
      key_button_press(sc, button_by_label("Fast"), t);
      key_button_release(sc); // released after MIN_PRESS_MS
    }
    shift_alone = 0;
    return;
  }
  key_button_release(sc);
}

static void draw_help(void)
{
  static const char *lines[] = {
    "Keyboard (keys hold the button while pressed)",
    "",
    "Space          Play / Stop",
    "1..8  Q..I     GP buttons 1..16",
    "F1..F4         Track 1..4",
    "Shift+F1..F4   Group 1..4",
    "Esc            Exit",
    "Enter          Select",
    "Tab            Menu",
    "Left / Right   Datawheel",
    "Up / Down      Up / Down",
    "+ / -          Tempo",
    "Shift          Fast (tap; held if momentary)",
    "Ctrl+C/Ctrl+V  Copy / Paste",
    "Del            Clear",
    "",
    "Mouse: click = press, right click = latch,",
    "wheel/drag on encoders = turn",
    "",
    "F12 or Esc closes this help",
  };
  const int n = sizeof(lines)/sizeof(lines[0]);
  const int scale = 2, lh = 9*scale;
  int w = 46*6*scale + 40, h = n*lh + 40;
  int x0 = (PANEL_W - w)/2, y0 = (PANEL_H - h)/2;

  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
  SDL_SetRenderDrawColor(renderer, 0, 0, 0, 120);
  SDL_Rect all = { 0, 0, PANEL_W, PANEL_H };
  SDL_RenderFillRect(renderer, &all);
  SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
  color(24, 25, 30);
  fill_rect(x0, y0, w, h);
  color(120, 120, 130);
  SDL_Rect frame = { x0, y0, w, h };
  SDL_RenderDrawRect(renderer, &frame);
  for(int i=0; i<n; ++i) {
    if( i == 0 ) color(255, 220, 120); else color(225, 225, 230);
    draw_text(lines[i], x0 + 20, y0 + 20 + i*lh, scale);
  }
}

static panel_button_t *button_at(int x, int y)
{
  SDL_Point p = { x, y };
  for(int i=0; i<16; ++i)
    if( SDL_PointInRect(&p, &gp_buttons[i].rect) )
      return &gp_buttons[i];
  for(int i=0; i<NUM_BUTTONS; ++i)
    if( (buttons[i].row != EXTRA_ROW || extra_row) && SDL_PointInRect(&p, &buttons[i].rect) )
      return &buttons[i];
  for(int i=0; i<16 && sel_row_h; ++i)
    if( SDL_PointInRect(&p, &sel_buttons[i].rect) )
      return &sel_buttons[i];
  if( ext_visible && EMU_MATRIX_BLMActive() )
    for(int i=0; i<64; ++i)
      if( SDL_PointInRect(&p, &blm_cells[i].rect) )
        return &blm_cells[i];
  return NULL;
}

static panel_encoder_t *encoder_at(int x, int y)
{
  for(int i=0; i<18; ++i) {
    panel_encoder_t *e = &encoders[i];
    if( i == 17 && !(ext_visible && EMU_MATRIX_BPMEncoderVisible()) )
      continue;
    int dx = x - e->x, dy = y - e->y;
    if( dx*dx + dy*dy <= (e->r+4)*(e->r+4) )
      return e;
  }
  return NULL;
}

static void button_update_pin(panel_button_t *b)
{
  if( !b->din )
    EMU_MATRIX_BLMButtonSet(b->blm_row, b->blm_col, b->pressed || b->latched);
  else
    EMU_INPUT_ButtonSet(*b->din, b->pressed || b->latched);
}

static void encoder_turn(panel_encoder_t *e, int inc)
{
  EMU_INPUT_EncoderAdd(e->encoder, inc);
  e->angle += inc * (float)(2*M_PI/24);
}

// with SDL_RenderSetLogicalSize mouse coordinates are already logical
s32 EMU_PANEL_Poll(void)
{
  SDL_Event ev;
  u32 t = now_ms();

  if( !panel_ready )
    return 0;

  while( SDL_PollEvent(&ev) ) {
    switch( ev.type ) {
    case SDL_QUIT:
      return -1;

    case SDL_WINDOWEVENT:
      redraw_request = 1; // exposed, resized, ...
      if( ev.window.event == SDL_WINDOWEVENT_FOCUS_LOST )
        keys_release_all(); // no key-up events will arrive: don't leave buttons pressed
      break;

    case SDL_KEYDOWN:
      key_down(&ev.key, t);
      break;

    case SDL_KEYUP:
      key_up(&ev.key, t);
      break;

    case SDL_TEXTINPUT:
      text_input(ev.text.text);
      break;

    case SDL_MOUSEBUTTONDOWN: {
      panel_button_t *b = button_at(ev.button.x, ev.button.y);
      panel_encoder_t *e;
      if( b && button_available(b) ) {
        if( ev.button.button == SDL_BUTTON_LEFT ) {
          b->pressed = 1;
          b->press_ms = t;
          b->release_pending = 0;
          mouse_button = b;
        } else if( ev.button.button == SDL_BUTTON_RIGHT ) {
          b->latched = !b->latched;
        }
        button_update_pin(b);
      } else if( ev.button.button == SDL_BUTTON_LEFT && (e = encoder_at(ev.button.x, ev.button.y)) ) {
        drag_encoder = e;
        drag_last_y = ev.button.y;
      }
    } break;

    case SDL_MOUSEBUTTONUP:
      if( ev.button.button == SDL_BUTTON_LEFT ) {
        if( mouse_button ) {
          panel_button_t *b = mouse_button;
          mouse_button = NULL;
          if( !button_held(b) ) // not held by a key
            b->release_pending = 1; // released below after MIN_PRESS_MS
        }
        drag_encoder = NULL;
      }
      break;

    case SDL_MOUSEMOTION:
      mouse_x = ev.motion.x;
      mouse_y = ev.motion.y;
      if( drag_encoder ) {
        int steps = (drag_last_y - ev.motion.y) / 6;
        if( steps ) {
          encoder_turn(drag_encoder, steps);
          drag_last_y -= steps * 6;
        }
      }
      break;

    case SDL_MOUSEWHEEL: {
      panel_encoder_t *e = encoder_at(mouse_x, mouse_y);
      int inc = ev.wheel.y;
      if( ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED )
        inc = -inc;
      if( e && inc )
        encoder_turn(e, inc);
    } break;
    }
  }

  // delayed releases
  panel_button_t *all[4] = { buttons, gp_buttons, blm_cells, sel_buttons };
  int num[4] = { NUM_BUTTONS, 16, 64, sel_row_h ? 16 : 0 };
  for(int k=0; k<4; ++k)
    for(int i=0; i<num[k]; ++i) {
      panel_button_t *b = &all[k][i];
      if( b->release_pending && (u32)(t - b->press_ms) >= MIN_PRESS_MS ) {
        b->release_pending = 0;
        b->pressed = 0;
        button_update_pin(b);
      }
    }

  return 0;
}


/////////////////////////////////////////////////////////////////////////////
// Synthetic mouse events for the panel test (emu_main.c: --panel-test)
// what: "button:<label>" (left click) or "wheel:<encoder>:<steps>"
/////////////////////////////////////////////////////////////////////////////
s32 EMU_PANEL_TestEventPush(const char *label, int is_encoder, int value, int phase)
{
  SDL_Event ev;
  int x = -1, y = -1;

  if( !panel_ready )
    return -1;

  // "KEY:<scancode>[:shift]": key down (phase 1) / up (phase 0)
  if( label && strncmp(label, "TEXT:", 5) == 0 ) {
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_TEXTINPUT;
    snprintf(ev.text.text, sizeof(ev.text.text), "%s", label + 5);
    return SDL_PushEvent(&ev) == 1 ? 0 : -1;
  }

  int sc;
  if( label && sscanf(label, "KEY:%d", &sc) == 1 ) {
    memset(&ev, 0, sizeof(ev));
    ev.type = phase ? SDL_KEYDOWN : SDL_KEYUP;
    ev.key.state = phase ? SDL_PRESSED : SDL_RELEASED;
    ev.key.keysym.scancode = (SDL_Scancode)sc;
    ev.key.keysym.sym = SDL_GetKeyFromScancode((SDL_Scancode)sc);
    return SDL_PushEvent(&ev) == 1 ? 0 : -1;
  }

  if( is_encoder ) {
    if( value < 0 || value >= 18 )
      return -1;
    // the wheel acts on the encoder below the mouse: move the mouse first
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEMOTION;
    ev.motion.x = encoders[value].x;
    ev.motion.y = encoders[value].y;
    SDL_PushEvent(&ev);
    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_MOUSEWHEEL;
    ev.wheel.y = phase;
    ev.wheel.direction = SDL_MOUSEWHEEL_NORMAL;
    return SDL_PushEvent(&ev) == 1 ? 0 : -1;
  }

  int blm_row, blm_col;
  if( sscanf(label, "BLM:%d:%d", &blm_row, &blm_col) == 2 && blm_row >= 0 && blm_row < 4 && blm_col >= 0 && blm_col < 16 ) {
    x = blm_cells[blm_row*16 + blm_col].rect.x + BLM_CELL/2;
    y = blm_cells[blm_row*16 + blm_col].rect.y + BLM_CELL/2;
  }
  panel_button_t *lb = button_by_label(label);
  if( lb ) {
    x = lb->rect.x + lb->rect.w/2;
    y = lb->rect.y + lb->rect.h/2;
  }
  if( x < 0 )
    return -1;

  memset(&ev, 0, sizeof(ev));
  ev.type = phase ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
  ev.button.button = SDL_BUTTON_LEFT;
  ev.button.state = phase ? SDL_PRESSED : SDL_RELEASED;
  ev.button.x = x;
  ev.button.y = y;
  return SDL_PushEvent(&ev) == 1 ? 0 : -1;
}


/////////////////////////////////////////////////////////////////////////////
// Init / Exit
/////////////////////////////////////////////////////////////////////////////

s32 EMU_PANEL_Init(int scale)
{
  if( scale < 1 )
    scale = 1;

  sel_row_h = sel_row_wanted();
  extra_row = extra_row_wanted();
  layout();
  ext_visible = EMU_MATRIX_BLMActive() || EMU_MATRIX_TPDActive() ||
                EMU_MATRIX_BPMDisplayActive() || EMU_MATRIX_BPMEncoderVisible();
  ext_reserved = ext_visible || EMU_MATRIX_Forced() || EMU_MATRIX_Configured();
  panel_h = content_h();

  if( SDL_Init(SDL_INIT_VIDEO) != 0 ) {
    fprintf(stderr, "ERROR: SDL_Init failed: %s\n", SDL_GetError());
    return -1;
  }

  window = SDL_CreateWindow("MIDIbox SEQ V4 Emu", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                            PANEL_W*scale, PANEL_H*scale, SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
  if( !window ) {
    fprintf(stderr, "ERROR: SDL_CreateWindow failed: %s\n", SDL_GetError());
    SDL_Quit();
    return -1;
  }

  renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
  if( !renderer )
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if( !renderer ) {
    fprintf(stderr, "ERROR: SDL_CreateRenderer failed: %s\n", SDL_GetError());
    SDL_DestroyWindow(window);
    SDL_Quit();
    return -1;
  }
  SDL_RenderSetLogicalSize(renderer, PANEL_W, PANEL_H);
  SDL_StartTextInput(); // + - ? are taken from the typed characters (any keyboard layout)

  font_tex = font_texture_create();
  for(int d=0; d<EMU_LCD_NUM; ++d)
    lcd_tex[d] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, LCD_W, LCD_H);
  if( !font_tex || !lcd_tex[0] || !lcd_tex[1] )
    fprintf(stderr, "WARNING: SDL texture creation failed: %s\n", SDL_GetError());

  // show the window only with a complete first frame: a window shown
  // before it has been drawn displays undefined content (with GPU
  // rendering often an old image, e.g. lit LEDs of a previous run)
  render_frame();
  SDL_RenderPresent(renderer);
  SDL_ShowWindow(window);
  // once mapped: fill both buffers (X11/Xwayland may show the window with
  // a buffer that hasn't been drawn after mapping)
  SDL_PumpEvents();
  for(int i=0; i<2; ++i) {
    render_frame();
    SDL_RenderPresent(renderer);
  }
  redraw_request = 1;

  panel_ready = 1;
  return 0;
}

s32 EMU_PANEL_Screenshot(const char *bmp_path)
{
  int w, h;
  SDL_Surface *surf;
  s32 status = -1;

  if( !panel_ready )
    return -1;

  // draw a frame and read it back before it is presented
  // (the back buffer content is undefined after SDL_RenderPresent())
  SDL_GetRendererOutputSize(renderer, &w, &h);
  surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
  if( !surf )
    return -1;

  render_frame();
  if( SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch) == 0 &&
      SDL_SaveBMP(surf, bmp_path) == 0 )
    status = 0;
  else
    fprintf(stderr, "ERROR: screenshot failed: %s\n", SDL_GetError());
  SDL_RenderPresent(renderer);

  SDL_FreeSurface(surf);
  return status;
}

void EMU_PANEL_Exit(void)
{
  if( !panel_ready )
    return;

  // release everything the panel holds
  for(int i=0; i<NUM_BUTTONS; ++i)
    if( buttons[i].pressed || buttons[i].latched )
      EMU_INPUT_ButtonSet(*buttons[i].din, 0);
  for(int i=0; i<16; ++i)
    if( gp_buttons[i].pressed || gp_buttons[i].latched )
      EMU_INPUT_ButtonSet(*gp_buttons[i].din, 0);
  for(int i=0; i<16; ++i)
    if( sel_buttons[i].pressed || sel_buttons[i].latched )
      EMU_INPUT_ButtonSet(*sel_buttons[i].din, 0);
  for(int i=0; i<64; ++i)
    EMU_MATRIX_BLMButtonSet(i/16, i%16, 0);

  for(int i=0; i<NUM_CIRCLES; ++i)
    if( circles[i].tex ) {
      SDL_DestroyTexture(circles[i].tex);
      circles[i].tex = NULL;
    }
  for(int d=0; d<EMU_LCD_NUM; ++d)
    if( lcd_tex[d] )
      SDL_DestroyTexture(lcd_tex[d]);
  if( font_tex )
    SDL_DestroyTexture(font_tex);
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();
  panel_ready = 0;
}
