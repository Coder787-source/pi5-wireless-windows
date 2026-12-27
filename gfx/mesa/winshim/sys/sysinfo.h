#pragma once
#include <windows.h>
struct sysinfo { unsigned long long totalram; unsigned mem_unit; };
static inline int sysinfo(struct sysinfo *info) {
    MEMORYSTATUSEX m; m.dwLength = sizeof(m);
    if (!GlobalMemoryStatusEx(&m)) return -1;
    info->totalram = m.ullTotalPhys; info->mem_unit = 1; return 0;
}
