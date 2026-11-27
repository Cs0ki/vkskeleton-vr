/*
 * Wrist HUD (game side): health/armour and chat, drawn like the game's HUD
 * draws them (Sven Co-op 5.26 client, ScriptedSnark/svencoop_sdk):
 *
 *  - health: "cross" + number sprites (sprites/hud.txt, 640 set), HUD blue
 *    (100,130,200), red when health <= 25 (CHudHealth::GetPainColor);
 *  - armour: "suit_empty" with "suit_full" filled to the armour percentage
 *    (clamped to 100) + number (CHudBattery);
 *  - chat: SayText lines in the console font (gfx.wad CONCHARS), names in
 *    the HUD blue, at most 6 lines, the oldest scrolling off every 5 s
 *    (hud_saytext_lines / hud_saytext_time defaults).
 *
 * Values come from the Health / Battery / SayText messages (hooked in
 * vkvr_weapons.c).  The panels are drawn here and published in the shm;
 * the bridge shows them on the left wrist.
 */
#define _GNU_SOURCE
#include "../common/vkvr_proto.h"
#include "vkvr_hud.h"
#include "vkvr_weapons.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SCALE 2                 /* 640-res sprites / 12 px font, doubled */
#define CHAT_LINES 6
#define CHAT_SCROLL_S 5.0
#define CHAT_MAX 256
#define VITALS_W 440
#define VITALS_H 96

static const uint8_t hud_blue[3] = {100, 130, 200};
static const uint8_t hud_red[3] = {250, 0, 0};
static const uint8_t chat_white[3] = {230, 230, 230};

static int health = -1, armor = -1, vitals_dirty = 1, chat_dirty = 1, label_dirty = 1;

/* status bar (what you aim at): the server's format lines and values */
#define STATUS_LINES 4
#define STATUS_VALUES 32
#define STATUS_MAX 128
#define ENG_GET_PLAYER_INFO 21           /* cl_enginefunc_t pfnGetPlayerInfo */
static char status_fmt[STATUS_LINES][STATUS_MAX], status_line[STATUS_LINES][STATUS_MAX];
static int status_val[STATUS_VALUES] = {1}, status_player;

/* players' score info, and the player the laser is on (Sven's green
 * "Player / Health / Armor / Score" text) */
#define MAX_PLAYERS 64
static struct { float score, health, armor; int known; } pinfo[MAX_PLAYERS + 1];
static int target;
static const uint8_t id_green[3] = {100, 230, 100};
static char chat[CHAT_LINES][CHAT_MAX]; /* keeps colour codes 1..4 */
static int chat_n;
static double chat_scroll_at;

/* sprites */
static int sprites_state; /* 0 not tried, 1 ok, -1 failed */
static struct vkvr_icon spr_cross, spr_suit_full, spr_suit_empty, spr_num[10];

/* console font (WAD3 qfont): 256-wide 8-bit sheet, per-glyph offset/width */
static int font_state;
static unsigned char *font_data, font_pal[256 * 3];
static int font_rowh;
static struct { int16_t off, w; } font_ci[256];

static double hud_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

void hud_set_health(int v)
{
    if (v != health)
        health = v, vitals_dirty = 1;
}

void hud_set_armor(int v)
{
    if (v != armor)
        armor = v, vitals_dirty = 1;
}

void hud_add_chat(const char *text, int len)
{
    char line[CHAT_MAX];
    int i, n = 0;

    for (i = 0; i < len && text[i] && n < CHAT_MAX - 1; i++)
        if (text[i] == '\n')
            break;
        else if ((unsigned char)text[i] >= 32 || (text[i] >= 1 && text[i] <= 4))
            line[n++] = text[i];
    line[n] = 0;
    if (!n)
        return;
    if (chat_n == CHAT_LINES) {
        memmove(chat[0], chat[1], sizeof(chat[0]) * (CHAT_LINES - 1));
        chat_n--;
    }
    if (!chat_n)
        chat_scroll_at = hud_now() + CHAT_SCROLL_S;
    memcpy(chat[chat_n++], line, (size_t)n + 1);
    chat_dirty = 1;
}

/* ------------------------------------------------------------ loading */

static void load_sprites(void)
{
    char e[16];
    int i, ok = 1;

    ok &= load_txt_sprite("hud", "cross", &spr_cross);
    ok &= load_txt_sprite("hud", "suit_full", &spr_suit_full);
    ok &= load_txt_sprite("hud", "suit_empty", &spr_suit_empty);
    for (i = 0; i < 10; i++) {
        snprintf(e, sizeof(e), "number_%d", i);
        ok &= load_txt_sprite("hud", e, &spr_num[i]);
    }
    sprites_state = ok ? 1 : -1;
    if (!ok)
        fprintf(stderr, "vkvr: HUD sprites (sprites/hud.txt) not found\n");
}

static void load_font(void)
{
    long len = 0;
    unsigned char *d = read_game_file("gfx.wad", &len);
    int n, ofs, i;

    font_state = -1;
    if (!d || len < 12 || memcmp(d, "WAD3", 4))
        goto out;
    memcpy(&n, d + 4, 4);
    memcpy(&ofs, d + 8, 4);
    for (i = 0; i < n && ofs + (i + 1) * 32 <= len; i++) {
        const unsigned char *e = d + ofs + i * 32;
        int pos, size;
        memcpy(&pos, e, 4);
        memcpy(&size, e + 8, 4);
        if (strncasecmp((const char *)e + 16, "conchars", 16) || e[12] != 0x46)
            continue;
        /* qfont: width, height, rowcount, rowheight, charinfo[256], data
         * (256 x height), short palette count, palette */
        if (pos < 0 || pos + 16 + 1024 > len)
            break;
        {
            int h, data = pos + 16 + 1024;
            memcpy(&h, d + pos + 4, 4);
            memcpy(&font_rowh, d + pos + 12, 4);
            memcpy(font_ci, d + pos + 16, sizeof(font_ci));
            if (h <= 0 || h > 1024 || font_rowh <= 0 || font_rowh > 64 ||
                data + 256 * h + 2 + 768 > len)
                break;
            font_data = malloc((size_t)256 * h);
            memcpy(font_data, d + data, (size_t)256 * h);
            memcpy(font_pal, d + data + 256 * h + 2, sizeof(font_pal));
            for (i = 0; i < 256; i++) /* glyph rows must stay in the sheet */
                if (font_ci[i].off < 0 || font_ci[i].w < 0 || font_ci[i].w > 32 ||
                    font_ci[i].off + (font_rowh - 1) * 256 + font_ci[i].w > 256 * h)
                    font_ci[i].w = 0;
            font_state = 1;
        }
        break;
    }
out:
    if (font_state != 1)
        fprintf(stderr, "vkvr: console font (gfx.wad CONCHARS) not found\n");
    free(d);
}

/* ---------------------------------------------------------- status bar */

void hud_status_text(int line, const char *text, int len)
{
    if (line < 0 || line >= STATUS_LINES)
        return;
    snprintf(status_fmt[line], STATUS_MAX, "%.*s", len, text);
    label_dirty = 1;
}

void hud_status_value(int index, int value)
{
    if (index < 1 || index >= STATUS_VALUES)
        return;
    status_val[index] = value;
    label_dirty = 1;
}

static const char *player_name(int index)
{
    void *const *eng = weapons_engine();
    struct { char *name; char rest[60]; } info; /* hud_player_info_t */
    memset(&info, 0, sizeof(info));
    if (eng && eng[ENG_GET_PLAYER_INFO] && index > 0)
        ((void (*)(int, void *))eng[ENG_GET_PLAYER_INFO])(index, &info);
    return info.name ? info.name : "******";
}

/* Fill in the format lines as CHudStatusBar::ParseStatusString does:
 * "<cond> text %p1 %i2\n..." -- a part shows when value <cond> != 0;
 * %pN = name of player N, %iN = number. Returns the player named, or 0. */
static int parse_status(void)
{
    int l, player = 0;
    for (l = 0; l < STATUS_LINES; l++) {
        const char *src = status_fmt[l];
        char *dst = status_line[l], *end = status_line[l] + STATUS_MAX - 1;
        while (*src) {
            int idx;
            while (*src == '\n')
                src++;
            idx = atoi(src);
            if (idx < 0 || idx >= STATUS_VALUES || !status_val[idx]) {
                while (*src && *src != '\n')
                    src++;
                continue;
            }
            while (*src >= '0' && *src <= '9')
                src++;
            while (*src && *src != '\n' && dst < end) {
                char t, rep[64] = "";
                const char *c;
                if (*src != '%') {
                    *dst++ = *src++;
                    continue;
                }
                t = *++src;
                if (t == '%') {
                    *dst++ = '%', src++;
                    continue;
                }
                if (t)
                    src++;
                idx = atoi(src);
                while (*src >= '0' && *src <= '9')
                    src++;
                if (idx < 0 || idx >= STATUS_VALUES)
                    continue;
                if (t == 'p') {
                    snprintf(rep, sizeof(rep), "%s", player_name(status_val[idx]));
                    player = status_val[idx];
                } else if (t == 'i') {
                    snprintf(rep, sizeof(rep), "%d", status_val[idx]);
                }
                for (c = rep; *c && dst < end; c++)
                    *dst++ = *c;
            }
        }
        *dst = 0;
        dst = status_line[l]; /* centred later: no edge spaces */
        while (*dst == ' ')
            memmove(dst, dst + 1, strlen(dst));
        for (dst += strlen(dst); dst > status_line[l] && dst[-1] == ' '; )
            *--dst = 0;
    }
    return player;
}

void hud_player_score(int player, float score, float health, float armor)
{
    if (player < 1 || player > MAX_PLAYERS)
        return;
    pinfo[player].score = score;
    pinfo[player].health = health;
    pinfo[player].armor = armor;
    pinfo[player].known = 1;
    if (player == target)
        label_dirty = 1;
}

void hud_set_target(int player)
{
    if (player < 0 || player > MAX_PLAYERS)
        player = 0;
    if (player != target)
        target = player, label_dirty = 1;
}

/* the target's lines, as Sven shows them; -128 = hidden, -1 = dead */
static void target_lines(void)
{
    int n = 0;
    memset(status_line, 0, sizeof(status_line));
    snprintf(status_line[n++], STATUS_MAX, "Player: %s", player_name(target));
    if (pinfo[target].known && pinfo[target].health > -100)
        snprintf(status_line[n++], STATUS_MAX, "Health: %d",
                 pinfo[target].health < 0 ? 0 : (int)(pinfo[target].health + 0.5f));
    if (pinfo[target].known && pinfo[target].armor > -100)
        snprintf(status_line[n++], STATUS_MAX, "Armor: %d",
                 pinfo[target].armor < 0 ? 0 : (int)(pinfo[target].armor + 0.5f));
    if (pinfo[target].known)
        snprintf(status_line[n++], STATUS_MAX, "Score: %d", (int)pinfo[target].score);
}

int hud_label_on(void)
{
    int l;
    for (l = 0; l < STATUS_LINES; l++)
        if (status_line[l][0])
            return 1;
    return 0;
}

int hud_label_player(void) { return status_player; }

/* -------------------------------------------------------------- drawing */

static void blend(struct vkvr_panel *p, int x, int y, const uint8_t *s)
{
    uint8_t *d;
    int k;
    if (x < 0 || y < 0 || x >= (int)p->w || y >= (int)p->h)
        return;
    d = p->rgba + ((size_t)y * p->w + x) * 4;
    for (k = 0; k < 4; k++) {
        int v = s[k] + d[k] * (255 - s[3]) / 255;
        d[k] = (uint8_t)(v > 255 ? 255 : v);
    }
}

static void plate(struct vkvr_panel *p)
{
    size_t i;
    for (i = 0; i < (size_t)p->w * p->h; i++) {
        uint8_t *d = p->rgba + i * 4;
        d[0] = d[1] = d[2] = 8; /* dark, a 0.55, premultiplied */
        d[3] = 140;
    }
}

/* HUD sprite (additive: a = 0) tinted with `c`, scaled; its first
 * `clip_top` rows are left out (suit_full fills from the bottom). */
static int draw_sprite(struct vkvr_panel *p, const struct vkvr_icon *ic, int x,
                       int y, const uint8_t *c, int clip_top)
{
    int sx, sy;
    for (sy = clip_top; sy < (int)ic->h; sy++)
        for (sx = 0; sx < (int)ic->w; sx++) {
            const uint8_t *s = ic->rgba + (sy * ic->w + sx) * 4;
            uint8_t t[4] = {(uint8_t)(s[0] * c[0] / 255), (uint8_t)(s[1] * c[1] / 255),
                            (uint8_t)(s[2] * c[2] / 255), s[3]};
            int i, j;
            for (j = 0; j < SCALE; j++)
                for (i = 0; i < SCALE; i++)
                    blend(p, x + sx * SCALE + i, y + sy * SCALE + j, t);
        }
    return (int)ic->w * SCALE;
}

static int draw_number(struct vkvr_panel *p, int v, int x, int y, const uint8_t *c)
{
    char buf[12];
    int i, n = snprintf(buf, sizeof(buf), "%d", v < 0 ? 0 : v);
    for (i = 0; i < n; i++)
        x += draw_sprite(p, &spr_num[buf[i] - '0'], x, y, c, 0);
    return x;
}

static int glyph_w(unsigned char ch) { return font_ci[ch].w * SCALE; }

static void draw_glyph(struct vkvr_panel *p, unsigned char ch, int x, int y,
                       const uint8_t *c)
{
    int gx, gy, i, j;
    for (gy = 0; gy < font_rowh; gy++)
        for (gx = 0; gx < font_ci[ch].w; gx++) {
            int idx = font_data[font_ci[ch].off + gy * 256 + gx];
            const unsigned char *pc = font_pal + idx * 3;
            int lum = pc[0] > pc[1] ? pc[0] : pc[1];
            uint8_t t[4];
            if (idx == 255 || !lum)
                continue; /* transparent */
            t[0] = (uint8_t)(c[0] * lum / 255);
            t[1] = (uint8_t)(c[1] * lum / 255);
            t[2] = (uint8_t)(c[2] * lum / 255);
            t[3] = (uint8_t)lum;
            for (j = 0; j < SCALE; j++)
                for (i = 0; i < SCALE; i++)
                    blend(p, x + gx * SCALE + i, y + gy * SCALE + j, t);
        }
}

static void render_vitals(struct vkvr_panel *p)
{
    const uint8_t *hc = health >= 0 && health <= 25 ? hud_red : hud_blue;
    int a = armor < 0 ? 0 : armor > 100 ? 100 : armor, x = 12, top;

    p->w = VITALS_W;
    p->h = VITALS_H;
    plate(p);
    if (sprites_state != 1)
        return;
    x += draw_sprite(p, &spr_cross, x, (VITALS_H - (int)spr_cross.h * SCALE) / 2, hc, 0) + 8;
    x = draw_number(p, health, x, (VITALS_H - 20 * SCALE) / 2, hc) + 24;
    /* suit: empty outline, full part from the bottom up (CHudBattery) */
    top = (VITALS_H - (int)spr_suit_empty.h * SCALE) / 2;
    draw_sprite(p, &spr_suit_empty, x, top, hud_blue, 0);
    draw_sprite(p, &spr_suit_full, x, top, hud_blue,
                (int)spr_suit_full.h - (int)spr_suit_full.h * a / 100);
    x += (int)spr_suit_empty.w * SCALE + 8;
    draw_number(p, armor, x, (VITALS_H - 20 * SCALE) / 2, hud_blue);
}

static void render_chat(struct vkvr_panel *p)
{
    int l, y = 6;

    p->w = VKVR_PANEL_W;
    p->h = VKVR_PANEL_H;
    memset(p->rgba, 0, (size_t)p->w * p->h * 4);
    if (!chat_n || font_state != 1)
        return;
    plate(p);
    for (l = 0; l < chat_n && y + font_rowh * SCALE <= (int)p->h; l++) {
        const unsigned char *t = (const unsigned char *)chat[l];
        const uint8_t *c = chat_white;
        int x = 8, name = 0;
        for (; *t; t++) {
            if (*t <= 4) { /* SayText colour codes: 2/3 = name colour */
                name = *t == 2 || *t == 3;
                c = name ? hud_blue : chat_white;
                continue;
            }
            if (name && *t == ':')
                name = 0, c = chat_white;
            if (*t != ' ' && (t == (const unsigned char *)chat[l] || t[-1] == ' ')) {
                /* word wrap: move a word that does not fit to the next row */
                int ww = 0;
                const unsigned char *u;
                for (u = t; *u > ' '; u++)
                    ww += glyph_w(*u);
                if (x > 8 && x + ww > (int)p->w - 8) {
                    x = 8;
                    y += font_rowh * SCALE;
                }
            }
            if (x + glyph_w(*t) > (int)p->w - 8) { /* a word longer than a row */
                x = 8;
                y += font_rowh * SCALE;
                if (y + font_rowh * SCALE > (int)p->h)
                    break;
            }
            draw_glyph(p, *t, x, y, name ? hud_blue : c);
            x += glyph_w(*t);
        }
        y += font_rowh * SCALE;
    }
    if (y + 6 < (int)p->h)
        p->h = (uint32_t)(y + 6); /* only the rows in use (rows are top-down) */
}

/* the status lines, centred, one row each */
static void render_label(struct vkvr_panel *p)
{
    int l, y = 6, rows = 0, wmax = 0;
    const unsigned char *t;

    for (l = 0; l < STATUS_LINES; l++) {
        int w = 0;
        if (!status_line[l][0])
            continue;
        for (t = (const unsigned char *)status_line[l]; *t; t++)
            w += glyph_w(*t);
        wmax = w > wmax ? w : wmax;
        rows++;
    }
    p->w = VKVR_PANEL_W;
    p->h = 0;
    if (!rows || font_state != 1)
        return;
    p->h = (uint32_t)(rows * font_rowh * SCALE + 12);
    if (p->h > VKVR_PANEL_H)
        p->h = VKVR_PANEL_H;
    if (wmax + 16 < (int)p->w)
        p->w = (uint32_t)(wmax + 16);
    plate(p);
    for (l = 0, rows = 0; l < STATUS_LINES && y + font_rowh * SCALE <= (int)p->h; l++) {
        int x, w = 0;
        if (!status_line[l][0])
            continue;
        rows++;
        for (t = (const unsigned char *)status_line[l]; *t; t++)
            w += glyph_w(*t);
        x = target ? 8 : ((int)p->w - w) / 2; /* player info: left-aligned */
        for (t = (const unsigned char *)status_line[l]; *t && x + glyph_w(*t) <= (int)p->w; t++) {
            draw_glyph(p, *t, x, y, target ? id_green : rows == 1 ? hud_blue : chat_white);
            x += glyph_w(*t);
        }
        y += font_rowh * SCALE;
    }
}

static void publish(struct vkvr_panel *dst, void (*render)(struct vkvr_panel *))
{
    static struct vkvr_panel tmp; /* drawn here, then copied in one go */
    tmp.w = tmp.h = 0;
    render(&tmp);
    __atomic_add_fetch(&dst->seq, 1, __ATOMIC_ACQ_REL);
    dst->w = tmp.w;
    dst->h = tmp.h;
    memcpy(dst->rgba, tmp.rgba, (size_t)tmp.w * tmp.h * 4);
    __atomic_add_fetch(&dst->seq, 1, __ATOMIC_ACQ_REL);
}

void hud_reset_publish(void)
{
    vitals_dirty = chat_dirty = label_dirty = 1;
}

void hud_update(struct vkvr_shm *s)
{
    if (!sprites_state)
        load_sprites();
    if (!font_state)
        load_font();
    if (chat_n && hud_now() >= chat_scroll_at) { /* oldest line scrolls off */
        memmove(chat[0], chat[1], sizeof(chat[0]) * (CHAT_LINES - 1));
        chat_n--;
        chat_scroll_at = hud_now() + CHAT_SCROLL_S;
        chat_dirty = 1;
    }
    if (vitals_dirty) {
        publish(&s->vitals, render_vitals);
        vitals_dirty = 0;
    }
    if (chat_dirty) {
        publish(&s->chat, render_chat);
        chat_dirty = 0;
    }
    if (label_dirty) {
        status_player = parse_status();
        if (target) { /* the player the laser is on wins over the status bar */
            target_lines();
            status_player = target;
        }
        publish(&s->label, render_label);
        label_dirty = 0;
    }
}
