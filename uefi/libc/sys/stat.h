#pragma once
#include <sys/types.h>
struct stat { off_t st_size; mode_t st_mode; };
int fstat(int, struct stat *);
int stat(const char *, struct stat *);
