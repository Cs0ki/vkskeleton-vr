/* Menus in VR: see vkvr_cursor.h. */
#define _GNU_SOURCE
#include "vkvr_cursor.h"
#include "vkvr_haptics.h"
#include "../common/vkvr_proto.h"
#include "../common/vkvr_os.h"

#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* SDL2 ABI (SDL_events.h, SDL_mouse.h): only what is used here */
#define SDL_QUERY -1
#define SDL_MOUSEBUTTONDOWN 0x401
#define SDL_MOUSEBUTTONUP 0x402
#define SDL_MOUSEWHEEL 0x403
#define SDL_BUTTON_LEFT 1
#define SDL_BUTTON_RIGHT 3
struct sdl_button { /* SDL_MouseButtonEvent */
    uint32_t type, timestamp, window, which;
    uint8_t button, state, clicks, pad;
    int32_t x, y;
};
struct sdl_wheel { /* SDL_MouseWheelEvent (2.0.18: precise; 2.26: mouse) */
    uint32_t type, timestamp, window, which;
    int32_t x, y;
    uint32_t direction;
    float precise_x, precise_y;
    int32_t mouse_x, mouse_y;
};
typedef union { uint32_t type; uint8_t pad[56]; } sdl_event; /* SDL_Event */

static struct {
    int tried, ok;
    int (*show_cursor)(int);
    int (*relative_mode)(void);
    void *(*mouse_focus)(void);
    void *(*keyboard_focus)(void);
    void (*warp)(void *, int, int);
    void (*window_size)(void *, int *, int *);
    uint32_t (*window_id)(void *);
    int (*push)(sdl_event *);
} sdl;

static void *sdl_sym(void *lib, const char *name)
{
    void *f = dlsym(RTLD_DEFAULT, name);
    return f ? f : lib ? dlsym(lib, name) : NULL;
}

static int sdl_load(void)
{
    void *lib;

    if (sdl.tried)
        return sdl.ok;
    sdl.tried = 1;
    /* the engine's SDL, already loaded (maybe not in the global scope) */
    lib = dlopen("libSDL2-2.0.so.0", RTLD_LAZY | RTLD_NOLOAD);
    *(void **)&sdl.show_cursor = sdl_sym(lib, "SDL_ShowCursor");
    *(void **)&sdl.relative_mode = sdl_sym(lib, "SDL_GetRelativeMouseMode");
    *(void **)&sdl.mouse_focus = sdl_sym(lib, "SDL_GetMouseFocus");
    *(void **)&sdl.keyboard_focus = sdl_sym(lib, "SDL_GetKeyboardFocus");
    *(void **)&sdl.warp = sdl_sym(lib, "SDL_WarpMouseInWindow");
    *(void **)&sdl.window_size = sdl_sym(lib, "SDL_GetWindowSize");
    *(void **)&sdl.window_id = sdl_sym(lib, "SDL_GetWindowID");
    *(void **)&sdl.push = sdl_sym(lib, "SDL_PushEvent");
    sdl.ok = sdl.show_cursor && sdl.relative_mode && sdl.mouse_focus && sdl.keyboard_focus &&
             sdl.warp && sdl.window_size && sdl.window_id && sdl.push;
    fprintf(stderr, "vkvr: menu pointer: %s\n", sdl.ok ? "SDL found" : "no SDL, off");
    return sdl.ok;
}

void cursor_pixel(const float uv[2], int w, int h, int *x, int *y)
{
    *x = (int)lroundf(fminf(1.0f, fmaxf(0.0f, uv[0])) * (float)(w - 1));
    *y = (int)lroundf(fminf(1.0f, fmaxf(0.0f, uv[1])) * (float)(h - 1));
}

static int mode, owns;
static uint32_t held;            /* VKVR_BTN_ATTACK / ATTACK2 sent as down */
static int last_x = -1, last_y = -1;
static double wheel_next;

int cursor_owns_triggers(void) { return owns; }

static void button(void *win, int down, int which, int x, int y)
{
    sdl_event e;
    struct sdl_button b = {0};

    b.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
    b.window = sdl.window_id(win);
    b.button = (uint8_t)which;
    b.state = (uint8_t)down;
    b.clicks = 1;
    b.x = x, b.y = y;
    memset(&e, 0, sizeof(e));
    memcpy(&e, &b, sizeof(b));
    sdl.push(&e);
}

static void wheel(void *win, int dy, int x, int y)
{
    sdl_event e;
    struct sdl_wheel w = {0};

    w.type = SDL_MOUSEWHEEL;
    w.window = sdl.window_id(win);
    w.y = dy;
    w.precise_y = (float)dy;
    w.mouse_x = x, w.mouse_y = y;
    memset(&e, 0, sizeof(e));
    memcpy(&e, &w, sizeof(w));
    sdl.push(&e);
}

int cursor_frame(struct vkvr_shm *s)
{
    static const struct { uint32_t vr; int sdl; } map[] = {
        {VKVR_BTN_ATTACK, SDL_BUTTON_LEFT}, {VKVR_BTN_ATTACK2, SDL_BUTTON_RIGHT}};
    uint32_t buttons, k;
    void *win;
    int was = mode, valid, w = 0, h = 0, x, y;
    float uv[2], st;

    if (!s || !sdl_load()) {
        mode = owns = 0;
        return 0;
    }
    mode = sdl.show_cursor(SDL_QUERY) == 1 && !sdl.relative_mode();
    __atomic_store_n(&s->cursor_mode, (uint32_t)mode, __ATOMIC_RELEASE);
    buttons = s->buttons;
    if (mode && !was)
        fprintf(stderr, "vkvr: menu: pointing with the right hand\n");
    win = sdl.mouse_focus();
    if (!win)
        win = sdl.keyboard_focus();
    if (!mode || !win) {
        /* menu gone: let go of what we pressed; the triggers stay the
         * menu's until released */
        for (k = 0; k < 2; k++)
            if ((held & map[k].vr) && win)
                button(win, 0, map[k].sdl, last_x, last_y);
        held = 0;
        owns = owns && (buttons & (VKVR_BTN_ATTACK | VKVR_BTN_ATTACK2));
        last_x = last_y = -1;
        return mode;
    }
    owns = 1;
    valid = (int)__atomic_load_n(&s->cursor_valid, __ATOMIC_ACQUIRE);
    memcpy(uv, s->cursor, sizeof(uv));
    sdl.window_size(win, &w, &h);
    if (valid && w > 0 && h > 0) {
        cursor_pixel(uv, w, h, &x, &y);
        if (last_x < 0)
            fprintf(stderr, "vkvr: menu: pointer at %d,%d of %dx%d\n", x, y, w, h);
        if (x != last_x || y != last_y)
            sdl.warp(win, x, y);
        last_x = x, last_y = y;
    }
    for (k = 0; k < 2; k++) {
        int down = (buttons & map[k].vr) != 0;
        if (down && !(held & map[k].vr) && valid && last_x >= 0) {
            button(win, 1, map[k].sdl, last_x, last_y);
            fprintf(stderr, "vkvr: menu: click (button %d) at %d,%d\n", map[k].sdl, last_x, last_y);
            held |= map[k].vr;
            haptic(1, 0.25f, 0.015f);
        } else if (!down && (held & map[k].vr)) {
            button(win, 0, map[k].sdl, last_x, last_y);
            held &= ~map[k].vr;
        }
    }
    /* right stick up/down: scroll, a notch every 0.15 s */
    st = s->turn[1];
    if (fabsf(st) > 0.6f && last_x >= 0) {
        double t = vkvr_now_s();
        if (t >= wheel_next) {
            wheel(win, st > 0 ? 1 : -1, last_x, last_y);
            wheel_next = t + 0.15;
        }
    } else {
        wheel_next = 0;
    }
    return mode;
}
