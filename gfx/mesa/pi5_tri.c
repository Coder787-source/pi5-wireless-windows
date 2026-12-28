/* Draws one triangle with Mesa's V3D driver and checks the pixels. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "cso_cache/cso_context.h"
#include "util/u_inlines.h"
#include "util/u_draw_quad.h"
#include "util/u_simple_shaders.h"
#include "util/u_memory.h"
#include "util/driconf.h"
#include "util/xmlconfig.h"
#include "v3d/v3d_screen.h"
#include "pi5_winsys.h"

#define SIZE 256
static const driOptionDescription options_list[] = {
#include "v3d/driinfo_v3d.h"
};

/* Prints the call chain of a crash as offsets into this program. */
static LONG WINAPI crashed(EXCEPTION_POINTERS *e)
{
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    CONTEXT c = *e->ContextRecord;
    printf("CRASH code %08lx access %llu at address %llx\n", e->ExceptionRecord->ExceptionCode,
           (unsigned long long)e->ExceptionRecord->ExceptionInformation[0],
           (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
    for (int i = 0; i < 24 && c.Pc; ++i) {
        DWORD64 module = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Pc, &module, NULL);
        printf("frame %d: %llx %s\n", i, (unsigned long long)(c.Pc - (module ? module : (DWORD64)base)),
               module == (DWORD64)base ? "exe" : "system");
        if (!f) { if (c.Pc == c.Lr) break; c.Pc = c.Lr; continue; }
        void *handler; DWORD64 frame;
        RtlVirtualUnwind(0, module, c.Pc, f, &c, &handler, &frame, NULL);
    }
    fflush(stdout);
    ExitProcess(3);
}
static void say(const char *s) { printf("%s\n", s); fflush(stdout); }

int main(void)
{
    SetUnhandledExceptionFilter(crashed);
    int fd = pi5_drm_open();
    if (fd < 0) { printf("FAIL: %s\n", pi5_drm_error()); return 1; }
    say("kernel interface: open");

    driOptionCache info = {0}, cache = {0};
    driParseOptionInfo(&info, options_list, ARRAY_SIZE(options_list));
    struct pipe_screen_config config = {0};
    config.options = &cache; config.options_info = &info;
    struct pipe_screen *screen = v3d_screen_create(fd, &config, NULL);
    if (!screen) { printf("FAIL: no screen: %s\n", pi5_drm_error()); return 1; }
    printf("screen: %s\n", screen->get_name(screen)); fflush(stdout);
    struct pipe_context *pipe = screen->context_create(screen, NULL, 0);
    if (!pipe) { say("FAIL: no context"); return 1; }
    struct cso_context *cso = cso_create_context(pipe, 0);

    struct pipe_resource t = {0};
    t.target = PIPE_TEXTURE_2D; t.format = PIPE_FORMAT_B8G8R8A8_UNORM;
    t.width0 = t.height0 = SIZE; t.depth0 = 1; t.array_size = 1;
    t.bind = PIPE_BIND_RENDER_TARGET;
    struct pipe_resource *target = screen->resource_create(screen, &t);

    static const float vertices[3][2][4] = {
        {{ 0.0f, -0.8f, 0, 1}, {1, 0, 0, 1}},
        {{-0.8f,  0.8f, 0, 1}, {1, 0, 0, 1}},
        {{ 0.8f,  0.8f, 0, 1}, {1, 0, 0, 1}},
    };
    struct pipe_resource *vbuf = pipe_buffer_create(screen, PIPE_BIND_VERTEX_BUFFER,
                                                    PIPE_USAGE_DEFAULT, sizeof(vertices));
    if (!target || !vbuf) { say("FAIL: no buffers"); return 1; }
    pipe_buffer_write(pipe, vbuf, 0, sizeof(vertices), vertices);

    const enum tgsi_semantic names[2] = {TGSI_SEMANTIC_POSITION, TGSI_SEMANTIC_COLOR};
    const unsigned indexes[2] = {0, 0};
    void *vs = util_make_vertex_passthrough_shader(pipe, 2, names, indexes, false);
    void *fs = util_make_fragment_passthrough_shader(pipe, TGSI_SEMANTIC_COLOR,
                                                     TGSI_INTERPOLATE_PERSPECTIVE, true);
    say("shaders: created");

    struct pipe_blend_state blend = {0}; blend.rt[0].colormask = PIPE_MASK_RGBA;
    struct pipe_depth_stencil_alpha_state dsa = {0};
    struct pipe_rasterizer_state rast = {0};
    rast.cull_face = PIPE_FACE_NONE; rast.half_pixel_center = 1; rast.bottom_edge_rule = 1;
    rast.depth_clip_near = 1; rast.depth_clip_far = 1;
    struct pipe_viewport_state vp = {0};
    vp.scale[0] = vp.scale[1] = SIZE / 2.0f; vp.scale[2] = 0.5f;
    vp.translate[0] = vp.translate[1] = SIZE / 2.0f; vp.translate[2] = 0.5f;
    vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X; vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
    vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z; vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
    struct pipe_framebuffer_state fb = {0};
    fb.width = fb.height = SIZE; fb.nr_cbufs = 1;
    fb.cbufs[0].format = target->format; fb.cbufs[0].texture = target;
    struct cso_velems_state velems = {0};
    velems.count = 2;
    for (int i = 0; i < 2; ++i) {
        velems.velems[i].src_offset = i * 16; velems.velems[i].src_stride = 32;
        velems.velems[i].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
    }
    cso_set_framebuffer(cso, &fb);
    cso_set_blend(cso, &blend);
    cso_set_depth_stencil_alpha(cso, &dsa);
    cso_set_rasterizer(cso, &rast);
    cso_set_viewport(cso, &vp);
    cso_set_fragment_shader_handle(cso, fs);
    cso_set_vertex_shader_handle(cso, vs);
    cso_set_vertex_elements(cso, &velems);

    union pipe_color_union blue = {{0.0f, 0.0f, 1.0f, 1.0f}};
    pipe->clear(pipe, PIPE_CLEAR_COLOR, ~0u, 0xff, NULL, &blue, 0.0, 0);
    util_draw_vertex_buffer(pipe, cso, vbuf, 0, MESA_PRIM_TRIANGLES, 3, 2); /* vertices, attributes */
    say("draw: recorded");
    pipe->flush(pipe, NULL, 0);
    say("draw: flushed");

    struct pipe_transfer *transfer = NULL;
    const uint8_t *map = pipe_texture_map(pipe, target, 0, 0, PIPE_MAP_READ, 0, 0, SIZE, SIZE, &transfer);
    if (!map) { say("FAIL: cannot read the picture back"); return 1; }
    uint32_t center, corner; unsigned red = 0, blueish = 0;
    memcpy(&center, map + (SIZE / 2) * transfer->stride + (SIZE / 2) * 4, 4);
    memcpy(&corner, map + 2 * transfer->stride + 2 * 4, 4);
    FILE *bmp = fopen("triangle.bmp", "wb");
    if (bmp) {
        uint32_t data = SIZE * SIZE * 4;
        uint8_t h[54] = {'B', 'M'};
        uint32_t v[] = {54 + data, 0, 54, 40, SIZE, (uint32_t)-SIZE};
        memcpy(h + 2, v, sizeof(v)); h[26] = 1; h[28] = 32;
        fwrite(h, 1, sizeof(h), bmp);
    }
    for (int y = 0; y < SIZE; ++y) {
        const uint8_t *row = map + (size_t)y * transfer->stride;
        if (bmp) fwrite(row, 4, SIZE, bmp);
        for (int x = 0; x < SIZE; ++x) {
            uint32_t p; memcpy(&p, row + x * 4, 4);
            red += p == 0xffff0000u; blueish += p == 0xff0000ffu;
        }
    }
    if (bmp) fclose(bmp);
    pipe_texture_unmap(pipe, transfer);
    printf("center %08x, corner %08x, red pixels %u, blue pixels %u, jobs %u\n",
           center, corner, red, blueish, pi5_drm_submits());
    int ok = center == 0xffff0000u && corner == 0xff0000ffu && !pi5_drm_last_status() && pi5_drm_submits();
    say(ok ? "PASS: Mesa drew the triangle on the GPU" : "FAIL: the picture is wrong");

    cso_destroy_context(cso);
    pipe->delete_vs_state(pipe, vs); pipe->delete_fs_state(pipe, fs);
    pipe_resource_reference(&vbuf, NULL); pipe_resource_reference(&target, NULL);
    pipe->destroy(pipe); screen->destroy(screen);
    pi5_drm_close();
    return ok ? 0 : 1;
}
