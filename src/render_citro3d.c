// wipEout rewrite, Nintendo 3DS renderer (citro3d), modelled on render_gl.c.
//
// - Textures go into 1024x1024 RGBA5551 atlas pages (the PSX textures are 15-bit colour with 1-bit alpha, so this is
//   lossless) with 2 mip levels, and a clamped border around each. The scene is filtered (bilinear, between mips);
//   2D drawn texel for pixel (text, HUD) is sampled nearest and stays sharp.
// - Anti-aliasing: twice the rows, averaged by the display transfer. With the 3D slider down the picture is also twice
//   as wide (the top screen's 800-column mode).
// - The TexEnv does texture * vertex colour * 2 (RGB), as the GL fragment shader; alpha 0 is discarded by the alpha
//   test. The distance fade is in the vertex shader (n3ds/wipeout.v.pica).
// - A frame's draws are recorded (vertex range + state) and replayed at render_frame_end, once per eye when the 3D
//   slider is up: the 3D scene gets a stereo projection, 2D (HUD, menus) stays at screen depth.

#include <3ds.h>
#include <citro3d.h>
#include <stdio.h>
#include <string.h>

#include "platform.h"
#include "render.h"
#include "mem.h"
#include "utils.h"
#include "types.h"
#include "n3ds/n3ds.h"

#include "wipeout_shbin.h"

#define NEAR_PLANE 16.0f
#define FAR_PLANE (RENDER_FADEOUT_FAR)
#define FOV_Y (73.75f / 180.0f * (float)M_PI)

#define PAGE_SIZE 1024
#define PAGES_MAX 8
#define MIP_LEVELS 2                   // smaller copies of each page
#define TEXTURE_ALIGN (1 << MIP_LEVELS) // textures start on a texel of the smallest one, with a border of one there
#define TEXTURES_MAX 1024
#define VERTS_MAX (3 * 30000)
#define DRAWS_MAX 4096

#define DISPLAY_TRANSFER_FLAGS \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
	 GX_TRANSFER_SCALING(n3ds_smooth ? GX_TRANSFER_SCALE_X : GX_TRANSFER_SCALE_NO))

bool n3ds_smooth = true;     // 2 rows per screen row (tap the bottom screen: platform_3ds.c)
bool n3ds_filter = true;     // bilinear + mipmaps
float n3ds_test_slider = -1; // test harness: this instead of the 3D slider
bool n3ds_wide_ok = true;    // the 800-column mode exists (not on an old 2DS)

typedef struct {
	float x, y, z;
	float u, v;
	uint8_t r, g, b, a;
} gpu_vertex_t;

typedef struct {
	int page, x, y, shelf_h;   // packer state
} packer_t;

typedef struct {
	vec2i_t size;
	int page;
	int x, y;          // top-left of the texels (inside the border)
	packer_t before;   // packer state before this texture, for render_textures_reset
} render_texture_t;

typedef struct {
	bool is_2d;
	render_blend_mode_t blend;
	bool depth_test, depth_write, cull;
	float depth_offset;
	vec2_t screen;     // render_set_screen_position
} draw_state_t;

typedef struct {
	uint32_t first, count;
	int page;
	bool sharp;          // 2D, a texel per pixel: no filtering
	bool pop;            // 2D after 3D this frame (text, HUD): in front of the scene in stereo
	draw_state_t state;
	mat4_t model_view;   // GL convention (column-major)
	C3D_Mtx mv;          // the same with the screen shake, for the shader (both eyes)
} draw_t;

static C3D_RenderTarget *targets[2];
static bool mode_stereo, mode_smooth, mode_wide;
static C3D_RenderTarget *target_bottom;   // the music panel, drawn only when it changed (twice the rows, as the top)
static uint32_t bottom_first, bottom_len;  // its draws, after the scene's

static DVLB_s *shader_dvlb;
static shaderProgram_s shader;
static int u_projection, u_model_view, u_fade;
static C3D_AttrInfo attr_info;

// A frame's GPU commands are written here while the GPU still draws the frame before, and only handed over when it is
// done: preparing (up to 5 ms for two eyes) and drawing (12-16 ms) overlap instead of adding up.
#define CMD_WORDS (384 * 1024)
static u32 *cmd_buf[2];
static u32 cmd_vblank;       // C3D_FrameCounter when the last frame was handed over
static u64 tick_prepared;
static uint32_t cmds_kb;
static float time_game, time_record, time_wait;

static C3D_Tex pages[PAGES_MAX];
static bool page_alive[PAGES_MAX];
static bool page_dirty[PAGES_MAX];
static packer_t packer;

static render_texture_t textures[TEXTURES_MAX];
static uint16_t textures_len;
uint16_t RENDER_NO_TEXTURE;

static gpu_vertex_t *vbo[2];
static int vbo_index;
static uint32_t verts_len;
static draw_t draws[DRAWS_MAX];
static uint32_t draws_len;

static vec2i_t screen_size = {400, 240};
static mat4_t view_mat = mat4_identity();
static mat4_t model_mat = mat4_identity();
static mat4_t sprite_mat = mat4_identity();
static mat4_t projection_mat_3d = mat4_identity();   // GL-style, for render_transform
static draw_state_t state = {.blend = RENDER_BLEND_NORMAL, .depth_test = true, .depth_write = true};
static bool state_changed = true;
static bool frame_seen_3d;

static render_stats_t running_stats, end_stats;
static float stereo_strength;

float n3ds_stereo_iod = 12.0f;       // world units between the eyes at full slider
float n3ds_stereo_focal = 700.0f;    // distance that sits at screen depth
float n3ds_stereo_2d_depth = 250.0f; // 2D drawn over the scene sits as far as a point this far away (the menus'
                                     // models are 350-700 away: in front of them)


static inline uint32_t morton8(uint32_t x, uint32_t y) {
	return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}


#define SET_STATE(field, value) do { if (state.field != (value)) { state.field = (value); state_changed = true; } } while (0)

// Matrices ----------------------------------------------------------------------

static void mtx_from_gl(C3D_Mtx *out, const mat4_t *m) {
	for (int row = 0; row < 4; row++) {
		out->r[row].x = m->m[0 * 4 + row];
		out->r[row].y = m->m[1 * 4 + row];
		out->r[row].z = m->m[2 * 4 + row];
		out->r[row].w = m->m[3 * 4 + row];
	}
}

static mat4_t gl_perspective(float aspect) {
	float f = 1.0f / tanf(FOV_Y / 2.0f);
	float nf = 1.0f / (NEAR_PLANE - FAR_PLANE);
	return mat4(
		f / aspect, 0, 0, 0,
		0, f, 0, 0,
		0, 0, (FAR_PLANE + NEAR_PLANE) * nf, -1,
		0, 0, 2 * FAR_PLANE * NEAR_PLANE * nf, 0
	);
}

// render_set_screen_position moves the projected picture by (x, -y) * w in clip space (GL shader). For a
// perspective projection that is a shear of view space: x += -(sx * aspect / f) * z, y += (sy / f) * z.
static mat4_t screen_shear(vec2_t s) {
	float aspect = (float)screen_size.x / (float)screen_size.y;
	float f = 1.0f / tanf(FOV_Y / 2.0f);
	mat4_t m = mat4_identity();
	m.cols[2][0] = -s.x * aspect / f;
	m.cols[2][1] = s.y / f;
	return m;
}


// Init --------------------------------------------------------------------------

// The targets for one wide picture or two eyes; made again when the slider or the smoothing changes. Both fit in VRAM
// one at a time (2.7 MB of 6).
static void set_mode(bool stereo) {
	bool wide = !stereo && n3ds_wide_ok;
	if (targets[0] && stereo == mode_stereo && wide == mode_wide && n3ds_smooth == mode_smooth) {
		return;
	}
	if (targets[0]) {
		// the last picture is out before its target goes
		C3D_FrameSync();
		C3D_FrameBegin(0);
		C3D_FrameEnd(0);
		C3D_FrameSync();
	}
	for (int i = 0; i < 2; i++) {
		if (targets[i]) {
			C3D_RenderTargetDelete(targets[i]);
			targets[i] = NULL;
		}
	}
	mode_stereo = stereo;
	mode_wide = wide;
	mode_smooth = n3ds_smooth;
	if (stereo) {
		gfxSetWide(false);
		gfxSet3D(true);
	}
	else {
		gfxSet3D(false);
		gfxSetWide(wide);
	}
	for (int i = 0; i < (stereo ? 2 : 1); i++) {
		targets[i] = C3D_RenderTargetCreate(n3ds_smooth ? 480 : 240, wide ? 800 : 400, GPU_RB_RGBA8, GPU_RB_DEPTH24);
		error_if(!targets[i], "no video memory for the picture");
		C3D_RenderTargetSetOutput(targets[i], GFX_TOP, i ? GFX_RIGHT : GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
	}
}

void render_init(vec2i_t size) {
	C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
	for (int i = 0; i < 2; i++) {
		cmd_buf[i] = linearAlloc(CMD_WORDS * 4);
		error_if(!cmd_buf[i], "linearAlloc for the command buffer failed");
	}

	target_bottom = C3D_RenderTargetCreate(480, 320, GPU_RB_RGBA8, -1);
	error_if(!target_bottom, "no video memory for the bottom screen");
	C3D_RenderTargetSetOutput(target_bottom, GFX_BOTTOM, GFX_LEFT,
		(DISPLAY_TRANSFER_FLAGS & ~GX_TRANSFER_SCALING(3)) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_X));
	set_mode(false);

	shader_dvlb = DVLB_ParseFile((u32 *)wipeout_shbin, wipeout_shbin_size);
	shaderProgramInit(&shader);
	shaderProgramSetVsh(&shader, &shader_dvlb->DVLE[0]);
	C3D_BindProgram(&shader);
	u_projection = shaderInstanceGetUniformLocation(shader.vertexShader, "projection");
	u_model_view = shaderInstanceGetUniformLocation(shader.vertexShader, "modelView");
	u_fade = shaderInstanceGetUniformLocation(shader.vertexShader, "fade");

	AttrInfo_Init(&attr_info);
	AttrInfo_AddLoader(&attr_info, 0, GPU_FLOAT, 3);
	AttrInfo_AddLoader(&attr_info, 1, GPU_FLOAT, 2);
	AttrInfo_AddLoader(&attr_info, 2, GPU_UNSIGNED_BYTE, 4);

	for (int i = 0; i < 2; i++) {
		vbo[i] = linearAlloc(sizeof(gpu_vertex_t) * VERTS_MAX);
		error_if(!vbo[i], "linearAlloc for the vertex buffer failed");
	}

	render_set_screen_size(size);
	textures_len = 0;
	packer = (packer_t){0};

	rgba_t white_pixels[4] = {
		rgba(128,128,128,255), rgba(128,128,128,255),
		rgba(128,128,128,255), rgba(128,128,128,255)
	};
	RENDER_NO_TEXTURE = render_texture_create(2, 2, white_pixels);
}

void render_cleanup(void) {
	for (int i = 0; i < PAGES_MAX; i++) {
		if (page_alive[i]) {
			C3D_TexDelete(&pages[i]);
		}
	}
	linearFree(vbo[0]);
	linearFree(vbo[1]);
	shaderProgramFree(&shader);
	DVLB_Free(shader_dvlb);
	C3D_Fini();
	linearFree(cmd_buf[0]);
	linearFree(cmd_buf[1]);
}

void render_set_screen_size(vec2i_t size) {
	screen_size = size;
	projection_mat_3d = gl_perspective((float)size.x / (float)size.y);
}

void render_set_resolution(render_resolution_t res) { (void)res; }
void render_set_post_effect(render_post_effect_t post) { (void)post; }

vec2i_t render_size(void) {
	return screen_size;
}


// Frame -------------------------------------------------------------------------

void render_frame_prepare(void) {
	vbo_index ^= 1;
	verts_len = 0;
	draws_len = 0;
	bottom_len = 0;
	state_changed = true;
	frame_seen_3d = false;
	tick_prepared = svcGetSystemTick();
	running_stats.num_tris = 0;
	running_stats.num_draw_calls = 0;
}

static C3D_FVec mtx_apply(const C3D_Mtx *m, float x, float y, float z, float w) {
	C3D_FVec v;
	v.x = m->r[0].x * x + m->r[0].y * y + m->r[0].z * z + m->r[0].w * w;
	v.y = m->r[1].x * x + m->r[1].y * y + m->r[1].z * z + m->r[1].w * w;
	v.w = m->r[3].x * x + m->r[3].y * y + m->r[3].z * z + m->r[3].w * w;
	return v;
}

// Only what differs from the draw before (last; NULL for an eye's first): resent settings cost the GPU time too, and
// each texture bind empties its texture cache.
static void apply_state(const draw_t *d, const draw_t *last, const C3D_Mtx *proj3d, const C3D_Mtx *proj2d,
                        const C3D_Mtx *proj2d_pop) {
	const draw_state_t *s = &d->state, *l = last ? &last->state : NULL;

	if (!l || s->is_2d != l->is_2d || (s->is_2d && d->pop != last->pop)) {
		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_projection, !s->is_2d ? proj3d : d->pop ? proj2d_pop : proj2d);
		if (s->is_2d) {
			C3D_FVUnifSet(GPU_VERTEX_SHADER, u_fade, -1.0f, 1.0e9f, 0, 0);   // fade off
		}
		else {
			C3D_FVUnifSet(GPU_VERTEX_SHADER, u_fade, RENDER_FADEOUT_FAR,
			              1.0f / (RENDER_FADEOUT_NEAR - RENDER_FADEOUT_FAR), 0, 0);
		}
	}
	if (!l || memcmp(&d->mv, &last->mv, sizeof(d->mv)) != 0) {
		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_model_view, &d->mv);
	}
	if (!l || s->depth_write != l->depth_write || s->depth_test != l->depth_test) {
		C3D_DepthTest(true, s->depth_test ? GPU_GEQUAL : GPU_ALWAYS, s->depth_write ? GPU_WRITE_ALL : GPU_WRITE_COLOR);
	}
	if (!l || s->depth_offset != l->depth_offset) {
		C3D_DepthMap(true, -1.0f, -s->depth_offset * (1.0f / 65536.0f));
	}
	if (!l || s->cull != l->cull) {
		C3D_CullFace(s->cull ? GPU_CULL_BACK_CCW : GPU_CULL_NONE);
	}
	if (!l || s->blend != l->blend) {
		if (s->blend == RENDER_BLEND_LIGHTER) {
			C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
		}
		else {
			C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
			               GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
		}
	}
	if (!l || d->page != last->page || d->sharp != last->sharp) {
		C3D_Tex *page = &pages[d->page];
		bool linear = n3ds_filter && !d->sharp;
		C3D_TexSetFilter(page, linear ? GPU_LINEAR : GPU_NEAREST, linear ? GPU_LINEAR : GPU_NEAREST);
		C3D_TexSetFilterMipmap(page, linear ? GPU_LINEAR : GPU_NEAREST);
		C3D_TexSetLodBias(page, linear ? 0.0f : -8.0f);   // unfiltered: always the full size
		C3D_TexBind(0, page);
	}
}

static void draws_prepare(void) {
	for (uint32_t i = 0; i < draws_len; i++) {
		draw_t *d = &draws[i];
		if (d->state.is_2d) {
			Mtx_Identity(&d->mv);
			continue;
		}
		if (d->state.screen.x != 0 || d->state.screen.y != 0) {
			mat4_t shear = screen_shear(d->state.screen), m;
			mat4_mul(&m, &shear, &d->model_view);
			mtx_from_gl(&d->mv, &m);
		}
		else {
			mtx_from_gl(&d->mv, &d->model_view);
		}
	}
}

static void draw_range(uint32_t first, uint32_t len, const C3D_Mtx *proj3d, const C3D_Mtx *proj2d, const C3D_Mtx *proj2d_pop) {
	for (uint32_t i = first; i < first + len; i++) {
		draw_t *d = &draws[i];
		apply_state(d, i > first ? &draws[i - 1] : NULL, proj3d, proj2d, proj2d_pop);
		C3D_DrawArrays(GPU_TRIANGLES, d->first, d->count);
	}
}

static void draw_eye(C3D_RenderTarget *target, float iod) {
	C3D_SetFrameBuf(&target->frameBuf);
	C3D_SetViewport(0, 0, target->frameBuf.width, target->frameBuf.height);

	C3D_Mtx proj3d, proj2d;
	float aspect = (float)screen_size.x / (float)screen_size.y;
	if (iod != 0) {
		Mtx_PerspStereoTilt(&proj3d, FOV_Y, aspect, NEAR_PLANE, FAR_PLANE, iod, n3ds_stereo_focal, false);
	}
	else {
		Mtx_PerspTilt(&proj3d, FOV_Y, aspect, NEAR_PLANE, FAR_PLANE, false);
	}
	Mtx_OrthoTilt(&proj2d, 0, screen_size.x, screen_size.y, 0, -1, 1, true);

	// 2D over the scene: moved by the disparity a point n3ds_stereo_2d_depth ahead has in this eye
	C3D_Mtx proj2d_pop = proj2d;
	if (iod != 0) {
		C3D_Mtx mono;
		Mtx_PerspTilt(&mono, FOV_Y, aspect, NEAR_PLANE, FAR_PLANE, false);
		C3D_FVec ps = mtx_apply(&proj3d, 0, 0, -n3ds_stereo_2d_depth, 1);
		C3D_FVec pm = mtx_apply(&mono, 0, 0, -n3ds_stereo_2d_depth, 1);
		proj2d_pop.r[0].w += ps.x / ps.w - pm.x / pm.w;
		proj2d_pop.r[1].w += ps.y / ps.w - pm.y / pm.w;
	}

	draw_range(0, draws_len - bottom_len, &proj3d, &proj2d, &proj2d_pop);
}

// Bottom screen: between these, 2D draws in its own 320x240 pixels.
void render_3ds_bottom_begin(void) {
	render_set_view_2d();
	SET_STATE(blend, RENDER_BLEND_NORMAL);
	SET_STATE(cull, false);
	state_changed = true;
	bottom_first = draws_len;
}

void render_3ds_bottom_end(void) {
	bottom_len = draws_len - bottom_first;
	state_changed = true;
}

static void draw_bottom(void) {
	C3D_SetFrameBuf(&target_bottom->frameBuf);
	C3D_SetViewport(0, 0, target_bottom->frameBuf.width, target_bottom->frameBuf.height);
	C3D_Mtx proj;
	Mtx_OrthoTilt(&proj, 0, 320, 240, 0, -1, 1, true);
	draw_range(bottom_first, bottom_len, &proj, &proj, &proj);
}

static float ticks_ms(u64 ticks) {
	return ticks * (1000.0f / SYSCLOCK_ARM11);
}

void render_frame_end(void) {
	u64 t0 = svcGetSystemTick();
	time_game = ticks_ms(t0 - tick_prepared);
	n3ds_music_frame(C3D_GetDrawingTime());
	for (int i = 0; i < PAGES_MAX; i++) {
		if (page_dirty[i]) {
			C3D_TexFlush(&pages[i]);
			page_dirty[i] = false;
		}
	}
	GSPGPU_FlushDataCache(vbo[vbo_index], sizeof(gpu_vertex_t) * verts_len);

	stereo_strength = n3ds_test_slider >= 0 ? n3ds_test_slider : osGet3DSliderState();
	set_mode(stereo_strength > 0.0f);

	// written now, while the GPU may still be busy with the frame before
	draws_prepare();
	GPUCMD_SetBuffer(cmd_buf[vbo_index], CMD_WORDS, 0);
	C3D_BindProgram(&shader);
	C3D_SetAttrInfo(&attr_info);

	C3D_BufInfo *buf = C3D_GetBufInfo();
	BufInfo_Init(buf);
	BufInfo_Add(buf, vbo[vbo_index], sizeof(gpu_vertex_t), 3, 0x210);

	C3D_TexEnv *env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_RGB, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
	C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
	C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
	// filtered cut-out edges: (alpha - 0.5) * 4, an edge about as wide as a pixel instead of a halo; 0 and 1 stay
	C3D_TexEnvSrc(env, C3D_Alpha, GPU_TEXTURE0, GPU_CONSTANT, 0);
	C3D_TexEnvFunc(env, C3D_Alpha, GPU_ADD_SIGNED);
	C3D_TexEnvScale(env, C3D_Alpha, GPU_TEVSCALE_4);
	C3D_TexEnvColor(env, 0);
	env = C3D_GetTexEnv(1);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, 0, 0);
	C3D_TexEnvFunc(env, C3D_RGB, GPU_REPLACE);
	C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, 0);
	C3D_TexEnvFunc(env, C3D_Alpha, GPU_MODULATE);
	C3D_AlphaTest(true, GPU_GREATER, 0);

	if (stereo_strength > 0.0f) {
		float iod = stereo_strength * n3ds_stereo_iod;
		draw_eye(targets[0], -iod);
		draw_eye(targets[1], iod);
	}
	else {
		draw_eye(targets[0], 0);
	}
	if (bottom_len) {
		draw_bottom();
	}
	GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_FLUSH, 1);
	GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_INVALIDATE, 1);
	GPUCMD_AddWrite(GPUREG_EARLYDEPTH_CLEAR, 1);
	u32 *cmds, cmds_len;
	GPUCMD_Split(&cmds, &cmds_len);
	GPUCMD_SetBuffer(NULL, 0, 0);
	cmds_kb = cmds_len * 4 / 1024;
	u64 t1 = svcGetSystemTick();

	// One frame per vblank; a frame that already missed one goes at once instead of waiting for another.
	C3D_FrameBegin(C3D_FrameCounter(0) == cmd_vblank ? C3D_FRAME_SYNCDRAW : 0);
	cmd_vblank = C3D_FrameCounter(0);
	u64 t2 = svcGetSystemTick();
	for (int i = 0; i < (mode_stereo ? 2 : 1); i++) {
		C3D_FrameDrawOn(targets[i]);   // (marks it for the display transfer)
		C3D_RenderTargetClear(targets[i], C3D_CLEAR_ALL, 0x000000FF, 0);
	}
	if (bottom_len) {
		C3D_FrameDrawOn(target_bottom);   // (the backdrop covers all of it: no clear)
	}
	GX_ProcessCommandList(cmds, cmds_len * 4, GX_CMDLIST_FLUSH);
	C3D_FrameEnd(GX_CMDLIST_FLUSH);    // (the vertices and textures are flushed above, not the whole heap)
	time_record = ticks_ms(t1 - t0);
	time_wait = ticks_ms(t2 - t1);

	running_stats.num_draw_calls = draws_len;
	running_stats.num_tris = verts_len / 3;
	end_stats = running_stats;
}

const render_stats_t *render_frame_get_stats(void) {
	return &end_stats;
}


// Test harness: the picture as drawn, before the smoothing (800x480 with the slider down).
void render_3ds_dump(const char *path) {
	C3D_FrameSync();
	int rows = targets[0]->frameBuf.width, cols = targets[0]->frameBuf.height;
	const uint8_t *px = targets[0]->frameBuf.colorBuf;
	FILE *f = fopen(path, "wb");
	if (!f) {
		return;
	}
	fprintf(f, "P6\n%d %d\n255\n", cols, rows);
	static uint8_t line[800 * 3];
	for (int y = 0; y < rows; y++) {
		for (int x = 0; x < cols; x++) {
			int tx = rows - 1 - y, ty = x;
			const uint8_t *p = px + ((((ty >> 3) * (rows >> 3) + (tx >> 3)) << 6) + morton8(tx & 7, ty & 7)) * 4;
			line[x * 3 + 0] = p[3];
			line[x * 3 + 1] = p[2];
			line[x * 3 + 2] = p[1];
		}
		fwrite(line, 1, cols * 3, f);
	}
	fclose(f);
}

int render_3ds_describe(char *out, size_t size) {
	int used = 0;
	for (int i = 0; i < PAGES_MAX; i++) {
		used += page_alive[i];
	}
	return snprintf(out, size, "%dx%d%s, filter %d, gpu %.1f ms, game %.1f ms, record %.1f ms, wait %.1f ms, cmds %lu KB, pages %d, linear free %lu KB, vram free %lu KB",
	                targets[0]->frameBuf.height, targets[0]->frameBuf.width, mode_stereo ? " x2" : "", n3ds_filter,
	                C3D_GetDrawingTime(), time_game, time_record, time_wait, (unsigned long)cmds_kb, used,
	                (unsigned long)linearSpaceFree() / 1024, (unsigned long)vramSpaceFree() / 1024);
}


// State -------------------------------------------------------------------------

void render_set_view(vec3_t pos, vec3_t angles) {
	SET_STATE(depth_write, true);
	SET_STATE(depth_test, true);
	SET_STATE(is_2d, false);

	view_mat = mat4_identity();
	mat4_set_translation(&view_mat, vec3(0, 0, 0));
	mat4_set_roll_pitch_yaw(&view_mat, vec3(angles.x, -angles.y + M_PI, angles.z + M_PI));
	mat4_translate(&view_mat, vec3_inv(pos));
	mat4_set_yaw_pitch_roll(&sprite_mat, vec3(-angles.x, angles.y - M_PI, 0));

	render_set_model_mat(&mat4_identity());
}

void render_set_view_2d(void) {
	SET_STATE(depth_test, false);
	SET_STATE(depth_write, false);
	SET_STATE(is_2d, true);
	model_mat = mat4_identity();
	state_changed = true;
}

void render_set_model_mat(mat4_t *m) {
	model_mat = *m;
	state_changed = true;
}

void render_set_depth_write(bool enabled) { SET_STATE(depth_write, enabled); }
void render_set_depth_test(bool enabled) { SET_STATE(depth_test, enabled); }
void render_set_depth_offset(float offset) { SET_STATE(depth_offset, offset); }
void render_set_blend_mode(render_blend_mode_t mode) { SET_STATE(blend, mode); }
void render_set_cull_backface(bool enabled) { SET_STATE(cull, enabled); }

void render_set_screen_position(vec2_t pos) {
	if (state.screen.x != pos.x || state.screen.y != pos.y) {
		state.screen = pos;
		state_changed = true;
	}
}

vec3_t render_transform(vec3_t pos) {
	return vec4_perspective_divide(vec3_transform_perspective(vec3_transform(pos, &view_mat), &projection_mat_3d));
}


// Geometry ----------------------------------------------------------------------

static bool push_sharp;   // the triangles being pushed are 2D at a texel per pixel

static inline draw_t *current_draw(int page) {
	if (!state_changed && draws_len && draws[draws_len - 1].page == page && draws[draws_len - 1].sharp == push_sharp) {
		return &draws[draws_len - 1];
	}
	error_if(draws_len >= DRAWS_MAX, "DRAWS_MAX reached");
	draw_t *d = &draws[draws_len++];
	d->first = verts_len;
	d->count = 0;
	d->page = page;
	d->sharp = push_sharp;
	d->state = state;
	d->pop = state.is_2d && frame_seen_3d;
	frame_seen_3d |= !state.is_2d;
	mat4_mul(&d->model_view, &view_mat, &model_mat);
	state_changed = false;
	return d;
}

void render_push_tris(tris_t tris, uint16_t texture_index) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	if (verts_len + 3 > VERTS_MAX) {
		return;   // out of room this frame: drop the rest
	}
	render_texture_t *t = &textures[texture_index];
	draw_t *d = current_draw(t->page);

	const float inv = 1.0f / PAGE_SIZE;
	gpu_vertex_t *out = &vbo[vbo_index][verts_len];
	for (int i = 0; i < 3; i++) {
		vertex_t *v = &tris.vertices[i];
		out[i].x = v->pos.x;
		out[i].y = v->pos.y;
		out[i].z = v->pos.z;
		// stay inside the texture: the atlas border is small (render_gl.c's is 16)
		float tu = v->uv.x < 0 ? 0 : v->uv.x > t->size.x ? t->size.x : v->uv.x;
		float tv = v->uv.y < 0 ? 0 : v->uv.y > t->size.y ? t->size.y : v->uv.y;
		out[i].u = (t->x + tu) * inv;
		out[i].v = (t->y + tv) * inv;   // the PICA reads t = 1 at the first memory row
		out[i].r = v->color.r;
		out[i].g = v->color.g;
		out[i].b = v->color.b;
		out[i].a = v->color.a;
	}
	verts_len += 3;
	d->count += 3;
}

void render_push_sprite(vec3_t pos, vec2i_t size, rgba_t color, uint16_t texture_index) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);

	vec3_t p1 = vec3_add(pos, vec3_transform(vec3(-size.x * 0.5, -size.y * 0.5, 0), &sprite_mat));
	vec3_t p2 = vec3_add(pos, vec3_transform(vec3( size.x * 0.5, -size.y * 0.5, 0), &sprite_mat));
	vec3_t p3 = vec3_add(pos, vec3_transform(vec3(-size.x * 0.5,  size.y * 0.5, 0), &sprite_mat));
	vec3_t p4 = vec3_add(pos, vec3_transform(vec3( size.x * 0.5,  size.y * 0.5, 0), &sprite_mat));

	render_texture_t *t = &textures[texture_index];
	render_push_tris((tris_t){.vertices = {
		{.pos = p1, .uv = {0, 0}, .color = color},
		{.pos = p2, .uv = {t->size.x, 0}, .color = color},
		{.pos = p3, .uv = {0, t->size.y}, .color = color},
	}}, texture_index);
	render_push_tris((tris_t){.vertices = {
		{.pos = p3, .uv = {0, t->size.y}, .color = color},
		{.pos = p2, .uv = {t->size.x, 0}, .color = color},
		{.pos = p4, .uv = {t->size.x, t->size.y}, .color = color},
	}}, texture_index);
}

void render_push_2d(vec2i_t pos, vec2i_t size, rgba_t color, uint16_t texture_index) {
	render_push_2d_tile(pos, vec2i(0, 0), render_texture_size(texture_index), size, color, texture_index);
}

void render_push_2d_tile(vec2i_t pos, vec2i_t uv_offset, vec2i_t uv_size, vec2i_t size, rgba_t color, uint16_t texture_index) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	if (texture_index == RENDER_NO_TEXTURE && pos.x == 0 && size.x == screen_size.x) {
		// a dimmed or faded screen: beyond the edges, for the eyes' shift of what lies over the scene
		pos.x -= 16;
		size.x += 32;
	}
	push_sharp = size.x == uv_size.x && size.y == uv_size.y;
	render_push_tris((tris_t){.vertices = {
		{.pos = {pos.x, pos.y + size.y, 0}, .uv = {uv_offset.x, uv_offset.y + uv_size.y}, .color = color},
		{.pos = {pos.x + size.x, pos.y, 0}, .uv = {uv_offset.x + uv_size.x, uv_offset.y}, .color = color},
		{.pos = {pos.x, pos.y, 0}, .uv = {uv_offset.x, uv_offset.y}, .color = color},
	}}, texture_index);
	render_push_tris((tris_t){.vertices = {
		{.pos = {pos.x + size.x, pos.y + size.y, 0}, .uv = {uv_offset.x + uv_size.x, uv_offset.y + uv_size.y}, .color = color},
		{.pos = {pos.x + size.x, pos.y, 0}, .uv = {uv_offset.x + uv_size.x, uv_offset.y}, .color = color},
		{.pos = {pos.x, pos.y + size.y, 0}, .uv = {uv_offset.x, uv_offset.y + uv_size.y}, .color = color},
	}}, texture_index);
	push_sharp = false;
}


// Textures ----------------------------------------------------------------------


// Texel (x, y) of a page (size: its mip level's), y from the top, in the PICA's tiled layout (rows from the bottom).
static inline uint32_t page_offset(uint32_t size, uint32_t x, uint32_t y) {
	uint32_t yb = size - 1 - y;
	return (((yb >> 3) * (size >> 3) + (x >> 3)) << 6) + morton8(x & 7, yb & 7);
}

static inline uint16_t to_5551(rgba_t c) {
	return ((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | (c.a > 127 ? 1 : 0);
}

static void page_ensure(int page) {
	error_if(page >= PAGES_MAX, "Ran out of texture pages");
	if (page_alive[page]) {
		return;
	}
	bool ok = C3D_TexInitWithParams(&pages[page], NULL,
		(C3D_TexInitParams){PAGE_SIZE, PAGE_SIZE, MIP_LEVELS, GPU_RGBA5551, GPU_TEX_2D, false});
	error_if(!ok, "C3D_TexInit failed for texture page %d", page);
	C3D_TexSetWrap(&pages[page], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
	memset(pages[page].data, 0, C3D_TexCalcTotalSize(pages[page].size, MIP_LEVELS));
	page_alive[page] = true;
	page_dirty[page] = true;
}

// The average of the opaque texels of a block (x, y the texture's own, clamped to it), opaque when half of them are;
// a transparent texel takes the colour around it, so that filtering has no dark rim.
static uint16_t texture_block(const rgba_t *pixels, int w, int h, int x, int y, int n) {
	int r = 0, g = 0, b = 0, opaque = 0;
	for (int j = y; j < y + n; j++) {
		const rgba_t *row = pixels + clamp(j, 0, h - 1) * w;
		for (int i = x; i < x + n; i++) {
			rgba_t c = row[clamp(i, 0, w - 1)];
			if (c.a > 127) {
				r += c.r; g += c.g; b += c.b;
				opaque++;
			}
		}
	}
	int solid = opaque * 2 >= n * n;
	if (!opaque) {
		for (int j = y - 1; j <= y + n; j++) {
			const rgba_t *row = pixels + clamp(j, 0, h - 1) * w;
			for (int i = x - 1; i <= x + n; i++) {
				rgba_t c = row[clamp(i, 0, w - 1)];
				if (c.a > 127) {
					r += c.r; g += c.g; b += c.b;
					opaque++;
				}
			}
		}
		if (!opaque) {
			return 0;
		}
	}
	return to_5551(rgba(r / opaque, g / opaque, b / opaque, solid ? 255 : 0));
}

static void texture_write(render_texture_t *t, rgba_t *pixels, int levels) {
	int w = t->size.x, h = t->size.y;
	for (int level = 0; level <= levels; level++) {
		uint16_t *data = C3D_Tex2DGetImagePtr(&pages[t->page], level, NULL);
		int n = 1 << level, size = PAGE_SIZE >> level;
		for (int y = -n; y < h + n; y += n) {
			for (int x = -n; x < w + n; x += n) {
				uint16_t c;
				if (level == 0 && x >= 0 && x < w && y >= 0 && y < h && pixels[y * w + x].a > 127) {
					c = to_5551(pixels[y * w + x]);
				}
				else {
					c = texture_block(pixels, w, h, x, y, n);
				}
				data[page_offset(size, (t->x + x) >> level, (t->y + y) >> level)] = c;
			}
		}
	}
	page_dirty[t->page] = true;
}

uint16_t render_texture_create(uint32_t width, uint32_t height, rgba_t *pixels) {
	error_if(textures_len >= TEXTURES_MAX, "TEXTURES_MAX reached");
	error_if(width + 3 * TEXTURE_ALIGN > PAGE_SIZE || height + 3 * TEXTURE_ALIGN > PAGE_SIZE, "Texture too large %dx%d", width, height);

	packer_t before = packer;
	// a border of TEXTURE_ALIGN on each side, starting on a multiple of it
	int bw = ((width + TEXTURE_ALIGN - 1) & ~(TEXTURE_ALIGN - 1)) + 2 * TEXTURE_ALIGN;
	int bh = ((height + TEXTURE_ALIGN - 1) & ~(TEXTURE_ALIGN - 1)) + 2 * TEXTURE_ALIGN;
	if (packer.x + bw > PAGE_SIZE) {
		packer.x = 0;
		packer.y += packer.shelf_h;
		packer.shelf_h = 0;
	}
	if (packer.y + bh > PAGE_SIZE) {
		packer.page++;
		packer.x = packer.y = packer.shelf_h = 0;
	}
	page_ensure(packer.page);

	uint16_t index = textures_len++;
	render_texture_t *t = &textures[index];
	t->size = vec2i(width, height);
	t->page = packer.page;
	t->x = packer.x + TEXTURE_ALIGN;
	t->y = packer.y + TEXTURE_ALIGN;
	t->before = before;
	packer.x += bw;
	packer.shelf_h = max(packer.shelf_h, bh);

	texture_write(t, pixels, MIP_LEVELS);
	return index;
}

vec2i_t render_texture_size(uint16_t texture_index) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	return textures[texture_index].size;
}

void render_texture_replace_pixels(int16_t texture_index, rgba_t *pixels) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	texture_write(&textures[texture_index], pixels, 0);   // (the intro's frames, drawn enlarged: no mips needed)
}

uint16_t render_textures_len(void) {
	return textures_len;
}

void render_textures_reset(uint16_t len) {
	error_if(len > textures_len, "Invalid texture reset len %d >= %d", len, textures_len);
	if (len == textures_len) {
		return;
	}
	packer = textures[len].before;
	textures_len = len;
	if (len == 0) {
		rgba_t white_pixels[4] = {
			rgba(128,128,128,255), rgba(128,128,128,255),
			rgba(128,128,128,255), rgba(128,128,128,255)
		};
		RENDER_NO_TEXTURE = render_texture_create(2, 2, white_pixels);
	}
}

void render_textures_dump(const char *path) { (void)path; }
