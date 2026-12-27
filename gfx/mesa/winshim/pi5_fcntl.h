#pragma once
/* Sync files are never created on this port, so there is nothing to duplicate. */
#define F_DUPFD_CLOEXEC 1030
static inline int fcntl(int fd, int cmd, ...) { (void)fd; (void)cmd; return -1; }
