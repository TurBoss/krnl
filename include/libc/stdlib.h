#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void* malloc(size_t size);
void* calloc(size_t nmemb, size_t size);
void* realloc(void* ptr, size_t size);
void free(void* ptr);
int atoi(const char* s);
void exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
