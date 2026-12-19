#ifndef T2_GL_COMPAT_H
#define T2_GL_COMPAT_H
#include <stdio.h>
#include <stdlib.h>
#ifdef __cplusplus
extern "C" {
#endif
void *t2_gl_get_proc(const char *name);
#ifdef __cplusplus
}
#endif
#define LOG_NOTE 0
#define LOG_WARNING 1
#define LOG_ERROR 2
#define sysLogPrintf(level, ...) do { (void)(level); fprintf(stderr, __VA_ARGS__); } while (0)
#define sysFatalError(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
static inline int sysArgCheck(const char *a) { (void)a; return 0; }
static inline const char *sysArgGetString(const char *a) { (void)a; return 0; }
#endif
