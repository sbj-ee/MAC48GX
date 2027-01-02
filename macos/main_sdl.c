/*
 * main_sdl.c - macOS/SDL2 main for MAC48GX/x48 emulator.
 *
 * Copyright (C) 2026  MAC48GX contributors
 * Based on x48 by Eddie C. Dost (Copyright (C) 1994-2005)
 * and droid48 by Arnaud Brochard (shagr4th)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License v3.0 as published
 * by the Free Software Foundation.
 *
 * Original x48 emulator:
 *
 * Responsibilities:
 *  - Set up data file paths (~/.droid48/)
 *  - Set up SIGALRM timer (20 ms) for emulator timing
 *  - Provide blockConditionVariable() using pthread cond var
 *  - Run emulator in a background thread
 *  - SDL2 event loop: mouse input → button_pressed/released, render LCD
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/time.h>
#include <time.h>
#include <sys/stat.h>
#include <math.h>
#include <pthread.h>
#include <pwd.h>

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include "global.h"
#include "binio.h"
#include "hp48_emu.h"
#include "hp48.h"
#include "debugger.h"
#include "device.h"
#include "x48.h"
#include "rpl.h"
#include "update_check.h"
#include "bitmaps/ann_left.h"
#include "bitmaps/ann_right.h"
#include "bitmaps/ann_alpha.h"
#include "bitmaps/ann_battery.h"
#include "bitmaps/ann_busy.h"
#include "bitmaps/ann_io.h"

/* ------------------------------------------------------------------
 * Globals required by the emulator core
 * ------------------------------------------------------------------ */

char  *progname    = "MAC48GX";
char  *res_name    = "MAC48GX";
char  *res_class   = "Droid48";

int    saved_argc  = 0;
char **saved_argv  = NULL;

saturn_t saturn;
int      nb;
int      exit_state = 1;

/* Stub X11 globals */
Display *dpy    = NULL;
int      screen = 0;
disp_t   disp;
color_t *colors = NULL;

/* ------------------------------------------------------------------
 * Timing: SIGALRM drives got_alarm
 * ------------------------------------------------------------------ */

pthread_cond_t  uiConditionVariable = PTHREAD_COND_INITIALIZER;
pthread_mutex_t uiConditionMutex    = PTHREAD_MUTEX_INITIALIZER;

extern int got_alarm;   /* defined in actions.c */

static void sigalrm_handler(int sig)
{
    (void)sig;
    got_alarm = 1;
    /* Do NOT call pthread_mutex_lock here — it's not async-signal-safe.
     * blockConditionVariable uses timedwait so it wakes periodically. */
}

void blockConditionVariable(void)
{
    struct timeval  now;
    struct timespec ts;

    gettimeofday(&now, NULL);
    ts.tv_sec  = now.tv_sec;
    ts.tv_nsec = now.tv_usec * 1000 + 20000000;  /* +20 ms */
    if (ts.tv_nsec >= 1000000000) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000;
    }

    pthread_mutex_lock(&uiConditionMutex);
    pthread_cond_timedwait(&uiConditionVariable, &uiConditionMutex, &ts);
    pthread_mutex_unlock(&uiConditionMutex);
}

/* ------------------------------------------------------------------
 * File paths
 * ------------------------------------------------------------------ */

char files_path   [256];
char rom_filename [256];
char ram_filename [256];
char conf_filename[256];
char port1_filename[256];
char port2_filename[256];

static void setup_paths(void)
{
    const char *home = getenv("HOME");
    if (!home) {
        struct passwd *pw = getpwuid(getuid());
        home = pw ? pw->pw_dir : "/tmp";
    }

    /* files_path must end with '/' — emulator concatenates filenames directly */
    snprintf(files_path, 256, "%s/.droid48/", home);

    /* These are just the file base names (emulator prepends files_path) */
    strncpy(rom_filename,   "rom",   255);
    strncpy(ram_filename,   "ram",   255);
    strncpy(conf_filename,  "hp48",  255);
    strncpy(port1_filename, "port1", 255);
    strncpy(port2_filename, "port2", 255);

    /* Create directory if needed */
    {
        char dir[256];
        strncpy(dir, files_path, 255);
        dir[255] = '\0';
        size_t len = strlen(dir);
        if (len > 1 && dir[len-1] == '/') dir[len-1] = '\0';
        mkdir(dir, 0755);
    }
}

static int copy_asset(const char *src, const char *dst)
{
    FILE *in  = fopen(src, "rb");
    FILE *out;
    char buf[4096];
    size_t n;

    if (!in) return -1;
    out = fopen(dst, "wb");
    if (!out) { fclose(in); return -1; }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
        fwrite(buf, 1, n, out);
    fclose(in);
    fclose(out);
    return 0;
}

/*
 * Ensure ROM/RAM files are in ~/.droid48/.
 * We look for them next to the binary first (for development),
 * then in the app Resources dir, then fall back to the jni/ originals.
 */
static void ensure_data_files(const char *exe_dir)
{
    struct stat st;
    char full_rom[256], full_ram[256], full_conf[256];

    /* Build full paths */
    snprintf(full_rom,  256, "%s%s", files_path, rom_filename);
    snprintf(full_ram,  256, "%s%s", files_path, ram_filename);
    snprintf(full_conf, 256, "%s%s", files_path, conf_filename);

    /* ROM: copy from exe_dir, app bundle Resources, or jni dir */
    if (stat(full_rom, &st) != 0 || st.st_size < 1024) {
        char src[256];
        int found = 0;
        /* Try next to executable */
        snprintf(src, 256, "%s/rom", exe_dir);
        if (!found && stat(src, &st) == 0 && st.st_size > 1024) found = 1;
        /* Try app bundle Resources (exe_dir/../Resources/) */
        if (!found) {
            snprintf(src, 256, "%s/../Resources/rom", exe_dir);
            if (stat(src, &st) == 0 && st.st_size > 1024) found = 1;
        }
        if (found) {
            copy_asset(src, full_rom);
        } else {
            fprintf(stderr, "MAC48GX: cannot find ROM file.\n"
                    "Please copy a HP-48 ROM image to %s\n", full_rom);
        }
    }

    /* RAM: copy from exe_dir if not in data dir */
    if (stat(full_ram, &st) != 0) {
        char src[256];
        snprintf(src, 256, "%s/ram", exe_dir);
        if (stat(src, &st) == 0) {
            copy_asset(src, full_ram);
        } else {
            /* Create empty RAM */
            FILE *f = fopen(full_ram, "wb");
            if (f) {
                char zeros[131072];
                memset(zeros, 0, sizeof(zeros));
                fwrite(zeros, 1, sizeof(zeros), f);
                fclose(f);
            }
        }
    }

    /* Config: copy from exe_dir if not in data dir */
    if (stat(full_conf, &st) != 0) {
        char src[256];
        snprintf(src, 256, "%s/hp48", exe_dir);
        if (stat(src, &st) == 0)
            copy_asset(src, full_conf);
    }
}

/* ------------------------------------------------------------------
 * Emulator thread
 * ------------------------------------------------------------------ */

static void *emulator_thread(void *arg)
{
    long flags;
    (void)arg;

    flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    flags &= ~O_NDELAY;
    flags &= ~O_NONBLOCK;
    fcntl(STDIN_FILENO, F_SETFL, flags);

    init_emulator();
    init_active_stuff();

    do {
        if (!exec_flags)
            emulate();
        else
            emulate_debug();
        debug();
    } while (exit_state);

    return NULL;
}

/* ------------------------------------------------------------------
 * SDL2 display — faithful HP 48GX geometry & proportions
 *
 * The LCD buffer is two arrays of RGB565 shorts:
 *   disp_buf_header_short[14 * 262]  — unused header strip
 *   disp_buf_short       [128 * 262] — 131x64 LCD doubled to 262x128
 *
 * We blit only the 128-row active LCD at integer 3x scale (393x192)
 * beneath a 26px annunciator glass strip (total glass 393x218), and
 * align all 6 soft-menu keys dead-center beneath the 6 LCD menu tabs.
 *
 * Window: 465 x 872 logical px (~1.88:1, fits comfortably on 900px displays)
 * ------------------------------------------------------------------ */

#define LCD_W    262
#define LCD_H    128
#define LCD_PX_W 131
#define LCD_PX_H  64
#define LCD_SCALE  3

#define LCD_SW   (LCD_PX_W * LCD_SCALE)   /* 393 */
#define LCD_ACT_H (LCD_PX_H * LCD_SCALE)  /* 192 */
#define ANN_H     26                      /* annunciator strip height */
#define LCD_SH   (ANN_H + LCD_ACT_H)      /* 218 */

#define WIN_W    465                      /* (465 - 393) / 2 = 36 exact */
#define WIN_H    872

#define LCD_X    ((WIN_W - LCD_SW) / 2)   /* 36 */
#define LCD_Y    74                       /* glass top (header plate sits above) */
#define LCD_ACT_Y (LCD_Y + ANN_H)         /* 100 */

/* Keypad geometry (derived in button_rect()) */
#define KEY_UPPER_W   54
#define KEY_UPPER_H   32
#define KEY_MENU_W    54
#define KEY_MENU_H    22
#define KEY_MENU_Y   304
#define KEY_UPPER_Y0 366
#define KEY_UPPER_DY  56
#define KEY_LOWER_H   38
#define KEY_LOWER_Y0 600
#define KEY_LOWER_DY  64
#define KEY_LEFT_X    41                  /* left edge matches menu col 0 */
#define KEY_RIGHT_X  425                  /* right edge matches menu col 5 */
#define KEY_NUM_X0   115                  /* wider gap after shift column */
#define KEY_NUM_W     68

extern unsigned short disp_buf_short[];        /* defined in lcd_mac.c */
extern int            flipable;                /* defined in lcd_mac.c */
extern uint8_t        ann_boolean[6];          /* defined in lcd_mac.c */

/* Cached static UI textures (built once in build_ui_textures) */
static SDL_Texture *tex_faceplate   = NULL;
static SDL_Texture *tex_btn_up[49];
static SDL_Texture *tex_btn_dn[49];
static SDL_Texture *tex_lcd_overlay = NULL;
static SDL_Texture *tex_ann_on[6];
static SDL_Texture *tex_ann_off[6];

/* Forward decl for layout helper used by hit_test and rendering */
static void button_rect(int i, SDL_Rect *r);

extern int button_pressed(int b);
extern int button_released(int b);
#include "x48_sdl.h"

#ifdef __APPLE__
#define INSTALL_HOW "Install downloads it, checks its signature and SHA-256, " \
                    "and replaces this copy of MAC48GX."
#else
#define INSTALL_HOW "Install downloads the .deb, checks its signature and SHA-256, " \
                    "and installs it (you'll be asked for your password)."
#endif

#define PASTE_HOLD_MS 100   /* same timing as press_key() in test_cases.h */
#define PASTE_GAP_MS   60

/* Full button_t struct — must match the definition in x48_sdl.c exactly
 * so that array indexing works correctly. */
typedef struct {
    char         *name;
    short         pressed;
    short         extra;
    int           code;
    int           x, y;
    unsigned int  w, h;
    int           lc;
    char         *label;
    short         font_size;
    unsigned int  lw, lh;
    unsigned char *lb;
    char         *letter;
    char         *left;
    short         is_menu;
    char         *right;
    char         *sub;
    Pixmap        map;
    Pixmap        down;
} button_t;

extern button_t buttons[];

#define NUM_BUTTONS 49

/* ------------------------------------------------------------------
 * Audio — SDL2 audio callback generates square wave from speaker_counter
 * ------------------------------------------------------------------ */

#define AUDIO_RATE    44100
#define AUDIO_SAMPLES 1024

static SDL_AudioDeviceID audio_dev = 0;
static volatile int audio_delta = 0;   /* samples per half-cycle (0 = silent) */
static int audio_phase = 0;
static char audio_speaker_state = 0;

static void audio_callback(void *userdata, Uint8 *stream, int len)
{
    Sint16 *buf = (Sint16 *)stream;
    int samples = len / (int)sizeof(Sint16);
    int i;
    int delta = audio_delta;  /* snapshot — written by main thread */
    (void)userdata;

    if (delta <= 0) {
        memset(stream, 0, len);
        return;
    }

    for (i = 0; i < samples; i++) {
        audio_phase--;
        if (audio_phase <= 0) {
            audio_phase = delta;
            audio_speaker_state = !audio_speaker_state;
        }
        buf[i] = audio_speaker_state ? 8000 : -8000;
    }
}

/* Called from the main loop ~60 times/sec.
 * Reads device.speaker_counter and updates audio_delta. */
static void update_audio(void)
{
    static int accum_frames = 0;
    static int accum_count  = 0;

    accum_count += device.speaker_counter;
    device.speaker_counter = 0;
    accum_frames++;

    /* Accumulate over ~6 frames (~100ms at 60fps) for stable frequency */
    if (accum_frames >= 6) {
        if (accum_count > 0) {
            /* speaker_counter counts toggles in the period.
             * freq = toggles / (accum_frames * 16.67ms) / 2 (two toggles per cycle)
             * But actually each toggle is a half-cycle, so:
             * freq = toggles / (accum_frames / 60.0) / 2 */
            double dt = accum_frames / 60.0;
            double freq = accum_count / dt / 2.0;
            if (freq > 20.0 && freq < 20000.0) {
                audio_delta = (int)(AUDIO_RATE / (freq * 2.0));
            } else {
                audio_delta = 0;
            }
        } else {
            audio_delta = 0;
        }
        accum_frames = 0;
        accum_count  = 0;
    }
}

/* Exact logical screen rectangle for button i (0..48).
 * Single source of truth used by both rendering and hit_test().
 * Columns 0..5 align dead-center beneath the 6 HP 48GX LCD menu tabs
 * (each tab is 21px wide with 1px gap across the 131px LCD). */
static int upper_col_x(int col)
{
    int cx = LCD_X + (int)((col * 22 + 10.5) * LCD_SCALE + 0.5);
    return cx - KEY_UPPER_W / 2;
}

static int lower_num_col_x(int col)
{
    /* Spread 4 columns evenly from KEY_NUM_X0 to KEY_RIGHT_X */
    int span = (KEY_RIGHT_X - KEY_NUM_X0) - KEY_NUM_W;
    return KEY_NUM_X0 + (col * span + 1) / 3;
}

static void button_rect(int i, SDL_Rect *r)
{
    if (i < 6) {
        r->x = upper_col_x(i);
        r->y = KEY_MENU_Y;
        r->w = KEY_MENU_W;
        r->h = KEY_MENU_H;
    } else if (i < 24) {
        int row = (i - 6) / 6;
        int col = (i - 6) % 6;
        r->x = upper_col_x(col);
        r->y = KEY_UPPER_Y0 + row * KEY_UPPER_DY;
        r->w = KEY_UPPER_W;
        r->h = KEY_UPPER_H;
    } else if (i == 24) {
        /* Double-wide ENTER key spanning columns 0 and 1 */
        r->x = upper_col_x(0);
        r->y = KEY_UPPER_Y0 + 3 * KEY_UPPER_DY;
        r->w = (upper_col_x(1) + KEY_UPPER_W) - upper_col_x(0);
        r->h = KEY_UPPER_H;
    } else if (i < 29) {
        int col = i - 23; /* 2..5 */
        r->x = upper_col_x(col);
        r->y = KEY_UPPER_Y0 + 3 * KEY_UPPER_DY;
        r->w = KEY_UPPER_W;
        r->h = KEY_UPPER_H;
    } else {
        int idx = i - 29;
        int row = idx / 5;
        int col = idx % 5;
        r->y = KEY_LOWER_Y0 + row * KEY_LOWER_DY;
        r->h = KEY_LOWER_H;
        if (col == 0) {
            r->x = KEY_LEFT_X;
            r->w = KEY_UPPER_W;
        } else {
            r->x = lower_num_col_x(col - 1);
            r->w = KEY_NUM_W;
        }
    }
}

/* Hit test: returns button index or -1 */
static int hit_test(int mx, int my)
{
    int i;
    for (i = 0; i < NUM_BUTTONS; i++) {
        SDL_Rect r;
        button_rect(i, &r);
        if (mx >= r.x && mx < r.x + r.w && my >= r.y && my < r.y + r.h)
            return i;
    }
    /* Second pass: nearest button within snap distance (fills inter-button gaps) */
    int best = -1;
    int best_dist = 10 * 10;
    for (i = 0; i < NUM_BUTTONS; i++) {
        SDL_Rect r;
        button_rect(i, &r);
        int ex = (mx < r.x) ? r.x : (mx >= r.x + r.w) ? r.x + r.w - 1 : mx;
        int ey = (my < r.y) ? r.y : (my >= r.y + r.h) ? r.y + r.h - 1 : my;
        int dx = mx - ex, dy = my - ey;
        int dist = dx * dx + dy * dy;
        if (dist < best_dist) { best_dist = dist; best = i; }
    }
    return best;
}

/* Map SDL keysym to button index (-1 if none) */
static int keysym_to_button(SDL_Keycode sym)
{
    switch (sym) {
    /* Number row */
    case SDLK_0:          return 45; /* BUTTON_0 */
    case SDLK_1:          return 40;
    case SDLK_2:          return 41;
    case SDLK_3:          return 42;
    case SDLK_4:          return 35;
    case SDLK_5:          return 36;
    case SDLK_6:          return 37;
    case SDLK_7:          return 30;
    case SDLK_8:          return 31;
    case SDLK_9:          return 32;
    case SDLK_PERIOD:     return 46; /* PERIOD */
    case SDLK_SPACE:      return 47; /* SPC */
    /* Arithmetic */
    case SDLK_PLUS:
    case SDLK_KP_PLUS:    return 48; /* PLUS */
    case SDLK_MINUS:
    case SDLK_KP_MINUS:   return 43; /* MINUS */
    case SDLK_ASTERISK:
    case SDLK_KP_MULTIPLY:return 38; /* MUL */
    case SDLK_SLASH:
    case SDLK_KP_DIVIDE:  return 33; /* DIV */
    /* Enter / Delete */
    case SDLK_RETURN:
    case SDLK_KP_ENTER:   return 24; /* ENTER */
    case SDLK_BACKSPACE:  return 28; /* BS */
    case SDLK_DELETE:     return 27; /* DEL */
    /* Arrow keys */
    case SDLK_LEFT:       return 15; /* BUTTON_LEFT */
    case SDLK_RIGHT:      return 17; /* BUTTON_RIGHT */
    case SDLK_UP:         return 10; /* BUTTON_UP */
    case SDLK_DOWN:       return 16; /* BUTTON_DOWN */
    /* Escape → ON */
    case SDLK_ESCAPE:     return 44; /* BUTTON_ON */
    /* Function keys → menu row A-F */
    case SDLK_F1:         return 0;
    case SDLK_F2:         return 1;
    case SDLK_F3:         return 2;
    case SDLK_F4:         return 3;
    case SDLK_F5:         return 4;
    case SDLK_F6:         return 5;
    /* Trig */
    case SDLK_s:          return 18; /* SIN */
    case SDLK_c:          return 19; /* COS */
    case SDLK_t:          return 20; /* TAN */
    /* Misc */
    case SDLK_e:          return 26; /* EEX */
    case SDLK_n:          return 25; /* NEG (change sign) */
    case SDLK_a:          return 29; /* ALPHA */
    default:              return -1;
    }
}

/* ------------------------------------------------------------------
 * Fonts
 * ------------------------------------------------------------------ */
static TTF_Font *font_btn      = NULL;  /* button face label (14pt)      */
static TTF_Font *font_btn_lg   = NULL;  /* large number labels (22pt)    */
static TTF_Font *font_btn_op   = NULL;  /* arithmetic operator labels    */
static TTF_Font *font_btn_sm   = NULL;  /* small labels on ENTER/ON      */
static TTF_Font *font_btn_sup  = NULL;  /* superscript x on y^x          */
static TTF_Font *font_btn_sym  = NULL;  /* Greek alpha α fallback font   */
static TTF_Font *font_shift    = NULL;  /* math symbols in shift labels (Asana-Math) */
static TTF_Font *font_label    = NULL;  /* shift labels: sans-serif, one size for all */
static TTF_Font *font_sym_lbl  = NULL;  /* larger bold ASCII symbols above 0 . SPC ÷ × - + */
static TTF_Font *font_sym_math = NULL;  /* larger math symbols above 0 . SPC - (→ ↵ π ∠ « ») */
static TTF_Font *font_alpha    = NULL;  /* subtle A-Z faceplate legends  */
static TTF_Font *font_brand    = NULL;  /* header badge MAC/48GX         */
static TTF_Font *font_brand_sm = NULL;  /* header micro legend           */
static TTF_Font *font_title    = NULL;  /* overlay title text            */
static TTF_Font *font_ui       = NULL;  /* overlay body text             */

static const char *shift_font_path = NULL;
static int         label_font_size = 11;

/* ------------------------------------------------------------------
 * HP-48GX color palette
 * ------------------------------------------------------------------ */
static const SDL_Color clr_white   = { 232, 236, 238, 255 };
static const SDL_Color clr_lshift  = { 196, 148, 232, 255 };  /* purple — left shift (↰) */
static const SDL_Color clr_rshift  = { 112, 208, 190, 255 };  /* teal/green — right shift (↱) */
static const SDL_Color clr_alpha   = { 198, 206, 210, 255 };  /* crisp silver-white for A-Z */
static const SDL_Color clr_sub     = { 208, 214, 218, 255 };  /* CANCEL under ON */
static const SDL_Color clr_title   = { 222, 228, 232, 255 };

/* Primary button face labels — using ASCII where Unicode fails */
static const char *btn_labels[NUM_BUTTONS] = {
    "",     "",     "",     "",     "",     "",          /*  0- 5: menu (drawn as boxes) */
    "MTH",  "PRG",  "CST",  "VAR",  "",    "NXT",      /*  6-11: UP=arrow drawn manually */
    "'",    "STO",  "EVAL", "",     "",     "",         /* 12-17: arrows drawn manually */
    "SIN",  "COS",  "TAN",  "",     "",    "1/x",     /* 18-23: sqrt, y^x drawn manually */
    "ENTER","+/-",  "EEX",  "DEL",  "",                /* 24-28: BS=arrow drawn manually */
    "",     "7",    "8",    "9",    "\xc3\xb7",         /* 29-33: alpha drawn manually, ÷ */
    "",     "4",    "5",    "6",    "\xc3\x97",         /* 34-38: SHL drawn manually, × */
    "",     "1",    "2",    "3",    "-",                /* 39-43: SHR drawn manually */
    "ON",   "0",    ".",    "SPC",  "+"                 /* 44-48 */
};

/* Translate HP-48 special character codes to displayable text.
 * Returns pointer to static buffer or the original string. */
static const char *translate_hp48_label(const char *s)
{
    static char tbuf[32];
    if (!s || !s[0]) return NULL;

    unsigned char c = (unsigned char)s[0];

    /* Control character codes used on the bottom rows */
    switch (c) {
    case 0x01: return "\xe2\x86\xb5";     /* ↵ return arrow (above .) */
    case 0x02: return ",";                 /* comma (above .) */
    case 0x03: return "\xe2\x86\x92";     /* → right arrow (above 0) */
    case 0x04: return "=";                 /* equals (above 0) */
    case 0x05: return "\xcf\x80";          /* π pi (above SPC) */
    }

    /* Single-letter codes representing HP-48 special chars on operator keys */
    if (s[1] == '\0' || (s[1] == ' ' && s[2] == '\0')) {
        switch (c) {
        case 'b': return "\xe2\x88\x82";   /* ∂ partial derivative */
        case 'c': return "\xe2\x88\xab";   /* ∫ integral */
        case 'd': return "\xce\xa3";       /* Σ sigma */
        case 'n': return "x\xc2\xb2";     /* x² */
        case 'o': return "\xe2\x81\xbf\xe2\x88\x9ay"; /* ⁿ√y */
        case 'p': return "10\xe2\x81\xbf"; /* 10ⁿ */
        case 'q': return "e\xe2\x81\xbf";  /* eⁿ */
        case 'r': return "( )";
        case 's': return "#";
        case 't': return "[ ]";
        case 'u': return "_";
        case 'v': return "\xc2\xab \xc2\xbb";  /* « » */
        case 'w': return "\" \"";
        case 'x': return "{ }";
        case 'y': return ": :";
        case 'z': return "\xe2\x88\xa0";   /* ∠ angle (above SPC) */
        }
    }

    /* Already printable */
    if (c >= 0x20) return s;

    return NULL;  /* unprintable, skip */
}

/* Check if a label has displayable content after translation */
static int is_printable_label(const char *s)
{
    return translate_hp48_label(s) != NULL;
}

/* Helper: copy label trimming trailing spaces */
static const char *trim_label(const char *s, char *buf, int bufsz)
{
    int len;
    if (!s || !s[0]) return s;
    len = (int)strlen(s);
    if (len >= bufsz) len = bufsz - 1;
    memcpy(buf, s, len);
    buf[len] = '\0';
    while (len > 0 && buf[len-1] == ' ') buf[--len] = '\0';
    return buf;
}

/* ------------------------------------------------------------------
 * Text drawing helpers
 * ------------------------------------------------------------------ */

/* ------------------------------------------------------------------
 * Anti-aliased SDF surface drawing helpers (used once at startup to
 * pre-render the HP 48GX faceplate, sculpted 3D keycaps, vector glyphs,
 * LCD overlay, and rounded overlay cards).
 * ------------------------------------------------------------------ */

static inline Uint8 clamp_u8(int v)
{
    return (Uint8)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* Straight-alpha blend onto an ARGB8888 surface */
static inline void surf_blend_px(SDL_Surface *s, int x, int y,
                                 Uint8 r, Uint8 g, Uint8 b, float a)
{
    if (a <= 0.001f || x < 0 || y < 0 || x >= s->w || y >= s->h) return;
    if (a > 1.0f) a = 1.0f;
    Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
    Uint32 dst = row[x];
    float da = ((dst >> 24) & 0xFF) / 255.0f;
    float dr = ((dst >> 16) & 0xFF);
    float dg = ((dst >>  8) & 0xFF);
    float db = ((dst      ) & 0xFF);
    float oa = a + da * (1.0f - a);
    if (oa <= 0.0001f) { row[x] = 0; return; }
    float or_ = (r * a + dr * da * (1.0f - a)) / oa;
    float og  = (g * a + dg * da * (1.0f - a)) / oa;
    float ob  = (b * a + db * da * (1.0f - a)) / oa;
    row[x] = ((Uint32)(oa * 255.0f + 0.5f) << 24) |
             ((Uint32)(or_ + 0.5f) << 16) |
             ((Uint32)(og  + 0.5f) <<  8) |
             ((Uint32)(ob  + 0.5f));
}

/* Exact signed distance to rounded rectangle centered at (cx, cy) */
static inline float sdf_rrect(float px, float py, float cx, float cy,
                              float hw, float hh, float rad)
{
    float qx = fabsf(px - cx) - (hw - rad);
    float qy = fabsf(py - cy) - (hh - rad);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float inside = qx > qy ? qx : qy;
    if (inside > 0.0f) inside = 0.0f;
    return sqrtf(ox * ox + oy * oy) + inside - rad;
}

/* Fill anti-aliased rounded rect with vertical gradient */
static void surf_fill_rrect_grad(SDL_Surface *s, float x, float y, float w, float h,
                                 float rad, SDL_Color top, SDL_Color bot)
{
    if (rad > h * 0.5f) rad = h * 0.5f;
    if (rad > w * 0.5f) rad = w * 0.5f;
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    float hw = w * 0.5f, hh = h * 0.5f;
    int x0 = (int)floorf(x - 1.0f), x1 = (int)ceilf(x + w + 1.0f);
    int y0 = (int)floorf(y - 1.0f), y1 = (int)ceilf(y + h + 1.0f);
    if (x0 < 0) x0 = 0; if (x1 >= s->w) x1 = s->w - 1;
    if (y0 < 0) y0 = 0; if (y1 >= s->h) y1 = s->h - 1;
    for (int py = y0; py <= y1; py++) {
        float t = clampf(((py + 0.5f) - y) / (h > 1.0f ? h : 1.0f), 0.0f, 1.0f);
        Uint8 r = clamp_u8((int)(top.r + (bot.r - top.r) * t + 0.5f));
        Uint8 g = clamp_u8((int)(top.g + (bot.g - top.g) * t + 0.5f));
        Uint8 b = clamp_u8((int)(top.b + (bot.b - top.b) * t + 0.5f));
        float ba = (top.a + (bot.a - top.a) * t) / 255.0f;
        for (int px = x0; px <= x1; px++) {
            float d = sdf_rrect(px + 0.5f, py + 0.5f, cx, cy, hw, hh, rad);
            float cov = clampf(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f)
                surf_blend_px(s, px, py, r, g, b, cov * ba);
        }
    }
}

/* Stroke anti-aliased rounded rect border */
static void surf_stroke_rrect(SDL_Surface *s, float x, float y, float w, float h,
                              float rad, float thick, SDL_Color clr)
{
    if (rad > h * 0.5f) rad = h * 0.5f;
    if (rad > w * 0.5f) rad = w * 0.5f;
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    float hw = w * 0.5f, hh = h * 0.5f;
    float half_t = thick * 0.5f;
    int x0 = (int)floorf(x - thick - 1.0f), x1 = (int)ceilf(x + w + thick + 1.0f);
    int y0 = (int)floorf(y - thick - 1.0f), y1 = (int)ceilf(y + h + thick + 1.0f);
    if (x0 < 0) x0 = 0; if (x1 >= s->w) x1 = s->w - 1;
    if (y0 < 0) y0 = 0; if (y1 >= s->h) y1 = s->h - 1;
    float ca = clr.a / 255.0f;
    for (int py = y0; py <= y1; py++) {
        for (int px = x0; px <= x1; px++) {
            float d = fabsf(sdf_rrect(px + 0.5f, py + 0.5f, cx, cy, hw, hh, rad)) - half_t;
            float cov = clampf(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f)
                surf_blend_px(s, px, py, clr.r, clr.g, clr.b, cov * ca);
        }
    }
}

/* Anti-aliased line segment with rounded caps */
static void surf_draw_seg(SDL_Surface *s, float x0, float y0, float x1, float y1,
                          float radius, SDL_Color clr)
{
    float vx = x1 - x0, vy = y1 - y0;
    float vlen2 = vx * vx + vy * vy;
    int minx = (int)floorf((x0 < x1 ? x0 : x1) - radius - 1.5f);
    int maxx = (int)ceilf((x0 > x1 ? x0 : x1) + radius + 1.5f);
    int miny = (int)floorf((y0 < y1 ? y0 : y1) - radius - 1.5f);
    int maxy = (int)ceilf((y0 > y1 ? y0 : y1) + radius + 1.5f);
    if (minx < 0) minx = 0; if (maxx >= s->w) maxx = s->w - 1;
    if (miny < 0) miny = 0; if (maxy >= s->h) maxy = s->h - 1;
    float ca = clr.a / 255.0f;
    for (int py = miny; py <= maxy; py++) {
        for (int px = minx; px <= maxx; px++) {
            float wx = (px + 0.5f) - x0;
            float wy = (py + 0.5f) - y0;
            float t = vlen2 > 1e-6f ? clampf((wx * vx + wy * vy) / vlen2, 0.0f, 1.0f) : 0.0f;
            float dx = wx - vx * t, dy = wy - vy * t;
            float d = sqrtf(dx * dx + dy * dy) - radius;
            float cov = clampf(0.5f - d, 0.0f, 1.0f);
            if (cov > 0.0f)
                surf_blend_px(s, px, py, clr.r, clr.g, clr.b, cov * ca);
        }
    }
}

/* Anti-aliased filled triangle via signed edge distances */
static void surf_fill_tri(SDL_Surface *s,
                          float ax, float ay, float bx, float by, float cx, float cy,
                          SDL_Color clr)
{
    /* Ensure counter-clockwise orientation so inside distances are negative */
    float cross = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (cross < 0.0f) {
        float tx = bx, ty = by; bx = cx; by = cy; cx = tx; cy = ty;
    }
    float ex[3] = { bx - ax, cx - bx, ax - cx };
    float ey[3] = { by - ay, cy - by, ay - cy };
    float ox[3] = { ax, bx, cx };
    float oy[3] = { ay, by, cy };
    float elen[3];
    for (int k = 0; k < 3; k++)
        elen[k] = sqrtf(ex[k] * ex[k] + ey[k] * ey[k]);

    float minxf = ax < bx ? ax : bx; if (cx < minxf) minxf = cx;
    float maxxf = ax > bx ? ax : bx; if (cx > maxxf) maxxf = cx;
    float minyf = ay < by ? ay : by; if (cy < minyf) minyf = cy;
    float maxyf = ay > by ? ay : by; if (cy > maxyf) maxyf = cy;
    int x0 = (int)floorf(minxf - 1.5f), x1 = (int)ceilf(maxxf + 1.5f);
    int y0 = (int)floorf(minyf - 1.5f), y1 = (int)ceilf(maxyf + 1.5f);
    if (x0 < 0) x0 = 0; if (x1 >= s->w) x1 = s->w - 1;
    if (y0 < 0) y0 = 0; if (y1 >= s->h) y1 = s->h - 1;
    float ca = clr.a / 255.0f;
    for (int py = y0; py <= y1; py++) {
        for (int px = x0; px <= x1; px++) {
            float dmax = -1e9f;
            for (int k = 0; k < 3; k++) {
                float d = -((ex[k] * ((py + 0.5f) - oy[k]) - ey[k] * ((px + 0.5f) - ox[k])) / elen[k]);
                if (d > dmax) dmax = d;
            }
            float cov = clampf(0.5f - dmax, 0.0f, 1.0f);
            if (cov > 0.0f)
                surf_blend_px(s, px, py, clr.r, clr.g, clr.b, cov * ca);
        }
    }
}

/* Blit TTF text onto an ARGB8888 surface centered at (cx, cy) */
static void surf_draw_text_centered(SDL_Surface *dst, TTF_Font *font,
                                    const char *text, SDL_Color color,
                                    int cx, int cy, int max_w)
{
    SDL_Surface *s;
    if (!font || !text || !text[0]) return;
    s = TTF_RenderUTF8_Blended(font, text, color);
    if (!s) return;
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
    int tw = s->w, th = s->h;
    if (max_w > 0 && tw > max_w) {
        th = th * max_w / tw;
        tw = max_w;
        SDL_Rect dr = { cx - tw / 2, cy - th / 2, tw, th };
        SDL_BlitScaled(s, NULL, dst, &dr);
    } else {
        SDL_Rect dr = { cx - tw / 2, cy - th / 2, tw, th };
        SDL_BlitSurface(s, NULL, dst, &dr);
    }
    SDL_FreeSurface(s);
}

static void surf_draw_text_left(SDL_Surface *dst, TTF_Font *font,
                                const char *text, SDL_Color color,
                                int x, int cy)
{
    SDL_Surface *s;
    if (!font || !text || !text[0]) return;
    s = TTF_RenderUTF8_Blended(font, text, color);
    if (!s) return;
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
    SDL_Rect dr = { x, cy - s->h / 2, s->w, s->h };
    SDL_BlitSurface(s, NULL, dst, &dr);
    SDL_FreeSurface(s);
}

static void surf_draw_text_right(SDL_Surface *dst, TTF_Font *font,
                                 const char *text, SDL_Color color,
                                 int x, int cy)
{
    SDL_Surface *s;
    if (!font || !text || !text[0]) return;
    s = TTF_RenderUTF8_Blended(font, text, color);
    if (!s) return;
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_BLEND);
    SDL_Rect dr = { x - s->w, cy - s->h / 2, s->w, s->h };
    SDL_BlitSurface(s, NULL, dst, &dr);
    SDL_FreeSurface(s);
}

/* Draw a filled rounded rectangle using SDF coverage (for overlays) */
static void draw_rounded_card(SDL_Renderer *renderer, int x, int y, int w, int h,
                              int rad, SDL_Color fill, SDL_Color border)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w + 4, h + 4, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    SDL_FillRect(s, NULL, 0);
    SDL_Color f2 = {
        clamp_u8((int)fill.r - 8),
        clamp_u8((int)fill.g - 8),
        clamp_u8((int)fill.b - 8),
        fill.a
    };
    surf_fill_rrect_grad(s, 2.0f, 2.0f, (float)w, (float)h, (float)rad, fill, f2);
    surf_stroke_rrect(s, 2.0f, 2.0f, (float)w, (float)h, (float)rad, 1.5f, border);
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    if (!tex) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_Rect dst = { x - 2, y - 2, w + 4, h + 4 };
    SDL_RenderCopy(renderer, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* Draw text centered in a rectangle */
static void draw_text_centered(SDL_Renderer *renderer, TTF_Font *font,
                                const char *text, SDL_Color color,
                                int cx, int cy, int max_w)
{
    SDL_Surface *surf;
    SDL_Texture *tex;
    int tw, th;

    if (!font || !text || !text[0]) return;
    surf = TTF_RenderUTF8_Blended(font, text, color);
    if (!surf) return;
    tex = SDL_CreateTextureFromSurface(renderer, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }
    tw = surf->w;  th = surf->h;
    SDL_FreeSurface(surf);
    if (max_w > 0 && tw > max_w) { th = th * max_w / tw; tw = max_w; }
    SDL_Rect dst = { cx - tw/2, cy - th/2, tw, th };
    SDL_RenderCopy(renderer, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* Draw text left-aligned at (x, cy) */
static void draw_text_left(SDL_Renderer *renderer, TTF_Font *font,
                            const char *text, SDL_Color color,
                            int x, int cy, int max_w)
{
    SDL_Surface *surf;
    SDL_Texture *tex;
    int tw, th;

    if (!font || !text || !text[0]) return;
    surf = TTF_RenderUTF8_Blended(font, text, color);
    if (!surf) return;
    tex = SDL_CreateTextureFromSurface(renderer, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }
    tw = surf->w;  th = surf->h;
    SDL_FreeSurface(surf);
    if (max_w > 0 && tw > max_w) { th = th * max_w / tw; tw = max_w; }
    SDL_Rect dst = { x, cy - th/2, tw, th };
    SDL_RenderCopy(renderer, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* Draw text right-aligned ending at (x, cy) */
static void draw_text_right(SDL_Renderer *renderer, TTF_Font *font,
                             const char *text, SDL_Color color,
                             int x, int cy, int max_w)
{
    SDL_Surface *surf;
    SDL_Texture *tex;
    int tw, th;

    if (!font || !text || !text[0]) return;
    surf = TTF_RenderUTF8_Blended(font, text, color);
    if (!surf) return;
    tex = SDL_CreateTextureFromSurface(renderer, surf);
    if (!tex) { SDL_FreeSurface(surf); return; }
    tw = surf->w;  th = surf->h;
    SDL_FreeSurface(surf);
    if (max_w > 0 && tw > max_w) { th = th * max_w / tw; tw = max_w; }
    SDL_Rect dst = { x - tw, cy - th/2, tw, th };
    SDL_RenderCopy(renderer, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* ------------------------------------------------------------------
 * Render — full HP-48GX calculator face
 * ------------------------------------------------------------------ */
/* ------------------------------------------------------------------
 * Shift labels (the purple/teal text above the keys)
 * ------------------------------------------------------------------ */

#define LABEL_SIZE_MAX 13   /* the largest size tried for shift labels */
#define LABEL_SIZE_MIN  9
#define LABEL_GAP       5   /* between a left and a right label */
#define LABEL_SQUEEZE 110   /* a label may be narrowed slightly before stepping down */

/* Decode one UTF-8 character at *p, advancing *p. */
static Uint32 utf8_next(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    Uint32 c;
    int n;
    if (*s < 0x80)                { c = *s;        n = 1; }
    else if ((*s & 0xE0) == 0xC0) { c = *s & 0x1F; n = 2; }
    else if ((*s & 0xF0) == 0xE0) { c = *s & 0x0F; n = 3; }
    else                          { c = *s & 0x07; n = 4; }
    for (int k = 1; k < n; k++) {
        if ((s[k] & 0xC0) != 0x80) { n = k; break; }
        c = (c << 6) | (s[k] & 0x3F);
    }
    *p += n;
    return c;
}

/* Font for one character of a label: letters, digits and ASCII
 * punctuation in the sans-serif font, symbols (→ ∂ ∫ Σ π ∠ ↵ ⁿ « ») in
 * the math font, whose symbols are drawn at a readable size. */
static TTF_Font *label_char_font(Uint32 c)
{
    if (c < 0x80 || !font_shift || !TTF_GlyphIsProvided32(font_shift, c))
        return font_label ? font_label : font_shift;
    return font_shift;
}

/* Split text into runs of characters that use the same font. Calls
 * fn(run_font, run_text) for each run; returns the number of runs. */
typedef void (*label_run_fn)(TTF_Font *font, const char *run, void *ctx);
static int label_runs(const char *text, label_run_fn fn, void *ctx)
{
    char run[64];
    int n = 0, len = 0;
    TTF_Font *cur = NULL;
    const char *p = text;
    while (*p) {
        const char *start = p;
        TTF_Font *f = label_char_font(utf8_next(&p));
        int clen = (int)(p - start);
        if ((f != cur && len > 0) || len + clen >= (int)sizeof(run)) {
            run[len] = 0;
            fn(cur, run, ctx);
            n++;
            len = 0;
        }
        cur = f;
        memcpy(run + len, start, clen);
        len += clen;
    }
    if (len > 0) { run[len] = 0; fn(cur, run, ctx); n++; }
    return n;
}

struct label_metrics { int w, ascent, below; };   /* below: baseline to bottom of line */

static void measure_run(TTF_Font *font, const char *run, void *ctx)
{
    struct label_metrics *m = ctx;
    int w = 0, h = 0;
    if (!font) return;
    TTF_SizeUTF8(font, run, &w, &h);
    m->w += w;
    if (TTF_FontAscent(font) > m->ascent) m->ascent = TTF_FontAscent(font);
    /* the full line height, not just the descent: "_" sits below it */
    if (h - TTF_FontAscent(font) > m->below) m->below = h - TTF_FontAscent(font);
}

static int label_width(const char *text)
{
    struct label_metrics m = { 0, 0, 0 };
    if (text && text[0]) label_runs(text, measure_run, &m);
    return m.w;
}

struct label_paint { SDL_Surface *dst; int x, baseline; SDL_Color color; };

static void paint_run(TTF_Font *font, const char *run, void *ctx)
{
    struct label_paint *lp = ctx;
    SDL_Surface *s;
    if (!font || !(s = TTF_RenderUTF8_Blended(font, run, lp->color))) return;
    SDL_SetSurfaceBlendMode(s, SDL_BLENDMODE_NONE);
    SDL_Rect r = { lp->x, lp->baseline - TTF_FontAscent(font), s->w, s->h };
    SDL_BlitSurface(s, NULL, lp->dst, &r);
    lp->x += s->w;
    SDL_FreeSurface(s);
}

/* Draw a label with its left edge (align < 0), centre (0) or right edge
 * (> 0) at x, runs of each font sharing one baseline. A label wider than
 * max_w is narrowed, never shortened, so all labels keep the same size. */
static void draw_label(SDL_Renderer *renderer, const char *text, SDL_Color color,
                       int x, int cy, int align, int max_w)
{
    struct label_metrics m = { 0, 0, 0 };
    if (!text || !text[0] || label_runs(text, measure_run, &m) == 0 || m.w <= 0) return;
    int h = m.ascent + m.below;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, m.w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return;
    SDL_FillRect(surf, NULL, SDL_MapRGBA(surf->format, 0, 0, 0, 0));
    struct label_paint lp = { surf, 0, m.ascent, color };
    label_runs(text, paint_run, &lp);
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_FreeSurface(surf);
    if (!tex) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    int tw = m.w;
    if (max_w > 0 && tw > max_w) tw = max_w;
    SDL_Rect dst = { align < 0 ? x : align > 0 ? x - tw : x - tw / 2, cy - h / 2, tw, h };
    SDL_RenderCopy(renderer, tex, NULL, &dst);
    SDL_DestroyTexture(tex);
}

/* Draw a label onto an ARGB8888 surface with its left edge (align < 0),
 * centre (0) or right edge (> 0) at x, runs sharing one baseline. */
static void surf_draw_label(SDL_Surface *dst, const char *text, SDL_Color color,
                            int x, int cy, int align, int max_w)
{
    struct label_metrics m = { 0, 0, 0 };
    if (!text || !text[0] || label_runs(text, measure_run, &m) == 0 || m.w <= 0) return;
    int h = m.ascent + m.below;
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, m.w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return;
    SDL_FillRect(surf, NULL, 0);
    struct label_paint lp = { surf, 0, m.ascent, color };
    label_runs(text, paint_run, &lp);
    SDL_SetSurfaceBlendMode(surf, SDL_BLENDMODE_BLEND);
    int tw = m.w;
    if (max_w > 0 && tw > max_w) tw = max_w;
    SDL_Rect r = { align < 0 ? x : align > 0 ? x - tw : x - tw / 2, cy - h / 2, tw, h };
    if (tw != m.w)
        SDL_BlitScaled(surf, NULL, dst, &r);
    else
        SDL_BlitSurface(surf, NULL, dst, &r);
    SDL_FreeSurface(surf);
}

/* Room for a key's shift labels: the key plus half the gap on each side. */
static int label_region(int btn_idx, int sw)
{
    if (btn_idx == 24) return sw + 6;              /* double-wide ENTER */
    if (btn_idx >= 29 && ((btn_idx - 29) % 5) == 0)
        return sw + 14;                            /* shift column has wider right gap */
    return sw + 10;
}

/* 1 if a key's labels fit its region at the current label size. */
static int labels_fit(int btn_idx, const char *ltxt, const char *rtxt, int sw)
{
    int wl = label_width(ltxt), wr = label_width(rtxt);
    int room = label_region(btn_idx, sw) * LABEL_SQUEEZE / 100;
    if (ltxt && rtxt) return wl + LABEL_GAP + wr <= room;
    return (ltxt ? wl : wr) <= room;
}

/* Lay out a key's left- and right-shift labels on the faceplate surface. */
static void surf_draw_shift_labels(SDL_Surface *dst, int btn_idx,
                                   const char *ltxt, const char *rtxt,
                                   int sx, int sw, int cy)
{
    int region = label_region(btn_idx, sw);
    int cx = sx + sw / 2;
    int wl = label_width(ltxt), wr = label_width(rtxt);

    if (ltxt && rtxt) {
        int total = wl + LABEL_GAP + wr;
        if (total <= sw) {
            surf_draw_label(dst, ltxt, clr_lshift, sx, cy, -1, 0);
            surf_draw_label(dst, rtxt, clr_rshift, sx + sw, cy, 1, 0);
            return;
        }
        int maxl = wl, maxr = wr;
        if (total > region) {
            maxl = (region - LABEL_GAP) * wl / (wl + wr);
            maxr = region - LABEL_GAP - maxl;
            total = region;
        }
        int x0 = cx - total / 2;
        surf_draw_label(dst, ltxt, clr_lshift, x0, cy, -1, maxl);
        surf_draw_label(dst, rtxt, clr_rshift, x0 + total, cy, 1, maxr);
    } else if (ltxt) {
        surf_draw_label(dst, ltxt, clr_lshift, cx, cy, 0, region);
    } else if (rtxt) {
        surf_draw_label(dst, rtxt, clr_rshift, cx, cy, 0, region);
    }
}

/* 1 if every key's shift labels fit at the current label size. */
static int all_labels_fit(void)
{
    for (int i = 0; i <= 48; i++) {
        SDL_Rect r;
        button_rect(i, &r);
        char lbuf[32], rbuf[32];
        const char *l = is_printable_label(buttons[i].left)
            ? trim_label(translate_hp48_label(buttons[i].left), lbuf, sizeof(lbuf)) : NULL;
        const char *rtxt = is_printable_label(buttons[i].right)
            ? trim_label(translate_hp48_label(buttons[i].right), rbuf, sizeof(rbuf)) : NULL;
        if ((l || rtxt) && !labels_fit(i, l, rtxt, r.w))
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------
 * One-time texture builders: faceplate, 3D keycaps, LCD overlay,
 * and original x48 hardware annunciators.
 * ------------------------------------------------------------------ */

static SDL_Texture *build_xbm_texture(SDL_Renderer *renderer,
                                      const unsigned char *bits, int w, int h,
                                      SDL_Color color)
{
    int scale = 2; /* crisp 30x24 logical icon from 15x12 hardware bitmap */
    int bpr = (w + 7) / 8;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w * scale, h * scale,
                                                    32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillRect(s, NULL, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (bits[y * bpr + (x >> 3)] & (1 << (x & 7))) {
                for (int dy = 0; dy < scale; dy++) {
                    for (int dx = 0; dx < scale; dx++) {
                        surf_blend_px(s, x * scale + dx, y * scale + dy,
                                      color.r, color.g, color.b, color.a / 255.0f);
                    }
                }
            }
        }
    }
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static SDL_Texture *build_button_texture(SDL_Renderer *renderer, int i, int pressed)
{
    SDL_Rect r;
    button_rect(i, &r);
    int pad = 2;
    int W = r.w + pad * 2, H = r.h + pad * 2;
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillRect(s, NULL, 0);

    float fx = (float)pad, fy = (float)pad + (pressed ? 2.0f : 0.0f);
    float fw = (float)r.w, fh = (float)r.h - (pressed ? 2.0f : 0.0f);
    float rad = (i < 6) ? 4.0f : 5.0f;
    float skirt = (i < 6) ? (pressed ? 1.0f : 2.5f) : (pressed ? 1.0f : 4.0f);

    /* Authentic HP 48GX keycap palettes */
    SDL_Color top, bot, base, rim, fg;
    if (i < 6) {
        /* Soft menu keys A-F: light cool-gray / platinum */
        top  = (SDL_Color){ 194, 200, 204, 255 };
        bot  = (SDL_Color){ 152, 160, 164, 255 };
        base = (SDL_Color){  94, 102, 106, 255 };
        rim  = (SDL_Color){ 230, 234, 236,  95 };
        fg   = (SDL_Color){  30,  34,  36, 255 };
    } else if (i == 34) {
        /* Left shift: solid HP 48GX purple */
        top  = (SDL_Color){ 146,  96, 174, 255 };
        bot  = (SDL_Color){ 108,  62, 134, 255 };
        base = (SDL_Color){  62,  34,  80, 255 };
        rim  = (SDL_Color){ 220, 186, 240,  85 };
        fg   = (SDL_Color){ 246, 244, 248, 255 };
    } else if (i == 39) {
        /* Right shift: solid HP 48GX teal-green */
        top  = (SDL_Color){  66, 158, 146, 255 };
        bot  = (SDL_Color){  38, 118, 108, 255 };
        base = (SDL_Color){  20,  68,  62, 255 };
        rim  = (SDL_Color){ 168, 236, 226,  85 };
        fg   = (SDL_Color){ 242, 248, 247, 255 };
    } else if (i == 44) {
        /* ON key: deep slate-green charcoal */
        top  = (SDL_Color){  42,  56,  52, 255 };
        bot  = (SDL_Color){  26,  35,  32, 255 };
        base = (SDL_Color){  12,  16,  15, 255 };
        rim  = (SDL_Color){ 110, 150, 140,  60 };
        fg   = (SDL_Color){ 232, 238, 236, 255 };
    } else if (i >= 29) {
        /* Lower keypad: slightly richer satin charcoal */
        top  = (SDL_Color){  46,  52,  57, 255 };
        bot  = (SDL_Color){  27,  31,  35, 255 };
        base = (SDL_Color){  12,  14,  16, 255 };
        rim  = (SDL_Color){ 140, 152, 160,  58 };
        fg   = (SDL_Color){ 238, 242, 244, 255 };
    } else {
        /* Upper scientific/function keys: dark charcoal-slate */
        top  = (SDL_Color){  42,  47,  52, 255 };
        bot  = (SDL_Color){  24,  28,  32, 255 };
        base = (SDL_Color){  11,  13,  15, 255 };
        rim  = (SDL_Color){ 135, 146, 154,  52 };
        fg   = (SDL_Color){ 232, 236, 238, 255 };
    }

    if (pressed) {
        top.r = clamp_u8((int)top.r - 12); top.g = clamp_u8((int)top.g - 12); top.b = clamp_u8((int)top.b - 12);
        bot.r = clamp_u8((int)bot.r -  8); bot.g = clamp_u8((int)bot.g -  8); bot.b = clamp_u8((int)bot.b -  8);
        rim.a = (Uint8)(rim.a / 2);
    }

    /* Keycap lower skirt / bevel body */
    surf_fill_rrect_grad(s, fx, fy, fw, fh, rad, base, base);
    /* Slightly inset raised top face */
    float face_inset = 1.0f;
    float face_h = fh - skirt;
    if (face_h < 4.0f) face_h = 4.0f;
    surf_fill_rrect_grad(s, fx + face_inset, fy + 0.5f,
                         fw - face_inset * 2.0f, face_h,
                         rad > 1.0f ? rad - 1.0f : rad, top, bot);
    /* Subtle 1px top catchlight along upper face edge */
    int hx0 = (int)(fx + rad + 1.0f), hx1 = (int)(fx + fw - rad - 1.0f);
    int hy = (int)(fy + 1.0f);
    for (int px = hx0; px <= hx1; px++)
        surf_blend_px(s, px, hy, rim.r, rim.g, rim.b, rim.a / 255.0f);
    /* Hairline edge definition around keycap */
    surf_stroke_rrect(s, fx + 0.5f, fy + 0.5f, fw - 1.0f, fh - 1.0f, rad, 1.0f,
                      (SDL_Color){ 8, 10, 12, 130 });

    /* Center of the raised top face (for crisp legend placement) */
    float cx = fx + fw * 0.5f;
    float cy = fy + 0.5f + face_h * 0.5f;

    /* Button face legend / vector glyph */
    const char *lbl = btn_labels[i];
    if (i < 6) {
        /* Soft menu keys are blank sculpted caps */
    } else if (i == 10) {
        /* UP arrow ▲ */
        surf_fill_tri(s, cx, cy - 5.2f, cx - 6.0f, cy + 4.4f, cx + 6.0f, cy + 4.4f, fg);
    } else if (i == 15) {
        /* LEFT arrow ◀ */
        surf_fill_tri(s, cx - 5.4f, cy, cx + 4.4f, cy - 5.8f, cx + 4.4f, cy + 5.8f, fg);
    } else if (i == 16) {
        /* DOWN arrow ▼ */
        surf_fill_tri(s, cx, cy + 5.2f, cx - 6.0f, cy - 4.4f, cx + 6.0f, cy - 4.4f, fg);
    } else if (i == 17) {
        /* RIGHT arrow ▶ */
        surf_fill_tri(s, cx + 5.4f, cy, cx - 4.4f, cy - 5.8f, cx - 4.4f, cy + 5.8f, fg);
    } else if (i == 21) {
        /* Crisp thick radical √x (not stretched across whole key) */
        surf_draw_seg(s, cx - 10.5f, cy + 0.8f, cx - 8.2f, cy - 0.5f, 1.05f, fg);
        surf_draw_seg(s, cx - 8.2f,  cy - 0.5f, cx - 4.5f, cy + 5.8f, 1.15f, fg);
        surf_draw_seg(s, cx - 4.5f,  cy + 5.8f, cx + 1.0f, cy - 5.6f, 1.15f, fg);
        surf_draw_seg(s, cx + 1.0f,  cy - 5.6f, cx + 10.5f, cy - 5.6f, 1.05f, fg);
    } else if (i == 22) {
        /* y^x with crisp smaller superscript x */
        surf_draw_text_centered(s, font_btn, "y", fg, (int)(cx - 4.0f), (int)(cy + 1.5f), 0);
        surf_draw_text_centered(s, font_btn_sup ? font_btn_sup : font_btn_sm,
                                "x", fg, (int)(cx + 4.5f), (int)(cy - 4.0f), 0);
    } else if (i == 28) {
        /* Bold crisp backspace arrow ← */
        surf_draw_seg(s, cx - 8.0f, cy, cx + 9.0f, cy, 1.25f, fg);
        surf_draw_seg(s, cx - 8.5f, cy, cx - 2.0f, cy - 4.8f, 1.2f, fg);
        surf_draw_seg(s, cx - 8.5f, cy, cx - 2.0f, cy + 4.8f, 1.2f, fg);
    } else if (i == 29) {
        /* Greek lowercase alpha α (pick a font that actually provides U+03B1) */
        TTF_Font *fa = NULL;
        if (font_btn_sym && TTF_GlyphIsProvided32(font_btn_sym, 0x03B1))
            fa = font_btn_sym;
        else if (font_btn_op && TTF_GlyphIsProvided32(font_btn_op, 0x03B1))
            fa = font_btn_op;
        else if (font_btn_lg && TTF_GlyphIsProvided32(font_btn_lg, 0x03B1))
            fa = font_btn_lg;
        else
            fa = font_btn;
        surf_draw_text_centered(s, fa, "\xce\xb1", fg, (int)cx, (int)(cy - 1.0f), r.w - 8);
    } else if (i == 34) {
        /* HP 48GX left-shift bent arrow ↰ (pointing up-left) */
        surf_draw_seg(s, cx + 8.0f, cy + 5.0f, cx + 8.0f, cy - 1.5f, 1.8f, fg);
        surf_draw_seg(s, cx + 8.0f, cy - 1.5f, cx - 3.5f, cy - 1.5f, 1.8f, fg);
        surf_fill_tri(s, cx - 10.5f, cy - 1.5f, cx - 2.0f, cy - 7.8f, cx - 2.0f, cy + 4.8f, fg);
    } else if (i == 39) {
        /* HP 48GX right-shift bent arrow ↱ (pointing up-right) */
        surf_draw_seg(s, cx - 8.0f, cy + 5.0f, cx - 8.0f, cy - 1.5f, 1.8f, fg);
        surf_draw_seg(s, cx - 8.0f, cy - 1.5f, cx + 3.5f, cy - 1.5f, 1.8f, fg);
        surf_fill_tri(s, cx + 10.5f, cy - 1.5f, cx + 2.0f, cy - 7.8f, cx + 2.0f, cy + 4.8f, fg);
    } else if (lbl[0]) {
        TTF_Font *f = font_btn;
        if (i == 33 || i == 38 || i == 43 || i == 48)
            f = font_btn_op ? font_btn_op : font_btn_lg;
        else if (buttons[i].font_size == 1 && font_btn_lg)
            f = font_btn_lg;
        else if (i == 24 || i == 44)
            f = font_btn_sm ? font_btn_sm : font_btn;
        surf_draw_text_centered(s, f, lbl, fg, (int)cx, (int)cy, r.w - 6);
    }

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static SDL_Texture *build_lcd_overlay(SDL_Renderer *renderer)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, LCD_SW, LCD_SH, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillRect(s, NULL, 0);

    /* Very subtle dot-matrix grid inside the 131x64 active area (3x3 cells) */
    for (int y = ANN_H; y < LCD_SH; y++) {
        int gy = (y - ANN_H) % LCD_SCALE;
        for (int x = 0; x < LCD_SW; x++) {
            int gx = x % LCD_SCALE;
            if (gx == 0 || gy == 0)
                surf_blend_px(s, x, y, 20, 28, 14, 0.055f);
        }
    }

    /* Recessed glass inner shadow along top and left edges */
    for (int d = 0; d < 7; d++) {
        float a = (7 - d) * 0.055f;
        for (int x = 0; x < LCD_SW; x++)
            surf_blend_px(s, x, d, 0, 0, 0, a);
        for (int y = 0; y < LCD_SH; y++)
            surf_blend_px(s, d, y, 0, 0, 0, a * 0.78f);
    }
    /* Hairline bottom/right inner highlight */
    for (int x = 0; x < LCD_SW; x++)
        surf_blend_px(s, x, LCD_SH - 1, 255, 255, 240, 0.14f);
    for (int y = 0; y < LCD_SH; y++)
        surf_blend_px(s, LCD_SW - 1, y, 255, 255, 240, 0.10f);

    /* Faint angled reflective sheen across top-left glass */
    for (int y = 0; y < LCD_SH / 2; y++) {
        for (int x = 0; x < LCD_SW; x++) {
            float v = (x * 0.35f + y) / (float)(LCD_SH * 0.9f);
            if (v < 0.75f)
                surf_blend_px(s, x, y, 250, 255, 232, (0.75f - v) * 0.045f);
        }
    }

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static SDL_Texture *build_faceplate(SDL_Renderer *renderer)
{
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, WIN_W, WIN_H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillRect(s, NULL, 0);

    /* Outer dark edge backing */
    SDL_Color edge_bg = { 20, 24, 26, 255 };
    surf_fill_rrect_grad(s, 0.0f, 0.0f, (float)WIN_W, (float)WIN_H, 0.0f, edge_bg, edge_bg);

    /* Molded dark blue-slate/charcoal HP 48GX chassis */
    SDL_Color body_top = { 54, 61, 64, 255 };
    SDL_Color body_bot = { 36, 41, 44, 255 };
    surf_fill_rrect_grad(s, 4.0f, 4.0f, (float)(WIN_W - 8), (float)(WIN_H - 8), 16.0f,
                         body_top, body_bot);
    surf_stroke_rrect(s, 4.5f, 4.5f, (float)(WIN_W - 9), (float)(WIN_H - 9), 15.5f, 1.2f,
                      (SDL_Color){ 96, 106, 112, 95 });
    surf_stroke_rrect(s, 5.5f, 5.5f, (float)(WIN_W - 11), (float)(WIN_H - 11), 14.5f, 1.0f,
                      (SDL_Color){ 16, 19, 21, 130 });

    /* Subtle matte plastic texture grain (deterministic PRNG) */
    unsigned int seed = 0x484758u;
    for (int y = 6; y < WIN_H - 6; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)s->pixels + y * s->pitch);
        for (int x = 6; x < WIN_W - 6; x++) {
            seed = seed * 1664525u + 1013904223u;
            int n = (int)((seed >> 24) & 3) - 1; /* -1..+2 */
            Uint32 p = row[x];
            Uint8 r = clamp_u8((int)((p >> 16) & 0xFF) + n);
            Uint8 g = clamp_u8((int)((p >>  8) & 0xFF) + n);
            Uint8 b = clamp_u8((int)((p      ) & 0xFF) + n);
            row[x] = (0xFFu << 24) | ((Uint32)r << 16) | ((Uint32)g << 8) | b;
        }
    }

    /* ---- HP 48GX-style header brand plate ---- */
    {
        /* Metallic-silver rounded badge containing "MAC" */
        surf_fill_rrect_grad(s, 36.0f, 20.0f, 44.0f, 28.0f, 6.0f,
                             (SDL_Color){ 214, 222, 226, 255 },
                             (SDL_Color){ 160, 170, 176, 255 });
        surf_stroke_rrect(s, 36.5f, 20.5f, 43.0f, 27.0f, 5.5f, 1.0f,
                          (SDL_Color){ 20, 24, 26, 120 });
        surf_draw_text_centered(s, font_brand_sm ? font_brand_sm : font_btn_sm,
                                "MAC", (SDL_Color){ 28, 34, 38, 255 }, 58, 34, 0);

        /* Bold platinum "48GX" title next to badge */
        surf_draw_text_left(s, font_brand ? font_brand : font_title,
                            "48GX", (SDL_Color){ 226, 232, 236, 255 }, 88, 34);

        /* Subtle right-side hardware spec micro-legend */
        surf_draw_text_right(s, font_brand_sm ? font_brand_sm : font_alpha,
                             "RPN  \xc2\xb7  128K RAM",
                             (SDL_Color){ 152, 166, 172, 255 }, LCD_X + LCD_SW, 31);

        /* Classic dual purple + teal HP 48GX hairline accent */
        for (int x = LCD_X + LCD_SW - 104; x < LCD_X + LCD_SW - 52; x++) {
            surf_blend_px(s, x, 42, 186, 134, 224, 0.85f);
            surf_blend_px(s, x, 43, 186, 134, 224, 0.55f);
        }
        for (int x = LCD_X + LCD_SW - 50; x < LCD_X + LCD_SW; x++) {
            surf_blend_px(s, x, 42, 92, 198, 182, 0.85f);
            surf_blend_px(s, x, 43, 92, 198, 182, 0.55f);
        }
    }

    /* ---- Recessed LCD + soft-menu bezel frame ---- */
    {
        float bx = 22.0f, by = 58.0f;
        float bw = (float)(WIN_W - 44), bh = 286.0f;
        /* Outer bezel drop/bevel rim */
        surf_fill_rrect_grad(s, bx - 1.0f, by - 1.0f, bw + 2.0f, bh + 2.0f, 12.0f,
                             (SDL_Color){ 18, 22, 24, 255 },
                             (SDL_Color){ 88, 96, 102, 190 });
        /* Main matte-black recessed bezel */
        surf_fill_rrect_grad(s, bx, by, bw, bh, 11.0f,
                             (SDL_Color){ 28, 32, 35, 255 },
                             (SDL_Color){ 19, 22, 24, 255 });
        /* Recessed glass frame step */
        surf_fill_rrect_grad(s, (float)(LCD_X - 5), (float)(LCD_Y - 5),
                             (float)(LCD_SW + 10), (float)(LCD_SH + 10), 6.0f,
                             (SDL_Color){ 10, 12, 13, 255 },
                             (SDL_Color){ 16, 18, 20, 255 });
        /* Subtle bright lower glass edge */
        surf_stroke_rrect(s, (float)(LCD_X - 1), (float)(LCD_Y - 1),
                          (float)(LCD_SW + 2), (float)(LCD_SH + 2), 2.0f, 1.0f,
                          (SDL_Color){ 72, 80, 74, 140 });

        /* Soft-menu tab alignment ticks between LCD bottom & soft keys A-F */
        for (int i = 0; i < 6; i++) {
            SDL_Rect r;
            button_rect(i, &r);
            int cx = r.x + r.w / 2;
            for (int y = LCD_Y + LCD_SH + 4; y < KEY_MENU_Y - 3; y++)
                surf_blend_px(s, cx, y, 120, 130, 134, 0.35f);
        }

        /* Subtle lower menu lip shading */
        for (int x = (int)bx + 10; x < (int)(bx + bw) - 10; x++) {
            surf_blend_px(s, x, 342, 72, 80, 86, 0.45f);
            surf_blend_px(s, x, 343, 14, 16, 18, 0.85f);
        }
    }

    /* ---- Molded horizontal groove between scientific keys and numeric keypad ---- */
    {
        int gy = 574;
        for (int x = 28; x < WIN_W - 28; x++) {
            surf_blend_px(s, x, gy,     16, 20, 22, 0.85f);
            surf_blend_px(s, x, gy + 1, 76, 84, 90, 0.45f);
        }
    }

    /* ---- Recessed key wells + silkscreened faceplate legends ---- */
    for (int i = 0; i < NUM_BUTTONS; i++) {
        SDL_Rect r;
        button_rect(i, &r);

        /* Recessed key well shadow baked under every keycap */
        surf_fill_rrect_grad(s, (float)(r.x - 1), (float)(r.y),
                             (float)(r.w + 2), (float)(r.h + 3),
                             (i < 6) ? 4.5f : 5.5f,
                             (SDL_Color){ 8, 10, 12, 210 },
                             (SDL_Color){ 10, 12, 14, 120 });

        /* Left / Right shift legends above key (stationary on faceplate!) */
        char lbuf[32], rbuf[32];
        int has_left  = is_printable_label(buttons[i].left);
        int has_right = is_printable_label(buttons[i].right);
        const char *ltxt = has_left  ? trim_label(translate_hp48_label(buttons[i].left),  lbuf, sizeof(lbuf)) : NULL;
        const char *rtxt = has_right ? trim_label(translate_hp48_label(buttons[i].right), rbuf, sizeof(rbuf)) : NULL;
        if (ltxt || rtxt) {
            /* Short punctuation/math symbols above ÷ × - + 0 . SPC have plenty
             * of room and look much clearer at a larger, bolder size. */
            int is_sym_key = (i == 33 || i == 38 || i == 43 ||
                              i == 45 || i == 46 || i == 47 || i == 48);
            TTF_Font *saved_lbl = font_label, *saved_sh = font_shift;
            int ly = r.y - (is_sym_key ? 12 : 11);
            if (is_sym_key && font_sym_lbl) {
                font_label = font_sym_lbl;
                if (font_sym_math) font_shift = font_sym_math;
            }
            surf_draw_shift_labels(s, i, ltxt, rtxt, r.x, r.w, ly);
            font_label = saved_lbl;
            font_shift = saved_sh;
        }

        /* Authentic subtle A-Z alpha letters on faceplate */
        if (buttons[i].letter && buttons[i].letter[0] && font_alpha) {
            if (i < 6) {
                /* A-F sit neatly centered on the dark bezel lip below each soft key */
                surf_draw_text_centered(s, font_alpha, buttons[i].letter, clr_alpha,
                                        r.x + r.w / 2, r.y + r.h + 10, 0);
            } else {
                /* G-Z sit just to the lower-right of the keycap */
                int ax = r.x + r.w + 3;
                int ay = r.y + r.h - 4;
                if (ax + 8 >= WIN_W - 6) {
                    /* Rightmost column: tuck slightly below right edge */
                    ax = r.x + r.w - 4;
                    ay = r.y + r.h + 7;
                }
                surf_draw_text_centered(s, font_alpha, buttons[i].letter, clr_alpha,
                                        ax + 2, ay, 0);
            }
        }

        /* Sub-label below key (CANCEL under ON) */
        if (buttons[i].sub && buttons[i].sub[0]) {
            surf_draw_text_centered(s, font_alpha ? font_alpha : font_label,
                                    buttons[i].sub, clr_sub,
                                    r.x + r.w / 2, r.y + r.h + 13, r.w + 18);
        }
    }

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, s);
    SDL_FreeSurface(s);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}

static void build_ui_textures(SDL_Renderer *renderer)
{
    static const struct {
        const unsigned char *bits;
        int w, h;
    } ann_bmps[6] = {
        { ann_left_bits,    ann_left_width,    ann_left_height    },
        { ann_right_bits,   ann_right_width,   ann_right_height   },
        { ann_alpha_bits,   ann_alpha_width,   ann_alpha_height   },
        { ann_battery_bits, ann_battery_width, ann_battery_height },
        { ann_busy_bits,    ann_busy_width,    ann_busy_height    },
        { ann_io_bits,      ann_io_width,      ann_io_height      },
    };
    SDL_Color ann_on  = { 16, 24, 10, 245 };
    SDL_Color ann_off = { 16, 24, 10,  16 };

    tex_faceplate   = build_faceplate(renderer);
    tex_lcd_overlay = build_lcd_overlay(renderer);
    for (int i = 0; i < NUM_BUTTONS; i++) {
        tex_btn_up[i] = build_button_texture(renderer, i, 0);
        tex_btn_dn[i] = build_button_texture(renderer, i, 1);
    }
    for (int i = 0; i < 6; i++) {
        tex_ann_on[i]  = build_xbm_texture(renderer, ann_bmps[i].bits, ann_bmps[i].w, ann_bmps[i].h, ann_on);
        tex_ann_off[i] = build_xbm_texture(renderer, ann_bmps[i].bits, ann_bmps[i].w, ann_bmps[i].h, ann_off);
    }
}

static void destroy_ui_textures(void)
{
    if (tex_faceplate)   { SDL_DestroyTexture(tex_faceplate);   tex_faceplate   = NULL; }
    if (tex_lcd_overlay) { SDL_DestroyTexture(tex_lcd_overlay); tex_lcd_overlay = NULL; }
    for (int i = 0; i < NUM_BUTTONS; i++) {
        if (tex_btn_up[i]) { SDL_DestroyTexture(tex_btn_up[i]); tex_btn_up[i] = NULL; }
        if (tex_btn_dn[i]) { SDL_DestroyTexture(tex_btn_dn[i]); tex_btn_dn[i] = NULL; }
    }
    for (int i = 0; i < 6; i++) {
        if (tex_ann_on[i])  { SDL_DestroyTexture(tex_ann_on[i]);  tex_ann_on[i]  = NULL; }
        if (tex_ann_off[i]) { SDL_DestroyTexture(tex_ann_off[i]); tex_ann_off[i] = NULL; }
    }
}

static void render(SDL_Renderer *renderer, SDL_Texture *lcd_tex)
{
    SDL_RenderClear(renderer);

    /* 1. Cached HP 48GX faceplate (chassis, branding, bezel, wells, legends) */
    if (tex_faceplate)
        SDL_RenderCopy(renderer, tex_faceplate, NULL, NULL);

    /* 2. Annunciator glass strip background (seamless match with active LCD) */
    {
        SDL_Rect hdr = { LCD_X, LCD_Y, LCD_SW, ANN_H };
        SDL_SetRenderDrawColor(renderer, 144, 150, 112, 255);
        SDL_RenderFillRect(renderer, &hdr);
    }

    /* 3. Hardware annunciators (original x48 XBM icons, ghosted when off) */
    for (int i = 0; i < 6; i++) {
        SDL_Texture *t = ann_boolean[i] ? tex_ann_on[i] : tex_ann_off[i];
        if (!t) continue;
        int tw = 0, th = 0;
        SDL_QueryTexture(t, NULL, NULL, &tw, &th);
        int cx = LCD_X + (int)((i + 0.5) * LCD_SW / 6.0);
        int cy = LCD_Y + ANN_H / 2;
        SDL_Rect dst = { cx - tw / 2, cy - th / 2, tw, th };
        SDL_RenderCopy(renderer, t, NULL, &dst);
    }

    /* 4. Update active LCD texture only when display changed */
    if (flipable) {
        SDL_UpdateTexture(lcd_tex, NULL, disp_buf_short, LCD_W * sizeof(Uint16));
        flipable = 0;
    }

    /* 5. Blit active 131x64 LCD at integer 3x scale (393x192) */
    {
        SDL_Rect dst = { LCD_X, LCD_ACT_Y, LCD_SW, LCD_ACT_H };
        SDL_RenderCopy(renderer, lcd_tex, NULL, &dst);
    }

    /* 6. Subtle LCD dot-matrix grid, inner bezel shadow & glass sheen */
    if (tex_lcd_overlay) {
        SDL_Rect dst = { LCD_X, LCD_Y, LCD_SW, LCD_SH };
        SDL_RenderCopy(renderer, tex_lcd_overlay, NULL, &dst);
    }

    /* 7. Pre-rendered 3D sculpted keycaps (up / pressed) */
    for (int i = 0; i < NUM_BUTTONS; i++) {
        SDL_Texture *t = buttons[i].pressed ? tex_btn_dn[i] : tex_btn_up[i];
        if (!t) continue;
        SDL_Rect r;
        button_rect(i, &r);
        SDL_Rect dst = { r.x - 2, r.y - 2, r.w + 4, r.h + 4 };
        SDL_RenderCopy(renderer, t, NULL, &dst);
    }

    SDL_RenderPresent(renderer);
}

/* ------------------------------------------------------------------
 * Test mode: --test flag runs tests in a background thread while
 * the calculator GUI remains visible and responsive.
 * ------------------------------------------------------------------ */

#include "test_cases.h"

static volatile int test_finished = 0;
static int test_exit_code = 0;

static void *test_thread_func(void *arg)
{
    int delay = arg ? *(int *)arg : 0;
    /* Wait for emulator to boot */
    usleep(1500000);
    if (delay > 0) {
        printf("Starting tests in %d seconds...\n", delay);
        sleep(delay);
    }
    printf("Running tests (visible in calculator window)...\n");

    run_all_tests();

    test_exit_code = (tests_failed > 0) ? 1 : 0;
    test_finished = 1;
    return NULL;
}

/* ------------------------------------------------------------------
 * main
 * ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
    SDL_Window   *window   = NULL;
    SDL_Renderer *renderer = NULL;
    SDL_Texture  *lcd_tex  = NULL;
    pthread_t     emu_thread;
    struct sigaction sa;
    struct itimerval it;
    int pressed_btn = -1;
    int pending_release = 0;   /* release event queued but not yet sent */
    Uint32 release_after_ms = 0; /* send release no earlier than this tick */
    /* Cmd+V paste: button presses fed to the emulator one at a time, each
     * held PASTE_HOLD_MS then released, with PASTE_GAP_MS before the next.
     * Back-to-back press/release events are dropped by the HP-48. */
    static int paste_btns[1024];
    int paste_len = 0, paste_pos = 0, paste_held = 0;
    Uint32 paste_next_ms = 0;
    int test_mode = 0;
    static int test_delay = 0;
    char exe_dir[256];

    /* Check for --test and --delay flags */
    {
        int i;
        for (i = 1; i < argc; i++) {
            if (strcmp(argv[i], "--test") == 0) test_mode = 1;
            if (strcmp(argv[i], "--delay") == 0 && i+1 < argc)
                test_delay = atoi(argv[++i]);
        }
    }

    /* Determine directory of executable for finding assets */
    {
        char *last_slash;
        strncpy(exe_dir, argv[0], 256-1);
        last_slash = strrchr(exe_dir, '/');
        if (last_slash)
            *last_slash = '\0';
        else
            strcpy(exe_dir, ".");
    }

    /* File paths */
    setup_paths();
    ensure_data_files(exe_dir);

    /* SIGALRM for emulator timing */
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = sigalrm_handler;
    sa.sa_flags   = SA_RESTART;
    sigaction(SIGALRM, &sa, NULL);

    it.it_interval.tv_sec  = 0;
    it.it_interval.tv_usec = 20000;  /* 20 ms → 50 Hz */
    it.it_value.tv_sec     = 0;
    it.it_value.tv_usec    = 20000;
    setitimer(ITIMER_REAL, &it, NULL);

    /* SDL2 init */
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO) < 0) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    /* Audio init */
    {
        SDL_AudioSpec want, have;
        memset(&want, 0, sizeof(want));
        want.freq     = AUDIO_RATE;
        want.format   = AUDIO_S16SYS;
        want.channels = 1;
        want.samples  = AUDIO_SAMPLES;
        want.callback = audio_callback;
        audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (audio_dev > 0) {
            SDL_PauseAudioDevice(audio_dev, 0);  /* start playing */
        } else {
            fprintf(stderr, "SDL audio: %s (sound disabled)\n", SDL_GetError());
        }
    }

    /* Font init */
    if (TTF_Init() < 0) {
        fprintf(stderr, "TTF_Init: %s\n", TTF_GetError());
        return 1;
    }
    {
        /* Bundled ArchivoNarrow-Bold matches classic condensed HP key legends */
        char fa_bundle[300], fa_exe[300];
        char fm_bundle[300], fm_exe[300];
        snprintf(fa_bundle, sizeof(fa_bundle), "%s/../Resources/ArchivoNarrow-Bold.ttf", exe_dir);
        snprintf(fa_exe,    sizeof(fa_exe),    "%s/ArchivoNarrow-Bold.ttf", exe_dir);
        snprintf(fm_bundle, sizeof(fm_bundle), "%s/../Resources/Asana-Math.ttf", exe_dir);
        snprintf(fm_exe,    sizeof(fm_exe),    "%s/Asana-Math.ttf", exe_dir);

        const char *btn_fonts[] = {
            fa_bundle,
            fa_exe,
            "ArchivoNarrow-Bold.ttf",
            "../app/src/main/assets/ArchivoNarrow-Bold.ttf",
            "/System/Library/Fonts/Helvetica.ttc",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
            NULL
        };
        const char *fn = NULL;
        for (int k = 0; btn_fonts[k] && !fn; k++) {
            TTF_Font *t = TTF_OpenFont(btn_fonts[k], 15);
            if (t) { fn = btn_fonts[k]; TTF_CloseFont(t); }
        }

        const char *ui_fonts[] = {
            "/System/Library/Fonts/Helvetica.ttc",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
            "/usr/share/fonts/dejavu/DejaVuSans.ttf",
            NULL
        };
        const char *lf = NULL;
        for (int k = 0; ui_fonts[k] && !lf; k++) {
            TTF_Font *t = TTF_OpenFont(ui_fonts[k], 12);
            if (t) { lf = ui_fonts[k]; TTF_CloseFont(t); }
        }

        const char *math_fonts[] = {
            fm_bundle,
            fm_exe,
            "Asana-Math.ttf",
            "../app/src/main/assets/Asana-Math.ttf",
            "/System/Library/Fonts/HelveticaNeue.ttc",
            lf,
            NULL
        };
        for (int k = 0; math_fonts[k] && !shift_font_path; k++) {
            TTF_Font *t = TTF_OpenFont(math_fonts[k], 12);
            if (t) { shift_font_path = math_fonts[k]; TTF_CloseFont(t); }
        }

        if (fn) {
            font_btn      = TTF_OpenFont(fn, 15);
            font_btn_lg   = TTF_OpenFont(fn, 24);
            font_btn_op   = TTF_OpenFont(fn, 24);
            font_btn_sm   = TTF_OpenFont(fn, 14);
            font_btn_sup  = TTF_OpenFont(fn, 11);
            font_brand    = TTF_OpenFont(fn, 24);
            font_brand_sm = TTF_OpenFont(fn, 11);
            font_title    = TTF_OpenFont(fn, 19);
            font_alpha    = TTF_OpenFont(fn, 9);
            if (font_brand) TTF_SetFontStyle(font_brand, TTF_STYLE_BOLD | TTF_STYLE_ITALIC);
        }
        if (lf) {
            font_ui = TTF_OpenFont(lf, 13);
            if (!font_alpha) font_alpha = TTF_OpenFont(lf, 9);
        }
        /* Dedicated Greek alpha / math symbol button font (ArchivoNarrow lacks α) */
        if (shift_font_path) {
            TTF_Font *t = TTF_OpenFont(shift_font_path, 22);
            if (t && TTF_GlyphIsProvided32(t, 0x03B1))
                font_btn_sym = t;
            else if (t)
                TTF_CloseFont(t);
        }

        /* Operator font: Liberation/Helvetica renders ÷ × - + cleanly at heavy weight */
        const char *op_fonts[] = {
            "/System/Library/Fonts/Helvetica.ttc",
            "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
            "/usr/share/fonts/liberation-sans/LiberationSans-Bold.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
            NULL
        };
        for (int k = 0; op_fonts[k]; k++) {
            TTF_Font *t = TTF_OpenFont(op_fonts[k], 24);
            if (t) {
                if (font_btn_op) TTF_CloseFont(font_btn_op);
                font_btn_op = t;
                TTF_SetFontStyle(font_btn_op, TTF_STYLE_BOLD);
                /* Larger bold font for punctuation/operator shift legends */
                font_sym_lbl = TTF_OpenFont(op_fonts[k], 15);
                if (font_sym_lbl) TTF_SetFontStyle(font_sym_lbl, TTF_STYLE_BOLD);
                break;
            }
        }
        if (shift_font_path) {
            font_sym_math = TTF_OpenFont(shift_font_path, 18);
            if (font_sym_math) TTF_SetFontStyle(font_sym_math, TTF_STYLE_BOLD);
        }

        /* Choose largest shift-label size where every key fits cleanly, and
         * keep Asana-Math symbols matched to the sans-serif label height. */
        if (lf) {
            for (int size = LABEL_SIZE_MAX; size >= LABEL_SIZE_MIN; size--) {
                if (font_label) TTF_CloseFont(font_label);
                if (font_shift) TTF_CloseFont(font_shift);
                font_label = TTF_OpenFont(lf, size);
                font_shift = shift_font_path ? TTF_OpenFont(shift_font_path, size) : NULL;
                label_font_size = size;
                if (!font_label) break;
                if (all_labels_fit()) break;
            }
        }
        if (!font_shift && shift_font_path)
            font_shift = TTF_OpenFont(shift_font_path, 11);
        if (!font_btn)
            fprintf(stderr, "Warning: could not load fonts\n");
        if (font_btn)     TTF_SetFontStyle(font_btn, TTF_STYLE_BOLD);
        if (font_btn_lg)  TTF_SetFontStyle(font_btn_lg, TTF_STYLE_BOLD);
        if (font_btn_sm)  TTF_SetFontStyle(font_btn_sm, TTF_STYLE_BOLD);
        if (font_btn_sup) TTF_SetFontStyle(font_btn_sup, TTF_STYLE_BOLD);
        if (font_title)   TTF_SetFontStyle(font_title, TTF_STYLE_BOLD);
    }

    {
        char win_title[64];
        snprintf(win_title, sizeof(win_title), "MAC48GX %s", APP_VERSION);
        window = SDL_CreateWindow(win_title,
                              SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              WIN_W, WIN_H, SDL_WINDOW_SHOWN | SDL_WINDOW_ALLOW_HIGHDPI);
    }
    if (!window) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }

    renderer = SDL_CreateRenderer(window, -1,
                                  SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
        if (!renderer) {
            fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError());
            return 1;
        }
    }

    /* Map logical coordinates to the full window (fixes HiDPI/Retina) */
    SDL_RenderSetLogicalSize(renderer, WIN_W, WIN_H);

    /* LCD texture — RGB565, 262 wide x 128 tall (active 131x64 doubled),
     * kept sharp with nearest-neighbor scaling at exact 3x integer scale. */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    lcd_tex = SDL_CreateTexture(renderer,
                                SDL_PIXELFORMAT_RGB565,
                                SDL_TEXTUREACCESS_STREAMING,
                                LCD_W, LCD_H);
    if (!lcd_tex) {
        fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError());
        return 1;
    }

    /* Pre-render static HP 48GX faceplate, keycaps, LCD overlay & annunciators */
    build_ui_textures(renderer);

    /* buttons[] array is defined in x48_sdl.c */

    if (test_mode)
    {
        char test_title[64];
        snprintf(test_title, sizeof(test_title), "MAC48GX %s — TEST MODE", APP_VERSION);
        SDL_SetWindowTitle(window, test_title);
    }

    /* Start emulator thread */
    if (pthread_create(&emu_thread, NULL, emulator_thread, NULL) != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(errno));
        return 1;
    }

    /* Launch test thread if --test mode */
    pthread_t test_thread;
    if (test_mode) {
        pthread_create(&test_thread, NULL, test_thread_func, &test_delay);
    }

    /* Cursors */
    SDL_Cursor *cursor_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    SDL_Cursor *cursor_hand  = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_HAND);
    int current_cursor_is_hand = 0;

    /* Overlay state */
    int show_keyboard_help = 0;
    int show_about = 0;

    /* Quiet update check at launch: only speaks up if a newer release exists */
    if (!test_mode && !getenv("MAC48GX_NO_UPDATE_CHECK") && update_startup_check_due((long)time(NULL)))
        update_check_start(1);

    /* --- SDL event loop --- */
    SDL_Event ev;
    int running = 1;
    int relaunch_after_exit = 0;   /* "Restart Now" after an installed update */

    /* Initial render */
    render(renderer, lcd_tex);

    while (running) {
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                running = 0;
                exit_state = 0;
                break;

            case SDL_MOUSEMOTION: {
                /* Change cursor to hand when hovering over buttons */
                float lx, ly;
                SDL_RenderWindowToLogical(renderer, ev.motion.x, ev.motion.y, &lx, &ly);
                int b = hit_test((int)lx, (int)ly);
                if (b >= 0 && !current_cursor_is_hand) {
                    SDL_SetCursor(cursor_hand);
                    current_cursor_is_hand = 1;
                } else if (b < 0 && current_cursor_is_hand) {
                    SDL_SetCursor(cursor_arrow);
                    current_cursor_is_hand = 0;
                }
                break;
            }

            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    /* Dismiss overlays on click */
                    if (show_keyboard_help || show_about) {
                        show_keyboard_help = 0;
                        show_about = 0;
                        break;
                    }
                    float lx, ly;
                    SDL_RenderWindowToLogical(renderer, ev.button.x, ev.button.y, &lx, &ly);
                    int b = hit_test((int)lx, (int)ly);
                    if (b >= 0) {
                        /* Flush any pending release from a prior click */
                        if (pending_release) {
                            sdl_push_event(pressed_btn + 100);
                            got_alarm = 1;
                            pthread_mutex_lock(&uiConditionMutex);
                            pthread_cond_signal(&uiConditionVariable);
                            pthread_mutex_unlock(&uiConditionMutex);
                            pending_release = 0;
                        }
                        pressed_btn = b;
                        sdl_push_event(b + 1);
                        got_alarm = 1;
                        pthread_mutex_lock(&uiConditionMutex);
                        pthread_cond_signal(&uiConditionVariable);
                        pthread_mutex_unlock(&uiConditionMutex);
                        /* Guarantee ≥80ms hold so HP-48 keyboard timer fires */
                        release_after_ms = SDL_GetTicks() + 80;
                    }
                }
                break;

            case SDL_MOUSEBUTTONUP:
                /* Mark that the physical click ended; actual release fires in
                 * the main loop once release_after_ms has elapsed. */
                if (ev.button.button == SDL_BUTTON_LEFT && pressed_btn >= 0)
                    pending_release = 1;
                break;

            case SDL_KEYDOWN: {
                SDL_Keymod mod = SDL_GetModState();
#ifdef __APPLE__
                int cmd = (mod & KMOD_GUI);
#else
                int cmd = (mod & (KMOD_GUI | KMOD_CTRL));
#endif

                /* Cmd+Q = quit */
                if (cmd && ev.key.keysym.sym == SDLK_q) {
                    running = 0;
                    exit_state = 0;
                    break;
                }

                /* Cmd+C = copy stack level 1 to clipboard */
                if (cmd && ev.key.keysym.sym == SDLK_c) {
                    char buf[65536];
                    if (read_stack_level(1, buf, sizeof(buf)) == 0) {
                        char *val = trim(buf);
                        SDL_SetClipboardText(val);
                    }
                    break;
                }

                /* Cmd+V = paste numbers from clipboard (sent from the main
                 * loop below, one key at a time) */
                if (cmd && ev.key.keysym.sym == SDLK_v) {
                    char *clip = SDL_GetClipboardText();
                    if (clip && clip[0] && paste_pos >= paste_len) {
                        paste_len = paste_text_to_buttons(clip, paste_btns,
                            (int)(sizeof(paste_btns) / sizeof(paste_btns[0])));
                        paste_pos = 0;
                        paste_held = 0;
                        paste_next_ms = SDL_GetTicks();
                    }
                    SDL_free(clip);
                    break;
                }

                /* Cmd+K = toggle keyboard shortcut overlay */
                if (cmd && ev.key.keysym.sym == SDLK_k) {
                    show_keyboard_help = !show_keyboard_help;
                    show_about = 0;
                    break;
                }

                /* Cmd+Shift+U = toggle the check at startup */
                if (cmd && (ev.key.keysym.mod & KMOD_SHIFT) && ev.key.keysym.sym == SDLK_u) {
                    int on = !update_check_at_startup_enabled();
                    update_set_check_at_startup(on);
                    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Check for Updates at Startup",
                        on ? "MAC48GX will check for updates when it starts (at most once a day)."
                           : "MAC48GX won't check for updates when it starts. Press Cmd+U to check.",
                        window);
                    break;
                }

                /* Cmd+U = check for updates */
                if (cmd && ev.key.keysym.sym == SDLK_u) {
                    update_check_start(0);
                    break;
                }

                /* Cmd+I = toggle about overlay */
                if (cmd && ev.key.keysym.sym == SDLK_i) {
                    show_about = !show_about;
                    show_keyboard_help = 0;
                    break;
                }

                /* Dismiss overlays on Escape */
                if (ev.key.keysym.sym == SDLK_ESCAPE && (show_keyboard_help || show_about)) {
                    show_keyboard_help = 0;
                    show_about = 0;
                    break;
                }

                /* Normal key → calculator button */
                int b = keysym_to_button(ev.key.keysym.sym);
                if (b >= 0 && !ev.key.repeat && !cmd) {
                    sdl_push_event(b + 1);
                    got_alarm = 1;
                    pthread_mutex_lock(&uiConditionMutex);
                    pthread_cond_signal(&uiConditionVariable);
                    pthread_mutex_unlock(&uiConditionMutex);
                }
                break;
            }

            case SDL_KEYUP: {
                int b = keysym_to_button(ev.key.keysym.sym);
                if (b >= 0) {
                    sdl_push_event(b + 100);
                    got_alarm = 1;
                    pthread_mutex_lock(&uiConditionMutex);
                    pthread_cond_signal(&uiConditionVariable);
                    pthread_mutex_unlock(&uiConditionMutex);
                }
                break;
            }
            }
        }

        if (!show_keyboard_help && !show_about) {
            render(renderer, lcd_tex);
        }

        /* Draw overlay if active (replaces normal render) */
        if (show_keyboard_help) {
            SDL_SetRenderDrawColor(renderer, 20, 24, 27, 255);
            SDL_RenderClear(renderer);
            draw_rounded_card(renderer, 14, 14, WIN_W - 28, WIN_H - 28, 14,
                              (SDL_Color){ 28, 34, 38, 255 },
                              (SDL_Color){ 92, 198, 182, 220 });

#ifdef __APPLE__
            const char *modk = "Cmd";
#else
            const char *modk = "Ctrl";
#endif
            SDL_Color w  = { 236, 240, 242, 255 };
            SDL_Color g  = { 112, 208, 190, 255 };
            SDL_Color gy = { 164, 174, 180, 255 };
            TTF_Font *fu = font_ui ? font_ui : font_btn_sm;
            int lx = 40, rx = WIN_W / 2 - 12;
            int y = 52;
            char kb[48];

            draw_text_centered(renderer, font_title ? font_title : font_btn_lg,
                               "Keyboard Shortcuts", g, WIN_W / 2, y, 0); y += 44;

            draw_text_left(renderer, fu, "Calculator Keys", g, lx, y, 0); y += 28;
            draw_text_left(renderer, fu, "0 - 9  .  SPC", w, lx, y, 0);
            draw_text_left(renderer, fu, "Number entry", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "+  -  *  /", w, lx, y, 0);
            draw_text_left(renderer, fu, "Arithmetic", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "Enter", w, lx, y, 0);
            draw_text_left(renderer, fu, "ENTER / DUP", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "Backspace", w, lx, y, 0);
            draw_text_left(renderer, fu, "Backspace / DROP", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "Delete", w, lx, y, 0);
            draw_text_left(renderer, fu, "DEL", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "Escape", w, lx, y, 0);
            draw_text_left(renderer, fu, "ON / CANCEL", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "Arrow keys", w, lx, y, 0);
            draw_text_left(renderer, fu, "Cursor / navigation", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "F1 - F6", w, lx, y, 0);
            draw_text_left(renderer, fu, "Menu keys A - F", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "s  c  t", w, lx, y, 0);
            draw_text_left(renderer, fu, "SIN  COS  TAN", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "a", w, lx, y, 0);
            draw_text_left(renderer, fu, "ALPHA", gy, rx, y, 0); y += 25;
            draw_text_left(renderer, fu, "e  /  n", w, lx, y, 0);
            draw_text_left(renderer, fu, "EEX  /  +/- (negate)", gy, rx, y, 0); y += 36;

            draw_text_left(renderer, fu, "App Commands", g, lx, y, 0); y += 28;
            snprintf(kb, sizeof(kb), "%s + C", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "Copy stack to clipboard", gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + V", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "Paste number", gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + K", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "This help", gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + I", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "About", gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + U", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "Check for updates", gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + Shift + U", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu,
                           update_check_at_startup_enabled() ? "Check at startup: on" : "Check at startup: off",
                           gy, rx, y, 0); y += 25;
            snprintf(kb, sizeof(kb), "%s + Q", modk);
            draw_text_left(renderer, fu, kb, w, lx, y, 0);
            draw_text_left(renderer, fu, "Quit", gy, rx, y, 0); y += 38;

            draw_text_centered(renderer, fu, "Click or press Esc to dismiss", gy, WIN_W / 2, y, 0);
            SDL_RenderPresent(renderer);
        } else if (show_about) {
            SDL_SetRenderDrawColor(renderer, 20, 24, 27, 255);
            SDL_RenderClear(renderer);
            draw_rounded_card(renderer, 42, WIN_H / 2 - 140, WIN_W - 84, 280, 14,
                              (SDL_Color){ 28, 34, 38, 255 },
                              (SDL_Color){ 92, 198, 182, 220 });

            SDL_Color w  = { 236, 240, 242, 255 };
            SDL_Color g  = { 112, 208, 190, 255 };
            SDL_Color gy = { 164, 174, 180, 255 };
            TTF_Font *fu = font_ui ? font_ui : font_btn_sm;
            int y = WIN_H / 2 - 96;
            {
                char ver[64];
                snprintf(ver, sizeof(ver), "MAC48GX %s", APP_VERSION);
                draw_text_centered(renderer, font_title ? font_title : font_btn_lg,
                                   ver, g, WIN_W / 2, y, 0);
            }
            y += 38;
#ifdef __APPLE__
            draw_text_centered(renderer, fu, "Saturn CPU Emulator for macOS", w, WIN_W / 2, y, 0); y += 30;
#else
            draw_text_centered(renderer, fu, "Saturn CPU Emulator for Linux", w, WIN_W / 2, y, 0); y += 30;
#endif
            draw_text_centered(renderer, fu, "x48 by Eddie C. Dost (1994)", gy, WIN_W / 2, y, 0); y += 24;
            draw_text_centered(renderer, fu, "droid48 by Arnaud Brochard", gy, WIN_W / 2, y, 0); y += 24;
            draw_text_centered(renderer, fu, "Desktop port: MAC48GX", gy, WIN_W / 2, y, 0); y += 30;
            draw_text_centered(renderer, fu, "Licensed under GPL-3.0", g, WIN_W / 2, y, 0); y += 34;
            draw_text_centered(renderer, fu, "Click or press Esc to dismiss", gy, WIN_W / 2, y, 0);
            SDL_RenderPresent(renderer);
        }

        /* Deferred mouse release: send release once ≥80ms have elapsed since
         * the press (matches test-harness timing; ensures HP-48 keyboard
         * timer fires at least once while the key bit is set). */
        if (pending_release && SDL_GetTicks() >= release_after_ms) {
            sdl_push_event(pressed_btn + 100);
            got_alarm = 1;
            pthread_mutex_lock(&uiConditionMutex);
            pthread_cond_signal(&uiConditionVariable);
            pthread_mutex_unlock(&uiConditionMutex);
            pressed_btn = -1;
            pending_release = 0;
        }

        /* Feed a pending paste: press, hold, release, gap, next key. */
        if (paste_pos < paste_len && SDL_GetTicks() >= paste_next_ms) {
            int b = paste_btns[paste_pos];
            if (!paste_held) {
                sdl_push_event(b + 1);
                paste_held = 1;
                paste_next_ms = SDL_GetTicks() + PASTE_HOLD_MS;
            } else {
                sdl_push_event(b + 100);
                paste_held = 0;
                paste_pos++;
                paste_next_ms = SDL_GetTicks() + PASTE_GAP_MS;
            }
            got_alarm = 1;
            pthread_mutex_lock(&uiConditionMutex);
            pthread_cond_signal(&uiConditionVariable);
            pthread_mutex_unlock(&uiConditionMutex);
        }

        /* Report finished update checks */
        {
            char utag[64], uurl[512];
            int us = update_check_poll(utag, sizeof(utag), uurl, sizeof(uurl));
            if (us == UPD_NEWER) {
                char notes[700], msg[1024];
                if (update_release_notes(notes, sizeof(notes)) == 0)
                    snprintf(msg, sizeof(msg),
                             "MAC48GX %s is available. You have %s.\n\n%s\n\n"
                             INSTALL_HOW, utag, APP_VERSION, notes);
                else
                    snprintf(msg, sizeof(msg),
                             "MAC48GX %s is available. You have %s.\n\n"
                             INSTALL_HOW, utag, APP_VERSION);
                const SDL_MessageBoxButtonData btns[] = {
                    { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Later" },
                    { 0, 3, "Skip This Version" },
                    { 0, 2, "Release Page" },
                    { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Install" },
                };
                const SDL_MessageBoxData mb = {
                    SDL_MESSAGEBOX_INFORMATION, window, "Update Available", msg,
                    SDL_arraysize(btns), btns, NULL
                };
                int choice = 0;
                if (SDL_ShowMessageBox(&mb, &choice) == 0) {
                    if (choice == 1)
                        update_install_start();   /* download, verify, replace MAC48GX.app */
                    else if (choice == 2)
                        SDL_OpenURL(uurl);
                    else if (choice == 3)
                        update_skip_version(utag);
                }
            } else if (us == UPD_CURRENT) {
                char msg[160];
                snprintf(msg, sizeof(msg), "You're on the latest version (%s).", APP_VERSION);
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
                                         "No Updates", msg, window);
            } else if (us == UPD_FAILED) {
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Update Check Failed",
                    "Couldn't reach GitHub to check for updates.\n"
                    "Check your internet connection and try again.", window);
            }
        }

        /* Report finished installs */
        {
            char imsg[1024];
            int is = update_install_poll(imsg, sizeof(imsg));
            if (is == INST_INSTALLED) {
                const SDL_MessageBoxButtonData rbtns[] = {
                    { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Later" },
                    { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Restart Now" },
                };
                const SDL_MessageBoxData rmb = {
                    SDL_MESSAGEBOX_INFORMATION, window, "Update Installed", imsg,
                    SDL_arraysize(rbtns), rbtns, NULL
                };
                int rchoice = 0;
                if (SDL_ShowMessageBox(&rmb, &rchoice) == 0 && rchoice == 1) {
                    /* Quit normally (state is saved below), then reopen. */
                    relaunch_after_exit = 1;
                    running = 0;
                    exit_state = 0;
                }
            } else if (is == INST_DONE)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Update Downloaded", imsg, window);
            else if (is == INST_FAILED)
                SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Update Not Installed", imsg, window);
        }

        update_audio();
        SDL_Delay(16); /* ~60 fps */

        /* In test mode, exit when tests complete */
        if (test_mode && test_finished) {
            running = 0;
            exit_state = 0;
        }
    }

    exit_state = 0;
    /* Signal condition so emulator thread wakes and exits */
    pthread_mutex_lock(&uiConditionMutex);
    pthread_cond_broadcast(&uiConditionVariable);
    pthread_mutex_unlock(&uiConditionMutex);

    if (test_mode)
        pthread_join(test_thread, NULL);

    pthread_join(emu_thread, NULL);

    /* Save state */
    write_files();

    SDL_FreeCursor(cursor_arrow);
    SDL_FreeCursor(cursor_hand);
    if (audio_dev > 0)
        SDL_CloseAudioDevice(audio_dev);
    destroy_ui_textures();
    SDL_DestroyTexture(lcd_tex);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    if (font_btn)      TTF_CloseFont(font_btn);
    if (font_btn_lg)   TTF_CloseFont(font_btn_lg);
    if (font_btn_op)   TTF_CloseFont(font_btn_op);
    if (font_btn_sm)   TTF_CloseFont(font_btn_sm);
    if (font_btn_sup)  TTF_CloseFont(font_btn_sup);
    if (font_btn_sym)  TTF_CloseFont(font_btn_sym);
    if (font_shift)    TTF_CloseFont(font_shift);
    if (font_label)    TTF_CloseFont(font_label);
    if (font_sym_lbl)  TTF_CloseFont(font_sym_lbl);
    if (font_sym_math) TTF_CloseFont(font_sym_math);
    if (font_alpha)    TTF_CloseFont(font_alpha);
    if (font_brand)    TTF_CloseFont(font_brand);
    if (font_brand_sm) TTF_CloseFont(font_brand_sm);
    if (font_title)    TTF_CloseFont(font_title);
    if (font_ui)       TTF_CloseFont(font_ui);
    TTF_Quit();
    SDL_Quit();

    /* After "Restart Now": the state is saved, so start the new version. */
    if (relaunch_after_exit)
        update_relaunch();

    return test_mode ? test_exit_code : 0;
}
