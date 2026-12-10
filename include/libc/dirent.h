#pragma once

#ifdef __cplusplus
extern "C" {
#endif

struct dirent {
    char d_name[64];
};

typedef struct krnl_dir DIR;

DIR* opendir(const char* path);
struct dirent* readdir(DIR* dirp);
int closedir(DIR* dirp);

#ifdef __cplusplus
}
#endif
