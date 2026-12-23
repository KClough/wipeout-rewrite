// What the 3DS files share.
#ifndef N3DS_H
#define N3DS_H

#include "../types.h"

// music_panel.c
void n3ds_music_load(void);
void n3ds_music_touch(bool held, bool down, int x, int y);
void n3ds_music_frame(float gpu_ms);

// platform_3ds.c: the audio thread opens the track, so the game never waits for the SD card
void n3ds_music_request(int track);
void n3ds_audio_lock(void);
void n3ds_audio_unlock(void);

// render_citro3d.c
void render_3ds_bottom_begin(void);
void render_3ds_bottom_end(void);
void render_3ds_dump(const char *path);
int render_3ds_describe(char *out, size_t size);
extern bool n3ds_smooth, n3ds_filter, n3ds_wide_ok;
extern float n3ds_test_slider;

#endif
