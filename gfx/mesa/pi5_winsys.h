#pragma once
int pi5_drm_open(void);
void pi5_drm_close(void);
const char *pi5_drm_error(void);
unsigned pi5_drm_submits(void);
int pi5_drm_last_status(void);
