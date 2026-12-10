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
char* getenv(const char* name);
int setenv(const char* name, const char* value, int overwrite);
void exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
