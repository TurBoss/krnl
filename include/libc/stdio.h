#pragma once
#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

int vsnprintf(char* buf, size_t cap, const char* fmt, va_list ap);
int snprintf(char* buf, size_t cap, const char* fmt, ...);
int puts(const char* s);

#ifdef __cplusplus
}
#endif
