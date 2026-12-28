/* Scanout sharing with a separate display controller is Linux-only. */
#include <stddef.h>
#include "renderonly/renderonly.h"
void renderonly_scanout_destroy(struct renderonly_scanout *scanout, struct renderonly *ro) { (void)scanout; (void)ro; }
struct renderonly_scanout *renderonly_create_gpu_import_for_resource(struct pipe_resource *rsc, struct renderonly *ro,
                                                                     struct winsys_handle *out_handle)
{ (void)rsc; (void)ro; (void)out_handle; return NULL; }
