#include "libc/dirent.h"
#include "libc/stdio.h"
#include "libc/string.h"

namespace {

void walk(const char* base, int depth) {
    if (depth > 8) return;
    DIR* d = opendir(base);
    if (!d) return;
    while (struct dirent* de = readdir(d)) {
        char ename[64]{};
        size_t el = strlen(de->d_name);
        if (el >= sizeof(ename)) el = sizeof(ename) - 1;
        memcpy(ename, de->d_name, el);
        ename[el] = '\0';
        const bool is_dir = (de->d_type == DT_DIR) || (el > 0 && ename[el - 1] == '/');
        if (el > 0 && ename[el - 1] == '/') ename[--el] = '\0';
        if (el == 0 || strcmp(ename, ".") == 0 || strcmp(ename, "..") == 0) continue;

        for (int i = 0; i < depth; ++i) printf("|   ");
        printf("|-- %s%s\n", ename, is_dir ? "/" : "");

        if (is_dir) {
            char full[192];
            const size_t bl = strlen(base);
            if (bl > 0 && base[bl - 1] == '/') snprintf(full, sizeof(full), "%s%s", base, ename);
            else snprintf(full, sizeof(full), "%s/%s", base, ename);
            walk(full, depth + 1);
        }
    }
    closedir(d);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* root = (argc >= 2) ? argv[1] : ".";
    printf("%s\n", root);
    walk(root, 0);
    return 0;
}
