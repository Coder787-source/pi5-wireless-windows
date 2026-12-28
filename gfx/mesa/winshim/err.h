#pragma once
#include <stdio.h>
#include <stdlib.h>
#define warnx(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define warn(...) warnx(__VA_ARGS__)
#define errx(code, ...) do { warnx(__VA_ARGS__); exit(code); } while (0)
#define err(code, ...) errx(code, __VA_ARGS__)
