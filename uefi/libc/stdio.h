#pragma once
#include <stddef.h>
#include <stdarg.h>
#include <sys/types.h>
typedef struct uv_FILE FILE;
extern FILE *stdin, *stdout, *stderr;
#define EOF (-1)
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
int printf(const char *, ...);
int fprintf(FILE *, const char *, ...);
int snprintf(char *, size_t, const char *, ...);
int vsnprintf(char *, size_t, const char *, va_list);
int vfprintf(FILE *, const char *, va_list);
int sscanf(const char *, const char *, ...);
int fputs(const char *, FILE *);
int fflush(FILE *);
int fclose(FILE *);
FILE *fdopen(int, const char *);
FILE *fopen(const char *, const char *);
size_t fread(void *, size_t, size_t, FILE *);
size_t fwrite(const void *, size_t, size_t, FILE *);
#define _IONBF 2
int setvbuf(FILE *, char *, int, size_t);
