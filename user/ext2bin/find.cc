#include "libc/dirent.h"
#include "libc/stdio.h"
#include "libc/string.h"

namespace {

bool name_match(const char* pat, const char* name) {
    if (!pat) return true;
    const size_t pl = strlen(pat);
    const size_t nl = strlen(name);
    if (pl == 1 && pat[0] == '*') return true;
    if (pl > 0 && pat[0] == '*' && pat[pl - 1] == '*' && pl > 2) {
        char mid[64]{};
        size_t ml = pl - 2;
        if (ml >= sizeof(mid)) ml = sizeof(mid) - 1;
        memcpy(mid, pat + 1, ml);
        mid[ml] = '\0';
        for (size_t i = 0; i + ml <= nl; ++i) {
            if (strncmp(name + i, mid, ml) == 0) return true;
        }
        return false;
    }
    if (pl > 0 && pat[pl - 1] == '*') {
        return strncmp(name, pat, pl - 1) == 0;
    }
    if (pl > 0 && pat[0] == '*') {
        return nl >= pl - 1 && strcmp(name + nl - (pl - 1), pat + 1) == 0;
    }
    return strcmp(name, pat) == 0;
}

void walk(const char* base, const char* pat, int depth) {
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

        char full[192];
        const size_t bl = strlen(base);
        if (bl > 0 && base[bl - 1] == '/') snprintf(full, sizeof(full), "%s%s", base, ename);
        else snprintf(full, sizeof(full), "%s/%s", base, ename);

        if (name_match(pat, ename)) {
            printf("%s\n", full);
        }
        if (is_dir) {
            walk(full, pat, depth + 1);
        }
    }
    closedir(d);
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* root = (argc >= 2) ? argv[1] : ".";
    const char* pat = nullptr;
    for (int i = 2; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "-name") == 0) {
            pat = argv[i + 1];
            break;
        }
    }
    if (!pat) printf("%s\n", root);
    walk(root, pat, 0);
    return 0;
}
