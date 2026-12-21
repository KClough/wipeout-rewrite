// wipEout rewrite, Nintendo 3DS renderer (citro3d), modelled on render_gl.c.
//
// - Textures go into 1024x1024 RGBA5551 atlas pages (the PSX textures are 15-bit colour with 1-bit alpha, so this is
//   lossless), sampled nearest, 1 texel of clamped border around each.
// - The TexEnv does texture * vertex colour * 2 (RGB), as the GL fragment shader; alpha 0 is discarded by the alpha
//   test. The distance fade is in the vertex shader (n3ds/wipeout.v.pica).
// - A frame's draws are recorded (vertex range + state) and replayed at render_frame_end, once per eye when the 3D
//   slider is up: the 3D scene gets a stereo projection, 2D (HUD, menus) stays at screen depth.

#include <3ds.h>
#include <citro3d.h>
#include <string.h>

#include "platform.h"
#include "render.h"
#include "mem.h"
#include "utils.h"
#include "types.h"

#include "wipeout_shbin.h"

#define NEAR_PLANE 16.0f
#define FAR_PLANE (RENDER_FADEOUT_FAR)
#define FOV_Y (73.75f / 180.0f * (float)M_PI)

#define PAGE_SIZE 1024
#define PAGES_MAX 8
#define TEXTURES_MAX 1024
#define VERTS_MAX (3 * 30000)
#define DRAWS_MAX 4096

#define DISPLAY_TRANSFER_FLAGS \
	(GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | \
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | \
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO))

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
	bool pop;            // 2D after 3D this frame (text, HUD): in front of the scene in stereo
	draw_state_t state;
	mat4_t model_view;   // GL convention (column-major)
} draw_t;

static C3D_RenderTarget *target_left, *target_right;
static DVLB_s *shader_dvlb;
static shaderProgram_s shader;
static int u_projection, u_model_view, u_fade;
static C3D_AttrInfo attr_info;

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

void render_init(vec2i_t size) {
	C3D_Init(C3D_DEFAULT_CMDBUF_SIZE * 8);

	target_left = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	target_right = C3D_RenderTargetCreate(240, 400, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8);
	C3D_RenderTargetSetOutput(target_left, GFX_TOP, GFX_LEFT, DISPLAY_TRANSFER_FLAGS);
	C3D_RenderTargetSetOutput(target_right, GFX_TOP, GFX_RIGHT, DISPLAY_TRANSFER_FLAGS);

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
	state_changed = true;
	frame_seen_3d = false;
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

static void apply_state(const draw_state_t *s, int page, const C3D_Mtx *proj3d, const C3D_Mtx *proj2d,
                        const mat4_t *model_view) {
	C3D_Mtx mv;
	if (s->is_2d) {
		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_projection, proj2d);
		Mtx_Identity(&mv);
		C3D_FVUnifSet(GPU_VERTEX_SHADER, u_fade, -1.0f, 1.0e9f, 0, 0);   // fade off
	}
	else {
		C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_projection, proj3d);
		mat4_t m = *model_view;
		if (s->screen.x != 0 || s->screen.y != 0) {
			mat4_t shear = screen_shear(s->screen);
			mat4_mul(&m, &shear, model_view);
		}
		mtx_from_gl(&mv, &m);
		C3D_FVUnifSet(GPU_VERTEX_SHADER, u_fade, RENDER_FADEOUT_FAR,
		              1.0f / (RENDER_FADEOUT_NEAR - RENDER_FADEOUT_FAR), 0, 0);
	}
	C3D_FVUnifMtx4x4(GPU_VERTEX_SHADER, u_model_view, &mv);

	GPU_WRITEMASK mask = s->depth_write ? GPU_WRITE_ALL : GPU_WRITE_COLOR;
	C3D_DepthTest(true, s->depth_test ? GPU_GEQUAL : GPU_ALWAYS, mask);
	C3D_DepthMap(true, -1.0f, -s->depth_offset * (1.0f / 65536.0f));
	C3D_CullFace(s->cull ? GPU_CULL_BACK_CCW : GPU_CULL_NONE);

	if (s->blend == RENDER_BLEND_LIGHTER) {
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
	}
	else {
		C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
		               GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA);
	}
	C3D_TexBind(0, &pages[page]);
}

static void draw_eye(C3D_RenderTarget *target, float iod) {
	C3D_RenderTargetClear(target, C3D_CLEAR_ALL, 0x000000FF, 0);
	C3D_FrameDrawOn(target);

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

	for (uint32_t i = 0; i < draws_len; i++) {
		draw_t *d = &draws[i];
		apply_state(&d->state, d->page, &proj3d, d->pop ? &proj2d_pop : &proj2d, &d->model_view);
		C3D_DrawArrays(GPU_TRIANGLES, d->first, d->count);
	}
}

void render_frame_end(void) {
	for (int i = 0; i < PAGES_MAX; i++) {
		if (page_dirty[i]) {
			C3D_TexFlush(&pages[i]);
			page_dirty[i] = false;
		}
	}
	GSPGPU_FlushDataCache(vbo[vbo_index], sizeof(gpu_vertex_t) * verts_len);

	stereo_strength = osGet3DSliderState();
	gfxSet3D(stereo_strength > 0.0f);

	C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
	C3D_BindProgram(&shader);
	C3D_SetAttrInfo(&attr_info);

	C3D_BufInfo *buf = C3D_GetBufInfo();
	BufInfo_Init(buf);
	BufInfo_Add(buf, vbo[vbo_index], sizeof(gpu_vertex_t), 3, 0x210);

	C3D_TexEnv *env = C3D_GetTexEnv(0);
	C3D_TexEnvInit(env);
	C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR, 0);
	C3D_TexEnvFunc(env, C3D_Both, GPU_MODULATE);
	C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_2);
	C3D_AlphaTest(true, GPU_GREATER, 0);

	if (stereo_strength > 0.0f) {
		float iod = stereo_strength * n3ds_stereo_iod;
		draw_eye(target_left, -iod);
		draw_eye(target_right, iod);
	}
	else {
		draw_eye(target_left, 0);
	}
	C3D_FrameEnd(0);

	running_stats.num_draw_calls = draws_len;
	running_stats.num_tris = verts_len / 3;
	end_stats = running_stats;
}

const render_stats_t *render_frame_get_stats(void) {
	return &end_stats;
}


// State -------------------------------------------------------------------------

#define SET_STATE(field, value) do { if (state.field != (value)) { state.field = (value); state_changed = true; } } while (0)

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

static inline draw_t *current_draw(int page) {
	if (!state_changed && draws_len && draws[draws_len - 1].page == page) {
		return &draws[draws_len - 1];
	}
	error_if(draws_len >= DRAWS_MAX, "DRAWS_MAX reached");
	draw_t *d = &draws[draws_len++];
	d->first = verts_len;
	d->count = 0;
	d->page = page;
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
		// stay inside the texture: the atlas border is one texel (render_gl.c's is 16)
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
}


// Textures ----------------------------------------------------------------------

static inline uint32_t morton8(uint32_t x, uint32_t y) {
	return (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
}

// Texel (x, y) of a page, y from the top, in the PICA's tiled layout (rows from the bottom).
static inline uint32_t page_offset(uint32_t x, uint32_t y) {
	uint32_t yb = PAGE_SIZE - 1 - y;
	return (((yb >> 3) * (PAGE_SIZE >> 3) + (x >> 3)) << 6) + morton8(x & 7, yb & 7);
}

static inline uint16_t to_5551(rgba_t c) {
	return ((c.r >> 3) << 11) | ((c.g >> 3) << 6) | ((c.b >> 3) << 1) | (c.a > 127 ? 1 : 0);
}

static void page_ensure(int page) {
	error_if(page >= PAGES_MAX, "Ran out of texture pages");
	if (page_alive[page]) {
		return;
	}
	bool ok = C3D_TexInit(&pages[page], PAGE_SIZE, PAGE_SIZE, GPU_RGBA5551);
	error_if(!ok, "C3D_TexInit failed for texture page %d", page);
	C3D_TexSetFilter(&pages[page], GPU_NEAREST, GPU_NEAREST);
	C3D_TexSetWrap(&pages[page], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
	memset(pages[page].data, 0, PAGE_SIZE * PAGE_SIZE * 2);
	page_alive[page] = true;
	page_dirty[page] = true;
}

static void texture_write(render_texture_t *t, rgba_t *pixels) {
	uint16_t *data = pages[t->page].data;
	int w = t->size.x, h = t->size.y;
	for (int y = -1; y <= h; y++) {
		int sy = clamp(y, 0, h - 1);
		for (int x = -1; x <= w; x++) {
			int sx = clamp(x, 0, w - 1);
			data[page_offset(t->x + x, t->y + y)] = to_5551(pixels[sy * w + sx]);
		}
	}
	page_dirty[t->page] = true;
}

uint16_t render_texture_create(uint32_t width, uint32_t height, rgba_t *pixels) {
	error_if(textures_len >= TEXTURES_MAX, "TEXTURES_MAX reached");
	error_if(width + 2 > PAGE_SIZE || height + 2 > PAGE_SIZE, "Texture too large %dx%d", width, height);

	packer_t before = packer;
	int bw = width + 2, bh = height + 2;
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
	t->x = packer.x + 1;
	t->y = packer.y + 1;
	t->before = before;
	packer.x += bw;
	packer.shelf_h = max(packer.shelf_h, bh);

	texture_write(t, pixels);
	return index;
}

vec2i_t render_texture_size(uint16_t texture_index) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	return textures[texture_index].size;
}

void render_texture_replace_pixels(int16_t texture_index, rgba_t *pixels) {
	error_if(texture_index >= textures_len, "Invalid texture %d", texture_index);
	texture_write(&textures[texture_index], pixels);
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
