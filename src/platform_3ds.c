// wipEout rewrite, Nintendo 3DS platform layer (libctru), modelled on platform_sdl.c / platform_null.c.
//
// Assets:   sdmc:/3ds/wipeout/...   (the game's paths all start with "wipeout/")
// Userdata: sdmc:/3ds/wipeout/save/
// Audio:    NDSP, 44.1 kHz stereo, refilled from the game's float mixer on a thread of its own.
// Input:    the 3DS buttons by their labels (A thrust/confirm, B back, X fire, Y view, L/R air brakes),
//           the Circle Pad as an analog D-pad, the C-Stick as the right stick.

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "platform.h"
#include "input.h"
#include "system.h"
#include "utils.h"
#include "mem.h"
#include "render.h"
#include "wipeout/game.h"
#include "wipeout/sfx.h"
#include "n3ds/n3ds.h"


void weapon_fire_shield(ship_t *ship);   /* wipeout/weapon.c: the harness's "shield" */

#define PATH_ASSETS "sdmc:/3ds/"
#define PATH_USERDATA "sdmc:/3ds/wipeout/save/"

#define AUDIO_RATE 44100
#define AUDIO_FRAMES 1024          // stereo frames per wave buffer
#define AUDIO_BUFFERS 4

static bool wants_to_exit = false;
static __thread char temp_path[512];   // (the game and the audio thread both open files)

static void (*audio_callback)(float *buffer, uint32_t len) = NULL;
static bool test_on;
static FILE *test_audio;          // test runs: the first 20 s of the mix, raw s16 stereo
static uint32_t test_audio_frames;
static RecursiveLock audio_lock;   // (the mixer itself starts the next track)
static volatile int music_request = -1;
static ndspWaveBuf wave_bufs[AUDIO_BUFFERS];
static int16_t *audio_pcm;
static float audio_float[AUDIO_FRAMES * 2];
static Thread audio_thread;
static volatile bool audio_running;
static LightEvent audio_event;

void platform_exit(void) {
	wants_to_exit = true;
}

vec2i_t platform_screen_size(void) {
	return vec2i(400, 240);
}

double platform_now(void) {
	return (double)svcGetSystemTick() / (double)SYSCLOCK_ARM11;
}

bool platform_get_fullscreen(void) {
	return true;
}

void platform_set_fullscreen(bool fullscreen) {
	(void)fullscreen;
}

void platform_set_audio_mix_cb(void (*cb)(float *buffer, uint32_t len)) {
	RecursiveLock_Lock(&audio_lock);
	audio_callback = cb;
	RecursiveLock_Unlock(&audio_lock);
}

void n3ds_audio_lock(void) {
	RecursiveLock_Lock(&audio_lock);
}

void n3ds_audio_unlock(void) {
	RecursiveLock_Unlock(&audio_lock);
}

void n3ds_music_request(int track) {
	music_request = track;
}

bool platform_asset_exists(const char *name) {
	snprintf(temp_path, sizeof(temp_path), "%s%s", PATH_ASSETS, name);
	return file_exists(temp_path);
}

FILE *platform_open_asset(const char *name, const char *mode) {
	snprintf(temp_path, sizeof(temp_path), "%s%s", PATH_ASSETS, name);
	return fopen(temp_path, mode);
}

uint8_t *platform_load_asset(const char *name, uint32_t *bytes_read) {
	snprintf(temp_path, sizeof(temp_path), "%s%s", PATH_ASSETS, name);
	return file_load(temp_path, bytes_read);
}

uint8_t *platform_load_userdata(const char *name, uint32_t *bytes_read) {
	snprintf(temp_path, sizeof(temp_path), "%s%s", PATH_USERDATA, name);
	if (!file_exists(temp_path)) {
		*bytes_read = 0;
		return NULL;
	}
	return file_load(temp_path, bytes_read);
}

uint32_t platform_store_userdata(const char *name, void *bytes, int32_t len) {
	snprintf(temp_path, sizeof(temp_path), "%s%s", PATH_USERDATA, name);
	return file_store(temp_path, bytes, len);
}


// Audio -------------------------------------------------------------------------

static void audio_fill(ndspWaveBuf *wb) {
	int16_t *pcm = (int16_t *)wb->data_pcm16;
	RecursiveLock_Lock(&audio_lock);
	if (audio_callback) {
		int track = music_request;
		if (track >= 0) {
			music_request = -1;
			sfx_music_play(track);
		}
		audio_callback(audio_float, AUDIO_FRAMES * 2);
		for (int i = 0; i < AUDIO_FRAMES * 2; i++) {
			float s = audio_float[i] * 32767.0f;
			pcm[i] = s > 32767.0f ? 32767 : s < -32768.0f ? -32768 : (int16_t)s;
		}
	}
	else {
		memset(pcm, 0, AUDIO_FRAMES * 4);
	}
	RecursiveLock_Unlock(&audio_lock);
	if (test_audio && test_audio_frames < AUDIO_RATE * 20) {
		fwrite(pcm, 4, AUDIO_FRAMES, test_audio);
		test_audio_frames += AUDIO_FRAMES;
	}
	DSP_FlushDataCache(pcm, AUDIO_FRAMES * 4);
	ndspChnWaveBufAdd(0, wb);
}

static void audio_frame_cb(void *data) {
	(void)data;
	LightEvent_Signal(&audio_event);
}

static void audio_thread_main(void *arg) {
	(void)arg;
	while (audio_running) {
		for (int i = 0; i < AUDIO_BUFFERS; i++) {
			if (wave_bufs[i].status == NDSP_WBUF_DONE || wave_bufs[i].status == NDSP_WBUF_FREE) {
				audio_fill(&wave_bufs[i]);
			}
		}
		LightEvent_Wait(&audio_event);
	}
}

static bool audio_init(void) {
	RecursiveLock_Init(&audio_lock);
	if (R_FAILED(ndspInit())) {
		printf("ndspInit failed (is /3ds/dspfirm.cdc there?): no sound\n");
		return false;
	}
	ndspSetOutputMode(NDSP_OUTPUT_STEREO);
	ndspChnReset(0);
	ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
	ndspChnSetRate(0, AUDIO_RATE);
	ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
	float mix[12] = {1.0f, 1.0f};
	ndspChnSetMix(0, mix);

	audio_pcm = linearAlloc(AUDIO_BUFFERS * AUDIO_FRAMES * 4);
	memset(wave_bufs, 0, sizeof(wave_bufs));
	for (int i = 0; i < AUDIO_BUFFERS; i++) {
		wave_bufs[i].data_pcm16 = audio_pcm + i * AUDIO_FRAMES * 2;
		wave_bufs[i].nsamples = AUDIO_FRAMES;
		wave_bufs[i].status = NDSP_WBUF_FREE;
	}

	LightEvent_Init(&audio_event, RESET_ONESHOT);
	ndspSetCallback(audio_frame_cb, NULL);
	audio_running = true;

	// A core of its own on the New 3DS (core 2); otherwise the app core, above the game's priority.
	s32 prio = 0x30;
	svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
	bool is_new = false;
	APT_CheckNew3DS(&is_new);
	audio_thread = threadCreate(audio_thread_main, NULL, 32 * 1024, prio - 1, is_new ? 2 : 0, false);
	return true;
}

static void audio_cleanup(void) {
	if (!audio_pcm) {
		return;
	}
	audio_running = false;
	LightEvent_Signal(&audio_event);
	threadJoin(audio_thread, U64_MAX);
	threadFree(audio_thread);
	ndspChnWaveBufClear(0);
	ndspExit();
	linearFree(audio_pcm);
}


// Input -------------------------------------------------------------------------

static float axis(int v) {
	// Circle Pad / C-Stick report about -156..156; a small dead zone.
	float f = (float)v / 150.0f;
	if (f > -0.15f && f < 0.15f) {
		return 0;
	}
	return f > 1.0f ? 1.0f : f < -1.0f ? -1.0f : f;
}

static u32 test_keys(void);
static void test_touch(touchPosition *t, bool *held, bool *down);

static void input_update(void) {
	hidScanInput();
	touchPosition touch;
	hidTouchRead(&touch);
	bool touch_held = hidKeysHeld() & KEY_TOUCH, touch_down = hidKeysDown() & KEY_TOUCH;
	if (test_on) {
		test_touch(&touch, &touch_held, &touch_down);
	}
	n3ds_music_touch(touch_held, touch_down, touch.px, touch.py);
	u32 held = hidKeysHeld();
	if (test_on) {
		held |= test_keys();
	}

	static const struct { u32 key; button_t button; } map[] = {
		{KEY_A, INPUT_GAMEPAD_A}, {KEY_B, INPUT_GAMEPAD_B}, {KEY_X, INPUT_GAMEPAD_X}, {KEY_Y, INPUT_GAMEPAD_Y},
		{KEY_L, INPUT_GAMEPAD_L_SHOULDER}, {KEY_R, INPUT_GAMEPAD_R_SHOULDER},
		{KEY_ZL, INPUT_GAMEPAD_L_TRIGGER}, {KEY_ZR, INPUT_GAMEPAD_R_TRIGGER},
		{KEY_START, INPUT_GAMEPAD_START}, {KEY_SELECT, INPUT_GAMEPAD_SELECT},
	};
	for (int i = 0; i < (int)(sizeof(map) / sizeof(map[0])); i++) {
		input_set_button_state(map[i].button, (held & map[i].key) ? 1.0f : 0.0f);
	}

	circlePosition cp, cs;
	hidCircleRead(&cp);
	hidCstickRead(&cs);
	float lx = axis(cp.dx), ly = axis(cp.dy);
	float rx = axis(cs.dx), ry = axis(cs.dy);

	// D-pad digital, Circle Pad analog, on the same buttons (the game steers and navigates with the D-pad)
	float left  = max((held & KEY_DLEFT)  ? 1.0f : 0.0f, -min(lx, 0.0f));
	float right = max((held & KEY_DRIGHT) ? 1.0f : 0.0f,  max(lx, 0.0f));
	float up    = max((held & KEY_DUP)    ? 1.0f : 0.0f,  max(ly, 0.0f));
	float down  = max((held & KEY_DDOWN)  ? 1.0f : 0.0f, -min(ly, 0.0f));
	input_set_button_state(INPUT_GAMEPAD_DPAD_LEFT, left);
	input_set_button_state(INPUT_GAMEPAD_DPAD_RIGHT, right);
	input_set_button_state(INPUT_GAMEPAD_DPAD_UP, up);
	input_set_button_state(INPUT_GAMEPAD_DPAD_DOWN, down);

	input_set_button_state(INPUT_GAMEPAD_R_STICK_LEFT, -min(rx, 0.0f));
	input_set_button_state(INPUT_GAMEPAD_R_STICK_RIGHT, max(rx, 0.0f));
	input_set_button_state(INPUT_GAMEPAD_R_STICK_UP, max(ry, 0.0f));
	input_set_button_state(INPUT_GAMEPAD_R_STICK_DOWN, -min(ry, 0.0f));
}


// Test harness ------------------------------------------------------------------
// Only when sdmc:/3ds/wipeout/test/script.txt exists. Lines: "<frame> <BUTTON> <frames held>", "<frame> shot",
// "<frame> quit". Buttons: A B X Y L R ZL ZR START SELECT UP DOWN LEFT RIGHT. Screenshots of the top screen go to
// test/shot_<frame>.ppm; test/log.txt gets frame-time statistics every 60 frames.

#define TEST_DIR "sdmc:/3ds/wipeout/test/"
#define TEST_EVENTS_MAX 512

typedef struct { uint32_t frame, hold; u32 key; int kind; } test_event_t;   // kind 0 key, 1 shot, 2 quit
static test_event_t test_events[TEST_EVENTS_MAX];
static int test_events_len;
static bool test_on;
static uint32_t test_frame;
static FILE *test_log;
static bool test_script;          // a script runs (else test/profile: timings only, played by hand)
static char log_text[64 * 1024];  // lines wait here; the writer thread alone touches the SD card
static size_t log_len;
static LightLock log_lock;
static int log_late;
static float log_gpu_max;
float C3D_GetDrawingTime(void);
static double test_last, test_sum, test_max;

static void log_flush(void) {
	static char out[sizeof(log_text)];
	LightLock_Lock(&log_lock);
	size_t n = log_len;
	memcpy(out, log_text, n);
	log_len = 0;
	LightLock_Unlock(&log_lock);
	if (n && test_log) {
		fwrite(out, 1, n, test_log);
		fflush(test_log);
	}
}

static void log_thread_main(void *arg) {
	(void)arg;
	for (;;) {
		svcSleepThread(1000000000LL);
		log_flush();
	}
}

static void log_line(const char *text, size_t n) {
	LightLock_Lock(&log_lock);
	if (log_len + n <= sizeof(log_text)) {
		memcpy(log_text + log_len, text, n);
		log_len += n;
	}
	LightLock_Unlock(&log_lock);
}

static void log_start(void) {
	LightLock_Init(&log_lock);
	test_log = fopen(TEST_DIR "log.txt", "w");
	test_on = true;
	test_last = platform_now();
	if (!test_script && !threadCreate(log_thread_main, NULL, 16 * 1024, 0x3F, 2, true)) {
		threadCreate(log_thread_main, NULL, 16 * 1024, 0x3F, 0, true);
	}
}

static void test_init(void) {
	FILE *f = fopen(TEST_DIR "script.txt", "r");
	if (!f) {
		if (file_exists(TEST_DIR "profile")) {
			log_start();
		}
		return;
	}
	test_script = true;
	static const struct { const char *name; u32 key; } names[] = {
		{"A", KEY_A}, {"B", KEY_B}, {"X", KEY_X}, {"Y", KEY_Y}, {"L", KEY_L}, {"R", KEY_R}, {"ZL", KEY_ZL},
		{"ZR", KEY_ZR}, {"START", KEY_START}, {"SELECT", KEY_SELECT}, {"UP", KEY_DUP}, {"DOWN", KEY_DDOWN},
		{"LEFT", KEY_DLEFT}, {"RIGHT", KEY_DRIGHT},
	};
	char line[128], word[32];
	test_audio = fopen(TEST_DIR "audio.raw", "wb");   // scripted runs only, never a profile on the console
	while (fgets(line, sizeof(line), f) && test_events_len < TEST_EVENTS_MAX) {
		unsigned frame = 0, hold = 1;
		int n = sscanf(line, "%u %31s %u", &frame, word, &hold);
		if (n < 2 || line[0] == '#') {
			continue;
		}
		test_event_t *e = &test_events[test_events_len];
		*e = (test_event_t){frame, hold, 0, -1};
		if (!strcmp(word, "shot")) e->kind = 1;
		else if (!strcmp(word, "quit")) e->kind = 2;
		else if (!strcmp(word, "shield")) e->kind = 3;
		else if (!strcmp(word, "filter")) e->kind = 4;
		else if (!strcmp(word, "smooth")) e->kind = 5;
		else if (!strcmp(word, "slider")) e->kind = 6;   // up / down
		else if (!strncmp(word, "TOUCH:", 6)) {
			unsigned x, y;
			if (sscanf(word + 6, "%u,%u", &x, &y) == 2) { e->kind = 7; e->key = x << 16 | y; }
		}
		else {
			for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
				if (!strcmp(word, names[i].name)) { e->kind = 0; e->key = names[i].key; }
			}
		}
		if (e->kind >= 0) {
			test_events_len++;
		}
	}
	fclose(f);
	log_start();
}

static u32 test_keys(void) {
	u32 keys = 0;
	for (int i = 0; i < test_events_len; i++) {
		test_event_t *e = &test_events[i];
		if (e->kind == 0 && test_frame >= e->frame && test_frame < e->frame + e->hold) {
			keys |= e->key;
		}
	}
	return keys;
}

static void test_touch(touchPosition *t, bool *held, bool *down) {
	for (int i = 0; i < test_events_len; i++) {
		test_event_t *e = &test_events[i];
		if (e->kind == 7 && test_frame >= e->frame && test_frame < e->frame + e->hold) {
			t->px = e->key >> 16;
			t->py = e->key & 0xFFFF;
			*held = true;
			*down = test_frame == e->frame;
		}
	}
}

// The bottom framebuffer being shown (the one not drawn next).
static void test_screenshot_bottom(void) {
	u16 w, h;
	gfxScreenSwapBuffers(GFX_BOTTOM, false);
	u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
	gfxScreenSwapBuffers(GFX_BOTTOM, false);
	char name[96];
	snprintf(name, sizeof(name), TEST_DIR "shot_%05lu_b.ppm", (unsigned long)test_frame);
	FILE *f = fopen(name, "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n320 240\n255\n");
	static u8 row[320 * 3];
	for (int y = 0; y < 240; y++) {
		for (int x = 0; x < 320; x++) {
			u8 *p = fb + (x * 240 + (239 - y)) * 3;
			row[x * 3 + 0] = p[2];
			row[x * 3 + 1] = p[1];
			row[x * 3 + 2] = p[0];
		}
		fwrite(row, 1, sizeof(row), f);
	}
	fclose(f);
}

static void test_screenshot_eye(gfx3dSide_t side) {
	u16 fw, fh;
	u8 *fb = gfxGetFramebuffer(GFX_TOP, side, &fw, &fh);   // 240 x 400, rotated, BGR
	char name[96];
	snprintf(name, sizeof(name), TEST_DIR "shot_%05lu%s.ppm", (unsigned long)test_frame, side == GFX_RIGHT ? "_r" : "");
	FILE *f = fopen(name, "wb");
	if (!f) {
		return;
	}
	int width = gfxIsWide() ? 800 : 400;
	fprintf(f, "P6\n%d 240\n255\n", width);
	static u8 row[800 * 3];
	for (int y = 0; y < 240; y++) {
		for (int x = 0; x < width; x++) {
			u8 *p = fb + (x * 240 + (239 - y)) * 3;
			row[x * 3 + 0] = p[2];
			row[x * 3 + 1] = p[1];
			row[x * 3 + 2] = p[0];
		}
		fwrite(row, 1, width * 3, f);
	}
	fclose(f);
}

static void test_screenshot(void) {
	test_screenshot_bottom();
	test_screenshot_eye(GFX_LEFT);
	char name[96];
	snprintf(name, sizeof(name), TEST_DIR "shot_%05lu_full.ppm", (unsigned long)test_frame);
	render_3ds_dump(name);
	if (gfxIs3D()) {
		test_screenshot_eye(GFX_RIGHT);
	}
}

static void test_after_frame(void) {
	double now = platform_now();
	double dt = now - test_last;
	test_last = now;
	test_sum += dt;
	test_max = max(test_max, dt);
	log_late += dt > 0.020;
	log_gpu_max = max(log_gpu_max, C3D_GetDrawingTime());
	test_frame++;
	if (test_log && test_frame % 60 == 0) {
		const render_stats_t *s = render_frame_get_stats();
		char line[448];
		int n = snprintf(line, sizeof(line), "frame %lu: avg %.1f ms, max %.1f ms, late %d, tris %lu, draws %lu, gpu max %.1f ms; ",
		        (unsigned long)test_frame, test_sum / 60 * 1000, test_max * 1000, log_late, (unsigned long)s->num_tris,
		        (unsigned long)s->num_draw_calls, log_gpu_max);
		n += render_3ds_describe(line + n, sizeof(line) - n - 2);
		line[n++] = '\n';
		log_line(line, n);
		if (test_script) {
			log_flush();
		}
		log_late = 0;
		log_gpu_max = 0;
		test_sum = test_max = 0;
	}
	for (int i = 0; i < test_events_len; i++) {
		if (test_events[i].frame == test_frame) {
			if (test_events[i].kind == 1) test_screenshot();
			if (test_events[i].kind == 3) weapon_fire_shield(&g.ships[g.pilot]);
			if (test_events[i].kind == 4) n3ds_filter = !n3ds_filter;
			if (test_events[i].kind == 6) n3ds_test_slider = n3ds_test_slider > 0 ? 0 : 1;
			if (test_events[i].kind == 5) n3ds_smooth = !n3ds_smooth;
			if (test_events[i].kind == 2) { FILE *d = fopen(TEST_DIR "done", "w"); if (d) fclose(d); wants_to_exit = true; }
		}
	}
}


// Main --------------------------------------------------------------------------

int main(int argc, char *argv[]) {
	(void)argc; (void)argv;

	osSetSpeedupEnable(true);
	gfxInitDefault();
	gfxSet3D(false);
	for (int i = 0; i < 2; i++) {   // black until the music panel is there
		u16 w, h;
		u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &w, &h);
		memset(fb, 0, w * h * 3);
		gfxFlushBuffers();
		gfxScreenSwapBuffers(GFX_BOTTOM, false);
		gspWaitForVBlank();
	}

	// 800 columns: every model but the old 2DS (3). Smoothing starts off on the slower old models.
	u8 model = 0;
	cfguInit();
	CFGU_GetSystemModel(&model);
	cfguExit();
	n3ds_wide_ok = model != 3;
	bool is_new = false;
	APT_CheckNew3DS(&is_new);
	n3ds_smooth = is_new;

	mkdir("sdmc:/3ds/wipeout", 0777);
	mkdir(PATH_USERDATA, 0777);

	if (!file_exists(PATH_ASSETS "wipeout/common/allsh.prm")) {
		consoleInit(GFX_BOTTOM, NULL);
		printf("wipEout rewrite for 3DS\n\nGame data not found.\n\nPut the disc's WIPEOUT folder at\nsdmc:/3ds/wipeout/ (lower case).\n\n"
		       "Press START to exit.\n");
		while (aptMainLoop()) {
			hidScanInput();
			if (hidKeysDown() & KEY_START) {
				break;
			}
			gspWaitForVBlank();
		}
		gfxExit();
		return 0;
	}

	test_init();
	audio_init();
	system_init();

	while (aptMainLoop() && !wants_to_exit) {
		input_update();
		system_update();
		if (test_on) {
			test_after_frame();
		}
	}
	audio_cleanup();
	if (test_audio) {
		fclose(test_audio);
	}
	system_cleanup();
	if (test_log) {
		log_flush();
	}
	gfxExit();
	return 0;
}
