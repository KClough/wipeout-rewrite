// RG DS Plus (BananaOS, KMS + OpenGL ES 3, SDL 3): the game on the top screen, the music on the bottom one, as on
// the 3DS. Based on platform_sdl.c. The bottom panel is driven directly (KMS) on SDL's own DRM device, as in the
// WipEout XL port for this handheld: three dumb buffers, each imported into EGL as a renderbuffer, drawn by the GPU
// (render_gl.c's bottom hooks) only when the page changes, and flipped onto the panel's CRTC after the top's next
// swap. Touches come from the touch screen's evdev node.
//
// WIPEOUT_DISPLAY: the top screen's name (DSI-2). WIPEOUT_BOTTOM_DISPLAY: the bottom one's (DSI-1); unset: one
// screen. WIPEOUT_TOUCH_DEVICE / WIPEOUT_TOUCH_ORIENT ("swap" "flipx" "flipy"): where taps come from.
// WIPEOUT_QUIT_COMBO: Select+Start held half a second quits. WIPEOUT_STATS: pictures a second in the log.

#define _GNU_SOURCE
#include <SDL3/SDL.h>
#include <SDL3/SDL_egl.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <drm/drm_fourcc.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include "platform.h"
#include "input.h"
#include "system.h"
#include "utils.h"
#include "mem.h"
#include "rgds/rgds.h"

static uint64_t perf_freq = 0;
static bool wants_to_exit = false;
static SDL_Window *window;
static SDL_GLContext platform_gl;
static SDL_AudioStream *audio_stream;
static SDL_Gamepad *gamepad;
static void (*audio_callback)(float *buffer, uint32_t len) = NULL;
static char *path_assets = "";
static char *path_userdata = "";
static char *temp_path = NULL;

static const uint8_t gamepad_map[SDL_GAMEPAD_BUTTON_COUNT] = {
	[SDL_GAMEPAD_BUTTON_SOUTH] = INPUT_GAMEPAD_A,
	[SDL_GAMEPAD_BUTTON_EAST] = INPUT_GAMEPAD_B,
	[SDL_GAMEPAD_BUTTON_WEST] = INPUT_GAMEPAD_X,
	[SDL_GAMEPAD_BUTTON_NORTH] = INPUT_GAMEPAD_Y,
	[SDL_GAMEPAD_BUTTON_BACK] = INPUT_GAMEPAD_SELECT,
	[SDL_GAMEPAD_BUTTON_GUIDE] = INPUT_GAMEPAD_HOME,
	[SDL_GAMEPAD_BUTTON_START] = INPUT_GAMEPAD_START,
	[SDL_GAMEPAD_BUTTON_LEFT_STICK] = INPUT_GAMEPAD_L_STICK_PRESS,
	[SDL_GAMEPAD_BUTTON_RIGHT_STICK] = INPUT_GAMEPAD_R_STICK_PRESS,
	[SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = INPUT_GAMEPAD_L_SHOULDER,
	[SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = INPUT_GAMEPAD_R_SHOULDER,
	[SDL_GAMEPAD_BUTTON_DPAD_UP] = INPUT_GAMEPAD_DPAD_UP,
	[SDL_GAMEPAD_BUTTON_DPAD_DOWN] = INPUT_GAMEPAD_DPAD_DOWN,
	[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = INPUT_GAMEPAD_DPAD_LEFT,
	[SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = INPUT_GAMEPAD_DPAD_RIGHT,
};

static const uint8_t axis_map[SDL_GAMEPAD_AXIS_COUNT] = {
	[SDL_GAMEPAD_AXIS_LEFTX] = INPUT_GAMEPAD_L_STICK_LEFT,
	[SDL_GAMEPAD_AXIS_LEFTY] = INPUT_GAMEPAD_L_STICK_UP,
	[SDL_GAMEPAD_AXIS_RIGHTX] = INPUT_GAMEPAD_R_STICK_LEFT,
	[SDL_GAMEPAD_AXIS_RIGHTY] = INPUT_GAMEPAD_R_STICK_UP,
	[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = INPUT_GAMEPAD_L_TRIGGER,
	[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = INPUT_GAMEPAD_R_TRIGGER,
};


// The bottom screen -----------------------------------------------------------------------------------------------

#define BOTTOM_BUFFERS 3
static struct {
	int fd;
	uint32_t crtc, connector, width, height;
	struct drm_mode_modeinfo mode;
	struct {
		uint32_t handle, pitch, fb;
		int prime;
		EGLImageKHR image;
		GLuint renderbuffer, framebuffer;
	} buf[BOTTOM_BUFFERS];
	int next, shown, pending, mode_set, open;
} bottom = {.fd = -1, .shown = -1, .pending = -1};

static int drm_ioctl(int fd, unsigned long request, void *arg) {
	int r;
	do r = ioctl(fd, request, arg); while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r;
}

// The connector named (DSI-1: type DSI, its first), its CRTC (bound now, or a free one), its preferred mode.
static int bottom_find_output(const char *name) {
	static const char *types[] = {"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO", "LVDS",
	                              "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual", "DSI", "DPI"};
	struct drm_mode_card_res res = {0};
	uint32_t connectors[16], crtcs[8], encoders[16];
	uint32_t used_crtcs = 0;
	int found = -1;

	if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) return 0;
	if (res.count_connectors > 16 || res.count_crtcs > 8 || res.count_encoders > 16) return 0;
	res.connector_id_ptr = (uintptr_t)connectors;
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.encoder_id_ptr = (uintptr_t)encoders;
	res.count_fbs = 0;
	if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) return 0;
	for (uint32_t i = 0; i < res.count_connectors; i++) {
		struct drm_mode_get_connector c = {.connector_id = connectors[i]};
		char cname[32];
		if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c)) continue;
		SDL_snprintf(cname, sizeof(cname), "%s-%u", c.connector_type < SDL_arraysize(types) ? types[c.connector_type] : "?",
		             c.connector_type_id);
		if (c.encoder_id) {
			struct drm_mode_get_encoder e = {.encoder_id = c.encoder_id};
			if (!drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETENCODER, &e) && e.crtc_id) {
				for (uint32_t k = 0; k < res.count_crtcs; k++)
					if (crtcs[k] == e.crtc_id && SDL_strcmp(cname, name)) used_crtcs |= 1u << k;
			}
		}
		if (SDL_strcmp(cname, name)) continue;
		struct drm_mode_modeinfo modes[8];
		uint32_t encs[8];
		if (c.count_modes == 0 || c.count_modes > 8 || c.count_encoders > 8) continue;
		c.modes_ptr = (uintptr_t)modes; c.encoders_ptr = (uintptr_t)encs;
		c.count_props = 0; c.props_ptr = c.prop_values_ptr = 0;
		if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.connection != 1) continue;
		bottom.connector = c.connector_id;
		bottom.mode = modes[0];
		for (uint32_t m = 0; m < c.count_modes; m++)
			if (modes[m].type & DRM_MODE_TYPE_PREFERRED) bottom.mode = modes[m];
		bottom.width = bottom.mode.hdisplay; bottom.height = bottom.mode.vdisplay;
		for (uint32_t k = 0; k < c.count_encoders && !bottom.crtc; k++) {
			struct drm_mode_get_encoder e = {.encoder_id = encs[k]};
			if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETENCODER, &e)) continue;
			if (c.encoder_id == encs[k] && e.crtc_id) { bottom.crtc = e.crtc_id; break; }
		}
		found = (int)i;
		if (!bottom.crtc) {
			for (uint32_t k = 0; k < c.count_encoders && !bottom.crtc; k++) {
				struct drm_mode_get_encoder e = {.encoder_id = encs[k]};
				if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_GETENCODER, &e)) continue;
				for (uint32_t j = 0; j < res.count_crtcs; j++)
					if ((e.possible_crtcs & (1u << j)) && !(used_crtcs & (1u << j))) { bottom.crtc = crtcs[j]; break; }
			}
		}
	}
	return found >= 0 && bottom.crtc;
}

static int bottom_buffers(void) {
	PFNEGLCREATEIMAGEKHRPROC create_image = (PFNEGLCREATEIMAGEKHRPROC)SDL_EGL_GetProcAddress("eglCreateImageKHR");
	PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC storage =
		(PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC)SDL_GL_GetProcAddress("glEGLImageTargetRenderbufferStorageOES");
	EGLDisplay display = SDL_EGL_GetCurrentDisplay();

	if (!create_image || !storage || !display) {
		SDL_Log("bottom screen: no EGL image import");
		return 0;
	}
	for (int i = 0; i < BOTTOM_BUFFERS; i++) {
		struct drm_mode_create_dumb create = {.width = bottom.width, .height = bottom.height, .bpp = 32};
		struct drm_mode_fb_cmd2 fb = {0};
		struct drm_prime_handle prime = {0};
		if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_CREATE_DUMB, &create)) { SDL_Log("bottom: create_dumb %d", errno); return 0; }
		bottom.buf[i].handle = create.handle;
		bottom.buf[i].pitch = create.pitch;
		fb.width = bottom.width; fb.height = bottom.height; fb.pixel_format = DRM_FORMAT_XRGB8888;
		fb.handles[0] = create.handle; fb.pitches[0] = create.pitch;
		if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_ADDFB2, &fb)) { SDL_Log("bottom: addfb2 %d", errno); return 0; }
		bottom.buf[i].fb = fb.fb_id;
		prime.handle = create.handle; prime.flags = DRM_CLOEXEC | DRM_RDWR;
		if (drm_ioctl(bottom.fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime)) { SDL_Log("bottom: prime %d", errno); return 0; }
		bottom.buf[i].prime = prime.fd;
		struct drm_mode_map_dumb map = {.handle = create.handle};
		if (!drm_ioctl(bottom.fd, DRM_IOCTL_MODE_MAP_DUMB, &map)) {
			void *p = mmap(NULL, create.size, PROT_WRITE, MAP_SHARED, bottom.fd, map.offset);
			if (p != MAP_FAILED) { memset(p, 0, create.size); munmap(p, create.size); }
		}
		EGLint attrs[] = {EGL_WIDTH, (EGLint)bottom.width, EGL_HEIGHT, (EGLint)bottom.height,
		                  EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_XRGB8888, EGL_DMA_BUF_PLANE0_FD_EXT, prime.fd,
		                  EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0, EGL_DMA_BUF_PLANE0_PITCH_EXT, (EGLint)create.pitch, EGL_NONE};
		bottom.buf[i].image = create_image(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
		if (bottom.buf[i].image == EGL_NO_IMAGE_KHR) { SDL_Log("bottom: eglCreateImage failed"); return 0; }
		glGenRenderbuffers(1, &bottom.buf[i].renderbuffer);
		glBindRenderbuffer(GL_RENDERBUFFER, bottom.buf[i].renderbuffer);
		storage(GL_RENDERBUFFER, bottom.buf[i].image);
		glGenFramebuffers(1, &bottom.buf[i].framebuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, bottom.buf[i].framebuffer);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, bottom.buf[i].renderbuffer);
		GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		if (status != GL_FRAMEBUFFER_COMPLETE) { SDL_Log("bottom: framebuffer 0x%x", status); return 0; }
	}
	return 1;
}

static void bottom_open(void) {
	const char *name = SDL_getenv("WIPEOUT_BOTTOM_DISPLAY");
	if (!name || !*name) return;
	bottom.fd = (int)SDL_GetNumberProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_KMSDRM_DRM_FD_NUMBER, -1);
	if (bottom.fd < 0) { SDL_Log("bottom screen: no DRM device (not KMSDRM?)"); return; }
	if (!bottom_find_output(name)) { SDL_Log("bottom screen: %s not found", name); return; }
	if (!bottom_buffers()) return;
	bottom.open = 1;
	SDL_Log("bottom screen: %s, CRTC %u, %ux%u", name, bottom.crtc, bottom.width, bottom.height);
}

bool rgds_bottom_ready(void) {
	return bottom.open && bottom.pending < 0;
}

unsigned int rgds_bottom_framebuffer(vec2i_t *size) {
	*size = vec2i(bottom.width, bottom.height);
	return bottom.buf[bottom.next].framebuffer;
}

// Drawn: put up after the next swap (which sends the drawing to the GPU), then the next buffer is one neither shown
// nor waiting.
void rgds_bottom_show(void) {
	int i;
	bottom.pending = bottom.next;
	for (i = 1; i <= BOTTOM_BUFFERS; i++) {
		int b = (bottom.pending + i) % BOTTOM_BUFFERS;
		if (b != bottom.shown && b != bottom.pending) break;
	}
	bottom.next = (bottom.pending + i) % BOTTOM_BUFFERS;
}

// After each top swap: the waiting picture to the panel at its next refresh (no event: SDL owns the device's
// events; a flip still busy is tried again after the next swap).
static void bottom_commit(void) {
	int i = bottom.pending;
	if (i < 0) return;
	if (!bottom.mode_set) {
		struct drm_mode_crtc crtc = {.crtc_id = bottom.crtc, .fb_id = bottom.buf[i].fb, .mode_valid = 1,
		                             .set_connectors_ptr = (uintptr_t)&bottom.connector, .count_connectors = 1};
		crtc.mode = bottom.mode;
		if (drm_ioctl(bottom.fd, DRM_IOCTL_MODE_SETCRTC, &crtc)) {
			SDL_Log("bottom: setcrtc %d", errno);
			bottom.open = 0;
			return;
		}
		bottom.mode_set = 1;
	}
	else {
		struct drm_mode_crtc_page_flip flip = {.crtc_id = bottom.crtc, .fb_id = bottom.buf[i].fb, .flags = 0};
		if (ioctl(bottom.fd, DRM_IOCTL_MODE_PAGE_FLIP, &flip)) {
			static int logged;
			if (errno != EBUSY && logged++ < 10) SDL_Log("bottom: page flip %d", errno);
			return;
		}
	}
	bottom.shown = i;
	bottom.pending = -1;
}


// The touch screen ------------------------------------------------------------------------------------------------

static int touch_fd = -1, touch_min_x, touch_max_x = 1, touch_min_y, touch_max_y = 1;
static bool touch_swap, touch_flip_x, touch_flip_y;
static int touch_down, touch_x, touch_y, touch_began;

static int touchscreen_at(const char *path) {
	unsigned long abs[(ABS_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {0};
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	struct input_absinfo info;
	if (fd < 0) return -1;
	if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs) < 0 ||
	    !(abs[ABS_MT_POSITION_X / (8 * sizeof(long))] & (1UL << (ABS_MT_POSITION_X % (8 * sizeof(long)))))) {
		close(fd);
		return -1;
	}
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &info) == 0) touch_min_x = info.minimum, touch_max_x = info.maximum;
	if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &info) == 0) touch_min_y = info.minimum, touch_max_y = info.maximum;
	return fd;
}

static void touch_open(void) {
	const char *path = SDL_getenv("WIPEOUT_TOUCH_DEVICE");
	const char *how = SDL_getenv("WIPEOUT_TOUCH_ORIENT");
	if (how) {
		touch_swap = SDL_strstr(how, "swap") != NULL;
		touch_flip_x = SDL_strstr(how, "flipx") != NULL;
		touch_flip_y = SDL_strstr(how, "flipy") != NULL;
	}
	if (path) {
		touch_fd = touchscreen_at(path);
	}
	else {
		DIR *dir = opendir("/dev/input");
		struct dirent *entry;
		char node[300];
		while (dir && touch_fd < 0 && (entry = readdir(dir))) {
			if (SDL_strncmp(entry->d_name, "event", 5)) continue;
			SDL_snprintf(node, sizeof(node), "/dev/input/%s", entry->d_name);
			touch_fd = touchscreen_at(node);
		}
		if (dir) closedir(dir);
	}
	SDL_Log("touch screen: %s (x %d-%d, y %d-%d)", touch_fd >= 0 ? "found" : "none", touch_min_x, touch_max_x,
	        touch_min_y, touch_max_y);
}

// Each frame: the finger, at the panel's 320 x 240.
static void touch_frame(void) {
	struct input_event ev;
	bool began = false;
	if (touch_fd < 0) return;
	while (read(touch_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
		if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_X) touch_x = ev.value;
		else if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_Y) touch_y = ev.value;
		else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
			if (ev.value && !touch_down) touch_began = 1; // (its position may come after: taken at SYN_REPORT)
			touch_down = ev.value;
		}
		else if (ev.type == EV_SYN && ev.code == SYN_REPORT && touch_began) {
			touch_began = 0;
			began = true;
		}
	}
	float fx = (float)(touch_x - touch_min_x) / (float)SDL_max(touch_max_x - touch_min_x, 1);
	float fy = (float)(touch_y - touch_min_y) / (float)SDL_max(touch_max_y - touch_min_y, 1);
	if (touch_swap) { float t = fx; fx = fy; fy = t; }
	if (touch_flip_x) fx = 1 - fx;
	if (touch_flip_y) fy = 1 - fy;
	int x = (int)(fx * 320), y = (int)(fy * 240);
	if (began) {
		SDL_Log("tap %d,%d", x, y);
	}
	rgds_music_touch(touch_down || began, began, x, y);
}


// Events, time, audio, files -----------------------------------------------------------------------------------------

void platform_exit(void) {
	wants_to_exit = true;
}

static SDL_Gamepad *find_gamepad(void) {
	int count = 0;
	SDL_JoystickID *pads = SDL_GetGamepads(&count);
	SDL_Gamepad *found = count > 0 ? SDL_OpenGamepad(pads[0]) : NULL;
	SDL_free(pads);
	return found;
}

// Select+Start held half a second quits (WIPEOUT_QUIT_COMBO).
static void quit_combo(void) {
	static int enabled = -1;
	static uint64_t since;
	if (enabled < 0) {
		enabled = SDL_getenv("WIPEOUT_QUIT_COMBO") != NULL;
	}
	if (!enabled || !gamepad) {
		return;
	}
	bool held = SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_BACK) && SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_START);
	uint64_t now = SDL_GetTicks();
	if (!held) {
		since = 0;
	}
	else if (!since) {
		since = now;
	}
	else if (now - since >= 500) {
		SDL_Log("quit combo");
		wants_to_exit = true;
	}
}

void platform_pump_events(void) {
	SDL_Event ev;
	while (SDL_PollEvent(&ev)) {
		if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) {
			int code = ev.key.scancode;
			float state = ev.type == SDL_EVENT_KEY_DOWN ? 1.0 : 0.0;
			if (code >= SDL_SCANCODE_LCTRL && code <= SDL_SCANCODE_RALT) {
				input_set_button_state(code - SDL_SCANCODE_LCTRL + INPUT_KEY_LCTRL, state);
			}
			else if (code > 0 && code < INPUT_KEY_MAX) {
				input_set_button_state(code, state);
			}
		}
		else if (ev.type == SDL_EVENT_TEXT_INPUT) {
			input_textinput(ev.text.text[0]);
		}
		else if (ev.type == SDL_EVENT_GAMEPAD_ADDED) {
			if (!gamepad) {
				gamepad = SDL_OpenGamepad(ev.gdevice.which);
			}
		}
		else if (ev.type == SDL_EVENT_GAMEPAD_REMOVED) {
			if (gamepad && ev.gdevice.which == SDL_GetGamepadID(gamepad)) {
				SDL_CloseGamepad(gamepad);
				gamepad = find_gamepad();
			}
		}
		else if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
			if (ev.gbutton.button < SDL_GAMEPAD_BUTTON_COUNT) {
				button_t button = gamepad_map[ev.gbutton.button];
				if (button != INPUT_INVALID && button != 0) {
					input_set_button_state(button, ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ? 1.0 : 0.0);
				}
			}
		}
		else if (ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
			float state = (float)ev.gaxis.value / 32767.0;
			if (ev.gaxis.axis < SDL_GAMEPAD_AXIS_COUNT) {
				int code = axis_map[ev.gaxis.axis];
				if (code == INPUT_GAMEPAD_L_TRIGGER || code == INPUT_GAMEPAD_R_TRIGGER) {
					input_set_button_state(code, state);
				}
				else if (state > 0) {
					input_set_button_state(code, 0.0);
					input_set_button_state(code + 1, state);
				}
				else {
					input_set_button_state(code, -state);
					input_set_button_state(code + 1, 0.0);
				}
			}
		}
		else if (ev.type == SDL_EVENT_QUIT) {
			wants_to_exit = true;
		}
		else if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
			system_resize(platform_screen_size());
		}
	}
	quit_combo();
	touch_frame();
}

double platform_now(void) {
	return (double)SDL_GetPerformanceCounter() / (double)perf_freq;
}

bool platform_get_fullscreen(void) {
	return true;
}

void platform_set_fullscreen(bool fullscreen) {
	(void)fullscreen; // (always: the handheld's screen)
}

static void SDLCALL audio_feed(void *userdata, SDL_AudioStream *stream, int additional, int total) {
	static float buffer[4096];
	(void)userdata; (void)total;
	while (additional > 0) {
		int samples = min(additional / (int)sizeof(float), (int)len(buffer)) & ~1;
		if (samples <= 0) {
			break;
		}
		if (audio_callback) {
			audio_callback(buffer, samples);
		}
		else {
			memset(buffer, 0, samples * sizeof(float));
		}
		SDL_PutAudioStreamData(stream, buffer, samples * sizeof(float));
		additional -= samples * sizeof(float);
	}
}

void platform_set_audio_mix_cb(void (*cb)(float *buffer, uint32_t len)) {
	audio_callback = cb;
	if (audio_stream) {
		SDL_ResumeAudioStreamDevice(audio_stream);
	}
}

void rgds_audio_lock(void) {
	if (audio_stream) SDL_LockAudioStream(audio_stream);
}

void rgds_audio_unlock(void) {
	if (audio_stream) SDL_UnlockAudioStream(audio_stream);
}

bool platform_asset_exists(const char *name) {
	char *path = strcat(strcpy(temp_path, path_assets), name);
	return file_exists(path);
}

FILE *platform_open_asset(const char *name, const char *mode) {
	char *path = strcat(strcpy(temp_path, path_assets), name);
	return fopen(path, mode);
}

uint8_t *platform_load_asset(const char *name, uint32_t *bytes_read) {
	char *path = strcat(strcpy(temp_path, path_assets), name);
	return file_load(path, bytes_read);
}

uint8_t *platform_load_userdata(const char *name, uint32_t *bytes_read) {
	char *path = strcat(strcpy(temp_path, path_userdata), name);
	if (!file_exists(path)) {
		*bytes_read = 0;
		return NULL;
	}
	return file_load(path, bytes_read);
}

uint32_t platform_store_userdata(const char *name, void *bytes, int32_t len) {
	char *path = strcat(strcpy(temp_path, path_userdata), name);
	return file_store(path, bytes, len);
}

void platform_video_init(void) {
	platform_gl = SDL_GL_CreateContext(window);
	SDL_GL_MakeCurrent(window, platform_gl);
	SDL_GL_SetSwapInterval(1);
}

void platform_prepare_frame(void) {
	// nothing
}

void platform_video_cleanup(void) {
	SDL_GL_DestroyContext(platform_gl);
}

void platform_end_frame(void) {
	SDL_GL_SwapWindow(window);
}

vec2i_t platform_screen_size(void) {
	int width, height;
	SDL_GetWindowSizeInPixels(window, &width, &height);
	return vec2i(width, height);
}


// Pictures a second, the worst gap and how often the bottom was drawn, every 5 s (WIPEOUT_STATS).
static void stats_frame(bool bottom_drawn) {
	static int enabled = -1, frames, late, drawn;
	static uint64_t start, last, worst;
	if (enabled < 0) {
		enabled = SDL_getenv("WIPEOUT_STATS") != NULL;
	}
	if (!enabled) {
		return;
	}
	uint64_t now = SDL_GetTicksNS();
	if (!start) {
		start = now;
	}
	if (last) {
		uint64_t gap = now - last;
		frames++;
		worst = max(worst, gap);
		late += gap > 20000000;
	}
	drawn += bottom_drawn;
	last = now;
	if (now - start >= 5000000000ull) {
		SDL_Log("stats: %.1f pictures/s, worst %.1f ms, %d over 20 ms, bottom drawn %d", frames * 1e9 / (double)(now - start),
		        worst / 1e6, late, drawn);
		start = now;
		frames = late = drawn = 0;
		worst = 0;
	}
}

static SDL_DisplayID display_named(const char *wanted) {
	SDL_DisplayID chosen = 0;
	int count = 0;
	SDL_DisplayID *displays = SDL_GetDisplays(&count);
	for (int i = 0; displays && i < count; i++) {
		const char *name = SDL_GetDisplayName(displays[i]);
		SDL_Log("display %d: %s", i, name ? name : "?");
		if (wanted && name && SDL_strstr(name, wanted) && !chosen) chosen = displays[i];
	}
	SDL_free(displays);
	return chosen;
}

int main(int argc, char *argv[]) {
	(void)argc; (void)argv;
	SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD);

	// Assets next to the program, or where WIPEOUT_ASSETS says (a folder with a trailing slash: the launcher's, when
	// another install's data is used); saves there too unless WIPEOUT_USERDATA names a folder (with a trailing slash).
	const char *base = SDL_getenv("WIPEOUT_ASSETS") ? SDL_getenv("WIPEOUT_ASSETS") : SDL_GetBasePath();
	if (base) {
		path_assets = (char *)base;
	}
	path_userdata = SDL_getenv("WIPEOUT_USERDATA") ? (char *)SDL_getenv("WIPEOUT_USERDATA") : path_assets;
	temp_path = mem_bump(max(strlen(path_assets), strlen(path_userdata)) + 64);

	char *gcdb_path = strcat(strcpy(temp_path, path_assets), "gamecontrollerdb.txt");
	if (SDL_AddGamepadMappingsFromFile(gcdb_path) < 0) {
		printf("no gamecontrollerdb.txt\n");
	}
	gamepad = find_gamepad();
	perf_freq = SDL_GetPerformanceFrequency();

	SDL_AudioSpec spec = {.format = SDL_AUDIO_F32, .channels = 2, .freq = 44100};
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
	audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, audio_feed, NULL);
	if (!audio_stream) {
		SDL_Log("audio: %s", SDL_GetError());
	}

	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);

	SDL_DisplayID display = display_named(SDL_getenv("WIPEOUT_DISPLAY"));
	SDL_PropertiesID props = SDL_CreateProperties();
	SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, SYSTEM_WINDOW_NAME);
	if (display) {
		SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
		SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
	}
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, SYSTEM_WINDOW_WIDTH);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, SYSTEM_WINDOW_HEIGHT);
	SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN);
	window = SDL_CreateWindowWithProperties(props);
	SDL_DestroyProperties(props);
	if (!window) {
		SDL_Log("window: %s", SDL_GetError());
		return 1;
	}
	SDL_HideCursor();

	platform_video_init();
	bottom_open();
	if (bottom.open) {
		touch_open();
	}
	system_init();

	while (!wants_to_exit) {
		platform_pump_events();
		platform_prepare_frame();
		system_update();
		bool drawn = rgds_music_frame();
		platform_end_frame();
		bottom_commit();
		stats_frame(drawn);
	}

	system_cleanup();
	platform_video_cleanup();
	SDL_DestroyWindow(window);
	if (gamepad) {
		SDL_CloseGamepad(gamepad);
	}
	if (audio_stream) {
		SDL_DestroyAudioStream(audio_stream);
	}
	SDL_Quit();
	return 0;
}
