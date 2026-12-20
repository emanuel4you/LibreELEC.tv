// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Dreambox Two 240x86 LCDproc daemon (/dev/fb1)
 * Copyright (C) 2026-present Emanuel Strobel
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define LCD_W 240
#define LCD_H 86
#define FG_COLOR 0x05fc /* Dreambox Gold (RGB565) */
#define BG_COLOR 0x0000
#define MAX_SCREENS 8

#include "font_unicode.h"

typedef struct {
    char name[32];
    int prio; /* 0=background, 1=info, 2=foreground, 3=alert */
    uint16_t lines[2][21];
    int hbar_row;
    int hbar_x;
    int hbar_len;
} lcd_screen_t;

static int fbfd = -1;
static uint16_t fb[LCD_W * LCD_H];
static lcd_screen_t screens[MAX_SCREENS];
static int num_screens = 0;

static lcd_screen_t *get_screen(const char *name, bool create)
{
    for (int i = 0; i < num_screens; i++)
        if (!strcmp(screens[i].name, name))
            return &screens[i];
    if (!create || num_screens >= MAX_SCREENS)
        return NULL;
    lcd_screen_t *s = &screens[num_screens++];
    memset(s, 0, sizeof(*s));
    for (int r = 0; r < 2; r++) for (int c = 0; c < 21; c++) s->lines[r][c] = FONT_SPACE_IDX;
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->prio = 1;
    s->hbar_row = -1;
    return s;
}

static lcd_screen_t *active_screen(void)
{
    lcd_screen_t *best = NULL;
    for (int i = 0; i < num_screens; i++) {
        if (!best || screens[i].prio >= best->prio)
            best = &screens[i];
    }
    return best;
}

/* Binary search for Unicode codepoint in Terminus 8x16 glyph table */
static uint16_t lookup_unicode_glyph(uint32_t cp)
{
    int lo = 0, hi = (int)(sizeof(font_uni_map) / sizeof(font_uni_map[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint16_t mcp = font_uni_map[mid].cp;
        if (mcp == cp) return font_uni_map[mid].idx;
        if (mcp < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return FONT_QMARK_IDX;
}

/* Render a single 8x16 glyph scaled to 10x28 (or compact 9x23 for top-right clock) */
static void draw_glyph(int cx, int cy, uint16_t gidx, bool small_clock)
{
    if (gidx >= (sizeof(font8x16) / sizeof(font8x16[0])))
        gidx = FONT_QMARK_IDX;
    const uint8_t *glyph = font8x16[gidx];
    int gw = small_clock ? 9 : 10;
    int gh = small_clock ? 23 : 28;
    int x0 = small_clock ? (186 + (cx - 15) * 10) : (10 + cx * 11);
    int y0 = small_clock ? 8 : (10 + cy * 34);

    for (int dy = 0; dy < gh; dy++) {
        int gy = (dy * 16) / gh;
        uint8_t row = glyph[gy];
        for (int dx = 0; dx < gw; dx++) {
            int gx = (dx * 8) / gw;
            uint16_t col = (row & (0x80 >> gx)) ? FG_COLOR : BG_COLOR;
            int px = x0 + dx;
            int py = y0 + dy;
            if (px < LCD_W && py < LCD_H)
                fb[py * LCD_W + px] = col;
        }
    }
}

static void render_screen(void)
{
    lcd_screen_t *s = active_screen();
    if (!s) return;

    memset(fb, 0, sizeof(fb));

    for (int r = 0; r < 2; r++) {
        if (r == s->hbar_row && s->hbar_len > 0) {
            int y0 = 14 + r * 34;
            int x0 = 10 + s->hbar_x * 11;
            int w = (s->hbar_len * 220) / 160;
            if (w > LCD_W - 10 - x0) w = LCD_W - 10 - x0;
            for (int y = y0; y < y0 + 18 && y < LCD_H - 6; y++)
                for (int x = x0; x < x0 + w; x++)
                    fb[y * LCD_W + x] = FG_COLOR;
            continue;
        }
        /* Detect HH:MM clock anywhere on top row and right-align to columns 15..19 */
        bool has_clock = false;
        if (r == 0) {
            uint16_t colon_g = lookup_unicode_glyph(':');
            uint16_t g0 = lookup_unicode_glyph('0');
            uint16_t g9 = lookup_unicode_glyph('9');
            for (int pos = 17; pos >= 2; pos--) {
                if (s->lines[0][pos] == colon_g &&
                    s->lines[0][pos - 2] >= g0 && s->lines[0][pos - 2] <= g9 &&
                    s->lines[0][pos - 1] >= g0 && s->lines[0][pos - 1] <= g9 &&
                    s->lines[0][pos + 1] >= g0 && s->lines[0][pos + 1] <= g9 &&
                    s->lines[0][pos + 2] >= g0 && s->lines[0][pos + 2] <= g9) {
                    if (pos != 17) {
                        uint16_t clk[5];
                        for (int k = 0; k < 5; k++) {
                            clk[k] = s->lines[0][pos - 2 + k];
                            s->lines[0][pos - 2 + k] = FONT_SPACE_IDX;
                        }
                        for (int k = 0; k < 5; k++)
                            s->lines[0][15 + k] = clk[k];
                    }
                    has_clock = true;
                    break;
                }
            }
        }
        for (int c = 0; c < 20; c++)
            draw_glyph(c, r, s->lines[r][c], has_clock && c >= 15);
    }

    if (fbfd >= 0)
        pwrite(fbfd, fb, sizeof(fb), 0);
}

/* Decode next UTF-8 character from LCDproc widget string into font glyph index */
static uint16_t decode_char(const unsigned char **pp)
{
    unsigned char c = **pp;
    if (!c) return FONT_SPACE_IDX;
    (*pp)++;
    if (c == '\\' && **pp) {
        c = **pp;
        (*pp)++;
    }
    uint32_t cp = '?';
    if (c < 0x80) {
        cp = (c >= 32 && c <= 126) ? c : '?';
    } else if ((c & 0xE0) == 0xC0 && (**pp & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x1F) << 6) | (**pp & 0x3F);
        (*pp)++;
    } else if ((c & 0xF0) == 0xE0 && (**pp & 0xC0) == 0x80 && ((*pp)[1] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(**pp & 0x3F) << 6) | ((*pp)[1] & 0x3F);
        (*pp) += 2;
    } else if ((c & 0xF8) == 0xF0 && (**pp & 0xC0) == 0x80 && ((*pp)[1] & 0xC0) == 0x80 && ((*pp)[2] & 0xC0) == 0x80) {
        (*pp) += 3;
        return FONT_QMARK_IDX;
    } else if (c >= 0xA0) {
        cp = c;
    }
    return lookup_unicode_glyph(cp);
}

static void handle_cmd(int fd, char *cmd)
{
    while (*cmd && isspace((unsigned char)*cmd)) cmd++;
    if (!*cmd) return;

    if (!strncmp(cmd, "hello", 5)) {
        const char *resp = "connect LCDproc 0.5.9 protocol 0.3 lcd wid 20 hgt 2 cellwid 11 cellhgt 28\n";
        write(fd, resp, strlen(resp));
        return;
    }

    char scr[32];
    if (sscanf(cmd, "screen_add %31s", scr) == 1) {
        get_screen(scr, true);
        write(fd, "success\n", 8);
        return;
    }

    if (sscanf(cmd, "screen_del %31s", scr) == 1) {
        for (int i = 0; i < num_screens; i++) {
            if (!strcmp(screens[i].name, scr)) {
                screens[i] = screens[--num_screens];
                break;
            }
        }
        render_screen();
        write(fd, "success\n", 8);
        return;
    }

    if (sscanf(cmd, "screen_set %31s", scr) == 1) {
        lcd_screen_t *s = get_screen(scr, true);
        if (s) {
            if (strstr(cmd, "hidden") || strstr(cmd, "background")) s->prio = 0;
            else if (strstr(cmd, "info")) s->prio = 1;
            else if (strstr(cmd, "foreground")) s->prio = 2;
            else if (strstr(cmd, "alert")) s->prio = 3;
            render_screen();
        }
        write(fd, "success\n", 8);
        return;
    }

    if (!strncmp(cmd, "widget_set", 10)) {
        char *q1 = strchr(cmd, '"');
        int x = 1, y = 1, len = 0;
        if (sscanf(cmd, "widget_set %31s", scr) == 1) {
            lcd_screen_t *s = get_screen(scr, true);
            if (s && q1) {
                char *q2 = strrchr(q1 + 1, '"');
                if (q2) *q2 = '\0';
                sscanf(cmd, "%*s %*s %*s %d %d", &x, &y);

                if (y >= 1 && y <= 2) {
                    int r = y - 1;
                    if (s->hbar_row == r) s->hbar_row = -1;
                    for (int c = 0; c < 21; c++) s->lines[r][c] = FONT_SPACE_IDX;
                    int start = (x >= 1) ? x - 1 : 0;
                    const unsigned char *p = (const unsigned char *)(q1 + 1);
                    for (int i = 0; *p && start + i < 20; i++)
                        s->lines[r][start + i] = decode_char(&p);
                    if (s == active_screen())
                        render_screen();
                }
            } else if (s && sscanf(cmd, "%*s %*s %*s %d %d %d", &x, &y, &len) == 3) {
                if (y >= 1 && y <= 2) {
                    s->hbar_row = y - 1;
                    s->hbar_x = (x >= 1) ? x - 1 : 0;
                    s->hbar_len = len;
                    if (s == active_screen())
                        render_screen();
                }
            }
        }
    }

    write(fd, "success\n", 8);
}

int main(void)
{
    fbfd = open("/dev/fb1", O_RDWR);
    if (fbfd < 0) {
        perror("open /dev/fb1");
        return 1;
    }

    int srv = socket(AF_INET6, SOCK_STREAM, 0);
    int opt = 1, v6only = 0;
    if (srv >= 0) {
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        setsockopt(srv, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
        struct sockaddr_in6 addr6 = {
            .sin6_family = AF_INET6,
            .sin6_addr = in6addr_any,
            .sin6_port = htons(13666),
        };
        if (bind(srv, (struct sockaddr *)&addr6, sizeof(addr6)) < 0) {
            close(srv);
            srv = -1;
        }
    }
    if (srv < 0) {
        srv = socket(AF_INET, SOCK_STREAM, 0);
        if (srv < 0) return 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        struct sockaddr_in addr4 = {
            .sin_family = AF_INET,
            .sin_addr.s_addr = htonl(INADDR_ANY),
            .sin_port = htons(13666),
        };
        if (bind(srv, (struct sockaddr *)&addr4, sizeof(addr4)) < 0) return 1;
    }
    listen(srv, 4);

    int client = -1;
    char buf[2048];

    while (1) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        int maxfd = srv;
        if (client >= 0) {
            FD_SET(client, &rfds);
            if (client > maxfd) maxfd = client;
        }
        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) < 0) continue;

        if (FD_ISSET(srv, &rfds)) {
            int nc = accept(srv, NULL, NULL);
            if (nc >= 0) {
                if (client >= 0) close(client);
                num_screens = 0;
                client = nc;
            }
        }
        if (client >= 0 && FD_ISSET(client, &rfds)) {
            ssize_t n = read(client, buf, sizeof(buf) - 1);
            if (n <= 0) {
                close(client);
                client = -1;
            } else {
                buf[n] = '\0';
                char *line = strtok(buf, "\r\n");
                while (line) {
                    handle_cmd(client, line);
                    line = strtok(NULL, "\r\n");
                }
            }
        }
    }
    return 0;
}
