#pragma once
int pi5_drm_open(void);
void pi5_drm_close(void);
const char *pi5_drm_error(void);
unsigned pi5_drm_submits(void);
int pi5_drm_last_status(void);

/* For sharing pictures with Windows. */
#include <stdint.h>
struct pipe_resource;
int pi5_status_alloc(volatile uint32_t **cpu, uint32_t *gpu);
void pi5_status_free(int slot);
uint64_t pi5_resource_writes(struct pipe_resource *resource);
uint32_t pi5_resource_address(struct pipe_resource *resource, uint32_t *stride);
