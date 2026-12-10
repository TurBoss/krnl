#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define O_RDONLY 0x01
#define O_WRONLY 0x02
#define O_RDWR   0x03
#define O_CREAT  0x04
#define O_APPEND 0x08
#define O_TRUNC  0x10

int open(const char* path, int flags);

#ifdef __cplusplus
}
#endif
