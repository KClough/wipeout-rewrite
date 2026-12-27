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

#define MAXTEXT 16384

static volatile sig_atomic_t stop;
static void on_term(int s) { (void)s; stop = 1; }

static char text[MAXTEXT];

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
        SDL_SetRenderDrawColor(r, 16, 24, 32, 255); SDL_RenderClear(r);
        SDL_SetRenderDrawColor(r, 255, 206, 95, 255);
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
            SDL_SetRenderDrawColor(r, 255, 206, 95, 255);
            draw_wrapped(r, foot, m, H - m - px, cols, px);
        }
        SDL_RenderPresent(r);
        if (!wait && !status) SDL_Delay(50);
    }
    SDL_DestroyRenderer(r); SDL_DestroyWindow(w); SDL_Quit();
    return answer < 0 ? 0 : answer;
}
