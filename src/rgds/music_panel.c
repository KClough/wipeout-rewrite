// RG DS Plus: the bottom screen, as on the 3DS (n3ds/music_panel.c): the music, in the look of the menus and the
// race display. Tap PREV, NEXT or the play mode between them. What is picked here lasts for the race: each new one
// starts a random track (race_init). Laid out at the 3DS's 320 x 240, drawn by the GPU at the panel's size.

#include <stdlib.h>
#include <string.h>

#include "../render.h"
#include "../utils.h"
#include "../platform.h"
#include "../wipeout/game.h"
#include "../wipeout/sfx.h"
#include "../wipeout/ui.h"
#include "../wipeout/image.h"
#include "rgds.h"

#define COLOR_LIT  UI_COLOR_ACCENT
#define COLOR_TEXT UI_COLOR_DEFAULT
#define BUTTONS_Y  206

typedef enum { BUTTON_NONE, BUTTON_PREV, BUTTON_MODE, BUTTON_NEXT } button_id_t;

typedef struct {
	int track, seconds, mode, pressed;
} panel_t;

static uint16_t backdrop;
static bool loaded;
static panel_t shown;
static int pressed;

static const char *artist(int track) {
	switch (track) {
	case 8:  return "LEFTFIELD";
	case 9:  return "THE CHEMICAL BROTHERS";
	case 10: return "ORBITAL";
	default: return "COLD STORAGE";
	}
}

void rgds_music_load(void) {
	backdrop = image_get_texture("wipeout/textures/wipeout1.tim");
	loaded = true;
	shown.track = -1;
}


// Taps ----------------------------------------------------------------------------

static button_id_t button_at(int x, int y) {
	if (y < BUTTONS_Y - 56) {
		return BUTTON_NONE;
	}
	return x < 110 ? BUTTON_PREV : x < 210 ? BUTTON_MODE : BUTTON_NEXT;
}

static int step(int track, int dir) {
	for (int i = 0; i < NUM_MUSIC_TRACKS; i++) {
		track = (track + dir + NUM_MUSIC_TRACKS) % NUM_MUSIC_TRACKS;
		if (sfx_music_exists(track)) {
			break;
		}
	}
	return track;
}

// Each frame: whether the screen is touched, whether that began now, and where.
void rgds_music_touch(bool held, bool down, int x, int y) {
	sfx_music_info_t info = sfx_music_info();
	if (!loaded || info.mode == SFX_MUSIC_PAUSED) {
		return;
	}
	if (!held) {
		pressed = BUTTON_NONE;
	}
	if (!down) {
		return;
	}
	pressed = button_at(x, y);
	if (pressed == BUTTON_NONE) {
		return;
	}
	sfx_play(SFX_MENU_SELECT);
	if (pressed == BUTTON_MODE) {
		sfx_music_mode(info.mode == SFX_MUSIC_LOOP ? SFX_MUSIC_RANDOM : SFX_MUSIC_LOOP);
	}
	else {
		sfx_music_play(step(info.track, pressed == BUTTON_PREV ? -1 : 1));
	}
}


// Drawing -------------------------------------------------------------------------

static void panel_draw(const panel_t *p) {
	render_push_2d(vec2i(0, 0), vec2i(320, 240), rgba(128, 128, 128, 255), backdrop);
	if (p->mode == SFX_MUSIC_PAUSED) {
		return;
	}

	// which one of how many, as the lap counter
	int number = 0, count = 0;
	for (int i = 0; i < NUM_MUSIC_TRACKS; i++) {
		if (sfx_music_exists(i)) {
			count++;
			number += i <= p->track;
		}
	}
	ui_draw_text("TRACK", vec2i(15, 10), UI_SIZE_8, COLOR_LIT);
	int x = 13;
	ui_draw_number(number, vec2i(x, 21), UI_SIZE_16, COLOR_TEXT);
	x += ui_number_width(number, UI_SIZE_16);
	ui_draw_text("OF", vec2i(x, 29), UI_SIZE_8, COLOR_LIT);
	x += ui_text_width("OF", UI_SIZE_8);
	ui_draw_number(count, vec2i(x, 21), UI_SIZE_16, COLOR_TEXT);

	// how long it has played, as the lap time (e is the font's colon)
	int min = p->seconds / 60, sec = p->seconds % 60;
	char time[6] = {'0' + min / 10 % 10, '0' + min % 10, 'e', '0' + sec / 10, '0' + sec % 10, 0};
	ui_draw_text("TIME", vec2i(305 - ui_text_width("TIME", UI_SIZE_8), 10), UI_SIZE_8, COLOR_LIT);
	ui_draw_text(time, vec2i(306 - ui_text_width(time, UI_SIZE_16), 21), UI_SIZE_16, COLOR_TEXT);

	const char *name = def.music[p->track].name;
	ui_draw_text_centered(name, vec2i(160, 100), UI_SIZE_16, COLOR_TEXT);
	ui_draw_text_centered(artist(p->track), vec2i(160, 123), UI_SIZE_8, COLOR_LIT);

	rgba_t prev = p->pressed == BUTTON_PREV ? COLOR_LIT : COLOR_TEXT;
	rgba_t mode = p->pressed == BUTTON_MODE ? COLOR_LIT : COLOR_TEXT;
	rgba_t next = p->pressed == BUTTON_NEXT ? COLOR_LIT : COLOR_TEXT;
	ui_draw_text("PREV", vec2i(15, BUTTONS_Y), UI_SIZE_12, prev);
	ui_draw_text_centered(p->mode == SFX_MUSIC_LOOP ? "REPEAT" : p->mode == SFX_MUSIC_RANDOM ? "RANDOM" : "IN ORDER",
	                      vec2i(160, BUTTONS_Y), UI_SIZE_12, mode);
	ui_draw_text("NEXT", vec2i(305 - ui_text_width("NEXT", UI_SIZE_12), BUTTONS_Y), UI_SIZE_12, next);
}

// Called at a frame's end. Drawn only when something on it changed (the clock: once a second); true when it was.
bool rgds_music_frame(void) {
	if (!loaded || !rgds_bottom_ready()) {
		return false;
	}
	sfx_music_info_t info = sfx_music_info();
	panel_t now = {info.track, info.seconds, info.mode, pressed};
	if (now.mode == SFX_MUSIC_PAUSED) {
		now.seconds = 0;
	}
	if (memcmp(&now, &shown, sizeof(now)) == 0) {
		return false;
	}
	int scale = ui_get_scale();
	ui_set_scale(1);
	vec2i_t size;
	render_rgds_bottom_begin(rgds_bottom_framebuffer(&size), size);
	panel_draw(&now);
	render_rgds_bottom_end();
	rgds_bottom_show();
	ui_set_scale(scale);
	shown = now;
	return true;
}
