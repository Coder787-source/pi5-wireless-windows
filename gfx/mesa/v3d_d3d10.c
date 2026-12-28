/* Connects Mesa's Direct3D 10 layer to the V3D driver. */
#include "gdikmt/gdikmt.h"
#include "pipe/p_screen.h"
#include "util/driconf.h"
#include "util/macros.h"
#include "util/xmlconfig.h"
#include "v3d/v3d_screen.h"
#include "v3d/v3d_context.h"
#include "v3d/v3d_resource.h"
#include "pi5_winsys.h"
#include <stdio.h>

static const driOptionDescription options_list[] = {
#include "v3d/driinfo_v3d.h"
};

struct pipe_screen *d3d10_create_screen(struct gdikmt_device *device);

struct pipe_screen *d3d10_create_screen(struct gdikmt_device *device)
{
    static driOptionCache info, cache;
    static int fd = -1, parsed;
    (void)device;
    if (fd < 0) fd = pi5_drm_open();
    if (fd < 0) { fprintf(stderr, "pi5: %s\n", pi5_drm_error()); return NULL; }
    if (!parsed) { driParseOptionInfo(&info, options_list, ARRAY_SIZE(options_list)); parsed = 1; }
    struct pipe_screen_config config = {0};
    config.options = &cache;
    config.options_info = &info;
    return v3d_screen_create(fd, &config, NULL);
}

/* Changes whenever the GPU or CPU writes the picture. */
uint64_t pi5_resource_writes(struct pipe_resource *resource)
{
    return v3d_resource(resource)->writes;
}

uint32_t pi5_resource_address(struct pipe_resource *resource, uint32_t *stride)
{
    struct v3d_resource *r = v3d_resource(resource);
    *stride = r->slices[0].stride;
    return r->bo->offset + r->slices[0].offset;
}
