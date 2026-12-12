// Minimal POSIX system call wrapper declarations
// Copyright (C) 2026 René Rebe <rene@exactco.de>
// SPDX-License-Identifier: GPL-2.0-only

#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _KRNL_SSIZE_T_DEFINED
#define _KRNL_SSIZE_T_DEFINED
typedef int32_t ssize_t;
#endif
typedef int32_t pid_t;

ssize_t read(int fd, void* buf, size_t count);
ssize_t write(int fd, const void* buf, size_t count);
ssize_t pread(int fd, void* buf, size_t count, size_t offset);
ssize_t pwrite(int fd, const void* buf, size_t count, size_t offset);
ssize_t readfile(int dirfd, const char* pathname, void* buf, size_t count, int flags);
ssize_t writefile(int dirfd, const char* pathname, const void* buf, size_t count, int flags);
int close(int fd);
int dup2(int oldfd, int newfd);
int chdir(const char* path);
char* getcwd(char* buf, size_t size);
int unlink(const char* path);
int rename(const char* oldpath, const char* newpath);
int symlink(const char* target, const char* linkpath);
int fsync(int fd);
void sync(void);
int pipe(int fds[2]);
pid_t fork(void);
int execv(const char* path, char* const argv[]);
int execve(const char* path, char* const argv[], char* const envp[]);
pid_t getpid(void);
int kill(pid_t pid, int sig);
unsigned int sleep(unsigned int seconds);
int usleep(uint32_t usec);
void _exit(int status) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
