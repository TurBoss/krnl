#include "libc/dirent.h"
#include "libc/stdio.h"
#include "libc/string.h"
#include "libc/sys/stat.h"

namespace {

unsigned int sum_dir(const char* base, int depth) {
    if (depth > 8) return 0;
    unsigned int total = 0;
    DIR* d = opendir(base);
    if (!d) return 0;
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

        if (is_dir) {
            total += sum_dir(full, depth + 1);
        } else {
            struct stat st{};
            if (stat(full, &st) == 0) total += static_cast<unsigned int>(st.st_size);
        }
    }
    closedir(d);
    return total;
}

} // namespace

extern "C" int main(int argc, char** argv) {
    const char* root = (argc >= 2) ? argv[1] : ".";
    struct stat st{};
    if (stat(root, &st) == 0 && !S_ISDIR(st.st_mode)) {
        printf("%u %s\n", static_cast<unsigned int>(st.st_size), root);
        return 0;
    }
    const unsigned int bytes = sum_dir(root, 0);
    printf("%u %s\n", bytes, root);
    return 0;
}
