// What the RG DS Plus files share (platform_rgds.c, rgds/music_panel.c, render_gl.c's bottom hooks).
#ifndef RGDS_H
#define RGDS_H

#include "../types.h"

// music_panel.c
void rgds_music_load(void);
void rgds_music_touch(bool held, bool down, int x, int y);
bool rgds_music_frame(void);

// platform_rgds.c: the bottom screen (KMS, its buffers drawn by the GPU) and the mixer's lock
bool rgds_bottom_ready(void);                        // there is a bottom screen and a buffer free to draw
unsigned int rgds_bottom_framebuffer(vec2i_t *size); // the GL framebuffer to draw it into, its size
void rgds_bottom_show(void);                         // drawn: onto the screen after the next swap
void rgds_audio_lock(void);
void rgds_audio_unlock(void);

// render_gl.c
void render_rgds_bottom_begin(unsigned int framebuffer, vec2i_t size);
void render_rgds_bottom_end(void);

#endif
