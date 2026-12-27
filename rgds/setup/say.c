/* rgds-say: a message on the RG DS Plus's top screen, for the first-run and launch scripts (MIT, as the rest of this
   repository's own code).

     rgds-say [--wait] [--yes LABEL] [--no LABEL] [--status FILE] TITLE [LINE...]

   Shows TITLE and the lines under it (a long line is wrapped). With --wait it waits for a button: A or Start answers
   yes (exit 0), B or Select answers no (exit 1); the footer names them (--yes, --no: their words; --no "" for one
   button). With --status FILE it shows FILE's text under the lines, read again four times a second, and the time it
   has been up, until it is stopped (TERM): a long job's progress. ASCII only (SDL's own 8x8 font). */
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <unistd.h>

#define MAXTEXT 16384

static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

static char text[MAXTEXT];
#define BG 0x101820   /* the page */

/* ---------- BananaOS's accent colour, worked out as its banana-ui does (ui/src/theme.h, theme.cpp applyTheme;
 * the same as BananaDS's menu, SuperDrastic menu.c accent_load): settings.conf's accent (yellow, orange, blue, red,
 * green, purple, pink; /data/banana/settings.conf, else the image's default in /etc/banana/settings.conf), a user
 * theme's own shade of it ("accent", "accent.base", or "accents": { "<name>": ... }) and accent_text (auto, dark,
 * light). Read only. Anything missing or odd: banana yellow. ---------- */
static const struct { const char *name; uint32_t base, light, low; } ACCENTS[] = {
    { "yellow", 0xf0b429, 0xffe68a, 0xc98f12 }, { "orange", 0xf0832c, 0xffd0a6, 0xc96616 },
    { "blue", 0x4a9fe0, 0xb7e1ff, 0x2f7fc0 },   { "red", 0xe8574d, 0xffb8b0, 0xc23b32 },
    { "green", 0x56bf6b, 0xbff0c8, 0x3d9a52 },  { "purple", 0xa07ae6, 0xddd0ff, 0x7f58c4 },
    { "pink", 0xec6fa8, 0xffc6e0, 0xc9508a } };
static uint32_t cmix(uint32_t a, uint32_t b, float t) {   /* RGB, t of the way from a to b */
    uint32_t o = 0;
    for (int sh = 0; sh <= 16; sh += 8) { float x = (a >> sh) & 255, y = (b >> sh) & 255; o |= (uint32_t)(x + (y - x) * t + 0.5f) << sh; }
    return o;
}
static float rel_lum(uint32_t c) {
    float v[3];
    for (int i = 0; i < 3; i++) { float x = ((c >> (16 - 8 * i)) & 255) / 255.0f; v[i] = x <= 0.03928f ? x / 12.92f : powf((x + 0.055f) / 1.055f, 2.4f); }
    return 0.2126f * v[0] + 0.7152f * v[1] + 0.0722f * v[2];
}
static float contrast(uint32_t a, uint32_t b) { float x = rel_lum(a), y = rel_lum(b); return (fmaxf(x, y) + 0.05f) / (fminf(x, y) + 0.05f); }
/* "#rgb", "#rrggbb", "#rrggbbaa" -> 0xRRGGBB */
static int parse_color(const char *v, uint32_t *out) {
    if (!v || v[0] != '#') return 0;
    char h[9]; size_t n = strlen(v + 1);
    for (size_t i = 0; i < n; i++) if (!((v[1 + i] >= '0' && v[1 + i] <= '9') || ((v[1 + i] | 32) >= 'a' && (v[1 + i] | 32) <= 'f'))) return 0;
    if (n == 3) { h[0] = h[1] = v[1]; h[2] = h[3] = v[2]; h[4] = h[5] = v[3]; h[6] = 0; }
    else if (n == 6 || n == 8) { memcpy(h, v + 1, 6); h[6] = 0; }
    else return 0;
    *out = (uint32_t)strtoul(h, 0, 16);
    return 1;
}
/* a theme file's strings, flattened as banana-ui reads them ("accents.blue", "accent.base"): JSON with comments of
 * both kinds (line and block) */
typedef struct { char key[64], val[64]; } tkv;
static int tj_ws(const char **p) {
    for (;;) {
        while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r' || **p == ',' || **p == ':') (*p)++;
        if ((*p)[0] == '/' && (*p)[1] == '/') { while (**p && **p != '\n') (*p)++; continue; }
        if ((*p)[0] == '/' && (*p)[1] == '*') { const char *e = strstr(*p + 2, "*" "/"); *p = e ? e + 2 : *p + strlen(*p); continue; }
        return **p;
    }
}
static void tj_str(const char **p, char *out, size_t n) {   /* at a '"': the string, escapes taken as the next character */
    size_t k = 0; (*p)++;
    while (**p && **p != '"') { if (**p == '\\' && (*p)[1]) (*p)++; if (k + 1 < n) out[k++] = **p; (*p)++; }
    out[k] = 0; if (**p == '"') (*p)++;
}
static void tj_value(const char **p, const char *path, tkv *kv, int *nkv, int max, int depth);
static void tj_object(const char **p, const char *path, tkv *kv, int *nkv, int max, int depth) {
    (*p)++;   /* '{' */
    while (tj_ws(p) && **p != '}') {
        if (**p != '"') { (*p)++; continue; }
        char k[64], full[64]; tj_str(p, k, sizeof k);
        snprintf(full, sizeof full, "%s%s%s", path, *path ? "." : "", k);
        tj_ws(p); tj_value(p, full, kv, nkv, max, depth + 1);
    }
    if (**p == '}') (*p)++;
}
static void tj_value(const char **p, const char *path, tkv *kv, int *nkv, int max, int depth) {
    if (depth > 8) { *p += strlen(*p); return; }
    if (**p == '{') tj_object(p, path, kv, nkv, max, depth);
    else if (**p == '"') { char v[64]; tj_str(p, v, sizeof v); if (*nkv < max) { snprintf(kv[*nkv].key, sizeof kv[0].key, "%s", path); snprintf(kv[*nkv].val, sizeof kv[0].val, "%s", v); (*nkv)++; } }
    else if (**p == '[') { int d = 0; do { if (**p == '[') d++; else if (**p == ']') d--; else if (**p == '"') { char t[64]; tj_str(p, t, sizeof t); continue; } (*p)++; } while (**p && d > 0); }
    else while (**p && **p != ',' && **p != '}' && **p != '\n') (*p)++;   /* a number, true, false, null */
}
/* key's value, or 0 */
static const char *tkv_get(const tkv *kv, int n, const char *key) { for (int i = 0; i < n; i++) if (!strcmp(kv[i].key, key)) return kv[i].val; return 0; }
/* a key's value in settings.conf ("key = value" lines), into out ("" when it isn't there) */
static void conf_get(const char *path, const char *key, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[512]; size_t kl = strlen(key);
    while (fgets(line, sizeof line, f)) {
        char *l = line; while (*l == ' ' || *l == '\t') l++;
        if (strncmp(l, key, kl) || (l[kl] != ' ' && l[kl] != '\t' && l[kl] != '=')) continue;
        l += kl; while (*l == ' ' || *l == '\t') l++;
        if (*l != '=') continue;
        l++; while (*l == ' ' || *l == '\t') l++;
        size_t m = strcspn(l, "\r\n"); while (m && (l[m - 1] == ' ' || l[m - 1] == '\t')) m--;
        snprintf(out, n, "%.*s", (int)m, l);
    }
    fclose(f);
}
static uint32_t ac_base = 0xf0b429, ac_text = 0xf0b429, ac_on = 0x17161c;
static void accent_load(void)
{
    const char *conf = getenv("BANANA_SETTINGS"); if (!conf || !*conf) conf = "/data/banana/settings.conf";
    const char *def = getenv("BANANA_SETTINGS_DEFAULT"); if (!def || !*def) def = "/etc/banana/settings.conf";
    char name[32], text_mode[16], theme[200];
    conf_get(conf, "accent", name, sizeof name);
    conf_get(conf, "accent_text", text_mode, sizeof text_mode);
    conf_get(conf, "theme", theme, sizeof theme);
    if (!name[0]) conf_get(def, "accent", name, sizeof name);
    if (!text_mode[0]) conf_get(def, "accent_text", text_mode, sizeof text_mode);
    if (!theme[0]) conf_get(def, "theme", theme, sizeof theme);
    int k = 0; for (int i = 0; i < (int)(sizeof ACCENTS / sizeof ACCENTS[0]); i++) if (!strcmp(name, ACCENTS[i].name)) k = i;
    uint32_t base = ACCENTS[k].base;
    /* a user theme ("user:<name>": banana/themes beside settings.conf, then the image's; "file:<path>") may have its own */
    char path[400] = "";
    if (!strncmp(theme, "user:", 5) && !strchr(theme + 5, '/')) {
        const char *dir = getenv("BANANA_THEMES");
        if (dir && *dir) snprintf(path, sizeof path, "%s/%s.json", dir, theme + 5);
        else { const char *sl = strrchr(conf, '/');
            snprintf(path, sizeof path, "%.*s/themes/%s.json", sl ? (int)(sl - conf) : 1, sl ? conf : ".", theme + 5); }
        if (access(path, R_OK)) snprintf(path, sizeof path, "/usr/share/banana/themes/%s.json", theme + 5);
    } else if (!strncmp(theme, "file:", 5)) snprintf(path, sizeof path, "%s", theme + 5);
    FILE *f = path[0] ? fopen(path, "rb") : 0;
    if (f) {
        static char buf[256 << 10]; size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; fclose(f);
        static tkv kv[256]; int nkv = 0; const char *p = buf;
        if (tj_ws(&p) == '{') tj_object(&p, "", kv, &nkv, 256, 0);
        uint32_t c; char key[64]; const char *a = tkv_get(kv, nkv, "accent");
        if (parse_color(a, &c)) base = c;
        else if (parse_color(tkv_get(kv, nkv, "accent.base"), &c)) base = c;
        else if (a && *a) for (int i = 0; i < (int)(sizeof ACCENTS / sizeof ACCENTS[0]); i++)
            if (!strcmp(a, ACCENTS[i].name)) base = ACCENTS[i].base;
        snprintf(key, sizeof key, "accents.%s", name);
        if (parse_color(tkv_get(kv, nkv, key), &c)) base = c;
    }
    int mode = !strcmp(text_mode, "dark") ? 1 : !strcmp(text_mode, "light") ? 2 : 0;
    const uint32_t ink_dark = 0x17161c, ink_light = 0xffffff;
    ac_base = base;
    ac_on = mode == 1 ? ink_dark : mode == 2 ? ink_light : contrast(base, ink_dark) >= contrast(base, ink_light) ? ink_dark : ink_light;
    /* the title on the dark page: the accent, lightened just enough to read (4.5:1) */
    ac_text = base;
    for (float t = 0.05f; contrast(ac_text, BG) < 4.5f && t <= 1.0f; t += 0.05f) ac_text = cmix(base, 0xffffff, t);
}
static void set_color(SDL_Renderer *r, uint32_t c) { SDL_SetRenderDrawColor(r, (c >> 16) & 255, (c >> 8) & 255, c & 255, 255); }

static void add(const char *s)
{
    size_t n = strlen(text);
    if (n + strlen(s) + 2 < sizeof text) { strcat(text, s); strcat(text, "\n"); }
}

/* draws text from y on, wrapped at cols characters of size px; returns the y under it */
static float draw_wrapped(SDL_Renderer *r, const char *s, float x, float y, int cols, float px)
{
    char line[512];
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) : strlen(s);
        if (len == 0) { y += px * 1.6f; s += nl ? 1 : 0; continue; }
        while (len > 0) {
            size_t take = len;
            if ((int)take > cols) {                              /* at the last space that fits */
                take = (size_t)cols;
                while (take > 0 && s[take] != ' ') take--;
                if (take == 0) take = (size_t)cols;
            }
            if (take >= sizeof line) take = sizeof line - 1;
            memcpy(line, s, take); line[take] = 0;
            SDL_SetRenderScale(r, px / 8.0f, px / 8.0f);
            SDL_RenderDebugText(r, x / (px / 8.0f), y / (px / 8.0f), line);
            y += px * 1.6f;
            s += take; len -= take;
            while (len > 0 && *s == ' ') { s++; len--; }
        }
        if (nl) s++;
    }
    SDL_SetRenderScale(r, 1, 1);
    return y;
}

int main(int argc, char **argv)
{
    int wait = 0;
    const char *yes = "OK", *no = "Quit", *status = NULL, *title = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--print-accent")) {   /* (for tests: the colours this handheld's settings give) */
            accent_load();
            printf("accent #%06x title #%06x on-accent #%06x\n", (unsigned)ac_base, (unsigned)ac_text, (unsigned)ac_on);
            return 0;
        }
        if (!strcmp(argv[i], "--wait")) wait = 1;
        else if (!strcmp(argv[i], "--yes") && i + 1 < argc) yes = argv[++i];
        else if (!strcmp(argv[i], "--no") && i + 1 < argc) no = argv[++i];
        else if (!strcmp(argv[i], "--status") && i + 1 < argc) status = argv[++i];
        else if (!title) title = argv[i];
        else add(argv[i]);
    }
    if (!title) { fprintf(stderr, "usage: rgds-say [--wait] [--yes L] [--no L] [--status FILE] TITLE [LINE...]\n"); return 2; }
    /* whatever happens, the message is also in the log */
    fprintf(stderr, "rgds-say: %s\n%s", title, text);
    accent_load();
    signal(SIGTERM, on_term); signal(SIGINT, on_term); signal(SIGHUP, on_term);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) { fprintf(stderr, "rgds-say: %s\n", SDL_GetError()); return 3; }
    const char *db = getenv("RGDS_SAY_PADS");
    if (db) SDL_AddGamepadMappingsFromFile(db);
    /* The handheld's own pad gets BananaOS's mapping, whose A is the button marked A. A game's file (RGDS_SAY_PADS)
       maps by position, the PlayStation way, which puts SDL's A on the button marked B. */
    int nj = 0; SDL_JoystickID *js = SDL_GetJoysticks(&nj);
    for (int i = 0; js && i < nj; i++) {
        const char *n = SDL_GetJoystickNameForID(js[i]);
        if (!n || strcmp(n, "retrogame_joypad")) continue;
        char guid[64], map[512];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(js[i]), guid, sizeof guid);
        snprintf(map, sizeof map, "%s,retrogame_joypad,a:b1,b:b0,x:b2,y:b3,back:b8,start:b9,dpup:b13,dpdown:b14,"
                 "dpleft:b15,dpright:b16,leftshoulder:b4,rightshoulder:b5,lefttrigger:b6,righttrigger:b7,platform:Linux,", guid);
        SDL_AddGamepadMapping(map);
    }
    SDL_free(js);

    /* the top panel (BANANA_TOP, else DSI-2), else the first display */
    const char *want = getenv("BANANA_TOP"); if (!want || !*want) want = "DSI-2";
    int count = 0; SDL_DisplayID *ds = SDL_GetDisplays(&count), chosen = ds && count ? ds[0] : 0;
    for (int i = 0; ds && i < count; i++) { const char *n = SDL_GetDisplayName(ds[i]); if (n && strstr(n, want)) chosen = ds[i]; }
    SDL_free(ds);
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_Rect b = {0, 0, 1024, 768};
    if (chosen) SDL_GetDisplayBounds(chosen, &b);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(chosen));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(chosen));
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, b.w);
    SDL_SetNumberProperty(p, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, b.h);
    SDL_SetBooleanProperty(p, SDL_PROP_WINDOW_CREATE_FULLSCREEN_BOOLEAN, true);
    SDL_Window *w = SDL_CreateWindowWithProperties(p);
    SDL_Renderer *r = w ? SDL_CreateRenderer(w, NULL) : NULL;
    if (!r) { fprintf(stderr, "rgds-say: %s\n", SDL_GetError()); SDL_Quit(); return 3; }
    SDL_SetRenderVSync(r, 1);
    SDL_HideCursor();

    int W = 0, H = 0; SDL_GetCurrentRenderOutputSize(r, &W, &H);
    float m = W / 32.0f, tpx = W >= 800 ? 32 : 16, px = W >= 800 ? 24 : 12;
    int tcols = (int)((W - 2 * m) / tpx), cols = (int)((W - 2 * m) / px);
    Uint64 t0 = SDL_GetTicks(), lastread = 0;
    char st[MAXTEXT] = "";
    int answer = -1;
    while (!stop && answer < 0) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_EVENT_QUIT) stop = 1;
            else if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
            else if (wait && e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
                SDL_Gamepad *g = SDL_GetGamepadFromID(e.gbutton.which);
                SDL_GamepadButtonLabel l = g ? SDL_GetGamepadButtonLabel(g, (SDL_GamepadButton)e.gbutton.button)
                                             : SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN;
                if (l == SDL_GAMEPAD_BUTTON_LABEL_A || e.gbutton.button == SDL_GAMEPAD_BUTTON_START) answer = 0;
                else if (*no && (l == SDL_GAMEPAD_BUTTON_LABEL_B || e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK)) answer = 1;
            } else if (wait && e.type == SDL_EVENT_KEY_DOWN) {
                if (e.key.key == SDLK_RETURN || e.key.key == SDLK_SPACE) answer = 0;
                else if (*no && e.key.key == SDLK_ESCAPE) answer = 1;
            }
        }
        Uint64 now = SDL_GetTicks();
        if (status && now - lastread >= 250) {
            lastread = now;
            FILE *f = fopen(status, "r");
            if (f) { size_t n = fread(st, 1, sizeof st - 1, f); st[n] = 0; fclose(f); }
        }
        set_color(r, BG); SDL_RenderClear(r);
        set_color(r, ac_text);
        float y = draw_wrapped(r, title, m, m, tcols, tpx) + tpx * 0.5f;
        SDL_SetRenderDrawColor(r, 230, 236, 240, 255);
        y = draw_wrapped(r, text, m, y, cols, px);
        if (status) {
            SDL_SetRenderDrawColor(r, 150, 200, 220, 255);
            y = draw_wrapped(r, st, m, y + px * 0.5f, cols, px);
            char up[32]; unsigned s = (unsigned)((now - t0) / 1000);
            snprintf(up, sizeof up, "%u:%02u", s / 60, s % 60);
            SDL_SetRenderDrawColor(r, 120, 140, 150, 255);
            draw_wrapped(r, up, W - m - px * (float)strlen(up), H - m - px, cols, px);
        }
        if (wait) {
            char foot[160];
            if (*no) snprintf(foot, sizeof foot, "A: %s     B: %s", yes, no);
            else snprintf(foot, sizeof foot, "A: %s", yes);
            /* the buttons on a plate in the accent, their text as BananaOS's Text on accent says */
            SDL_FRect plate = {m - px * 0.5f, H - m - px * 1.5f, px * (float)strlen(foot) + px, px * 2.0f};
            set_color(r, ac_base); SDL_RenderFillRect(r, &plate);
            set_color(r, ac_on);
            draw_wrapped(r, foot, m, H - m - px, cols, px);
        }
        SDL_RenderPresent(r);
        if (!wait && !status) SDL_Delay(50);
    }
    SDL_DestroyRenderer(r); SDL_DestroyWindow(w); SDL_Quit();
    return answer < 0 ? 0 : answer;
}
