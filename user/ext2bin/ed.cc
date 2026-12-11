#include "libc/stdio.h"
#include "libc/stdlib.h"
#include "libc/string.h"
#include "libc/unistd.h"

namespace {

constexpr int kMaxLines = 256;
constexpr int kMaxLineLen = 512;

struct Buffer {
    char* lines[kMaxLines]{};
    int count = 0;
    int cur = 0;
    char path[256]{};
};

char* dup_line(const char* s, size_t n) {
    char* p = static_cast<char*>(malloc(n + 1));
    if (!p) return nullptr;
    if (n > 0) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void clear_buf(Buffer& b) {
    for (int i = 0; i < b.count; ++i) {
        free(b.lines[i]);
        b.lines[i] = nullptr;
    }
    b.count = 0;
    b.cur = 0;
}

bool insert_line(Buffer& b, int idx, const char* text, size_t len) {
    if (b.count >= kMaxLines) return false;
    if (idx < 0) idx = 0;
    if (idx > b.count) idx = b.count;
    char* copy = dup_line(text, len);
    if (!copy) return false;
    for (int i = b.count; i > idx; --i) b.lines[i] = b.lines[i - 1];
    b.lines[idx] = copy;
    ++b.count;
    b.cur = idx + 1;
    return true;
}

bool delete_line(Buffer& b, int idx) {
    if (idx < 0 || idx >= b.count) return false;
    free(b.lines[idx]);
    for (int i = idx; i + 1 < b.count; ++i) b.lines[i] = b.lines[i + 1];
    b.lines[b.count - 1] = nullptr;
    --b.count;
    if (b.cur > b.count) b.cur = b.count;
    return true;
}

bool load_file(Buffer& b, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return false;
    clear_buf(b);
    char line[kMaxLineLen];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) --len;
        if (!insert_line(b, b.count, line, len)) break;
    }
    fclose(f);
    return true;
}

int write_file(const Buffer& b, const char* path) {
    if (!path || path[0] == '\0') return -1;
    FILE* f = fopen(path, "w");
    if (!f) return -1;
    int total = 0;
    for (int i = 0; i < b.count; ++i) {
        const size_t len = strlen(b.lines[i]);
        if (len > 0) {
            if (fwrite(b.lines[i], 1, len, f) != len) {
                fclose(f);
                return -1;
            }
            total += static_cast<int>(len);
        }
        if (fwrite("\n", 1, 1, f) != 1) {
            fclose(f);
            return -1;
        }
        ++total;
    }
    fclose(f);
    return total;
}

const char* skip_ws(const char* p) {
    while (*p == ' ' || *p == '\t') ++p;
    return p;
}

bool parse_num(const char*& p, int& out) {
    p = skip_ws(p);
    if (*p < '0' || *p > '9') return false;
    int v = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        ++p;
    }
    out = v;
    return true;
}

void set_path(Buffer& b, const char* src) {
    size_t n = strlen(src);
    if (n >= sizeof(b.path)) n = sizeof(b.path) - 1;
    memcpy(b.path, src, n);
    b.path[n] = '\0';
}

// Returns false when the user quits ('q'), true otherwise.
bool exec_cmd(Buffer& b, const char* raw, bool interactive, bool& err) {
    const char* p = skip_ws(raw);
    if (*p == '\0' || *p == '#') return true;

    int line_no = -1;
    if (*p >= '0' && *p <= '9') parse_num(p, line_no);
    p = skip_ws(p);
    const char cmd = *p;
    if (cmd == '\0') {
        if (line_no >= 1 && line_no <= b.count) {
            b.cur = line_no;
            printf("%s\n", b.lines[line_no - 1]);
        } else {
            printf("?\n");
            err = true;
        }
        return true;
    }
    ++p;

    if (cmd == 'q') {
        return false;
    } else if (cmd == 'p' || cmd == 'n') {
        const bool numbered = (cmd == 'n');
        if (line_no >= 1) {
            if (line_no <= b.count) {
                if (numbered) printf("%d\t%s\n", line_no, b.lines[line_no - 1]);
                else printf("%s\n", b.lines[line_no - 1]);
                b.cur = line_no;
            } else {
                printf("?\n");
                err = true;
            }
        } else {
            for (int i = 0; i < b.count; ++i) {
                if (numbered) printf("%d\t%s\n", i + 1, b.lines[i]);
                else printf("%s\n", b.lines[i]);
            }
            if (b.count > 0) b.cur = b.count;
        }
    } else if (cmd == 'a') {
        const int pos = (line_no >= 0 && line_no <= b.count) ? line_no : b.count;
        if (*p == ':' || *p == ' ') {
            ++p;
            if (!insert_line(b, pos, p, strlen(p))) {
                printf("?\n");
                err = true;
            }
        } else if (interactive) {
            int cur_pos = pos;
            char in[kMaxLineLen];
            while (fgets(in, sizeof(in), stdin)) {
                size_t len = strlen(in);
                while (len > 0 && (in[len - 1] == '\n' || in[len - 1] == '\r')) --len;
                in[len] = '\0';
                if (strcmp(in, ".") == 0) break;
                if (!insert_line(b, cur_pos, in, len)) {
                    printf("?\n");
                    err = true;
                    break;
                }
                ++cur_pos;
            }
        } else {
            if (!insert_line(b, pos, "", 0)) {
                printf("?\n");
                err = true;
            }
        }
    } else if (cmd == 'i') {
        int target = line_no;
        if (target < 0) {
            if (!parse_num(p, target)) target = (b.cur > 0) ? b.cur : 1;
        }
        if (*p == ':' || *p == ' ') ++p;
        if (target < 1 || target > b.count + 1 || !insert_line(b, target - 1, p, strlen(p))) {
            printf("?\n");
            err = true;
        }
    } else if (cmd == 'c') {
        int target = line_no;
        if (target < 0) {
            if (!parse_num(p, target)) target = b.cur;
        }
        if (*p == ':' || *p == ' ') ++p;
        if (target < 1 || target > b.count) {
            printf("?\n");
            err = true;
        } else {
            char* copy = dup_line(p, strlen(p));
            if (!copy) {
                printf("?\n");
                err = true;
            } else {
                free(b.lines[target - 1]);
                b.lines[target - 1] = copy;
                b.cur = target;
            }
        }
    } else if (cmd == 'd') {
        int target = line_no;
        if (target < 0) {
            if (!parse_num(p, target)) target = b.cur;
        }
        if (target < 1 || !delete_line(b, target - 1)) {
            printf("?\n");
            err = true;
        }
    } else if (cmd == 'w') {
        p = skip_ws(p);
        if (*p != '\0') set_path(b, p);
        const int n = write_file(b, b.path);
        if (n < 0) {
            fprintf(stderr, "ed: cannot write %s\n", b.path[0] ? b.path : "(no file)");
            err = true;
        } else {
            printf("%d\n", n);
        }
    } else if (cmd == 'e') {
        p = skip_ws(p);
        if (*p != '\0') set_path(b, p);
        if (!load_file(b, b.path)) {
            fprintf(stderr, "ed: cannot open %s\n", b.path);
            err = true;
        } else {
            printf("%d lines\n", b.count);
        }
    } else if (cmd == 'h' || cmd == '?') {
        printf("commands: a[:text], i <n> <text>, c <n> <text>, d [n], p, n, w [file], e <file>, q\n");
    } else {
        printf("?\n");
        err = true;
    }
    return true;
}

}  // namespace

extern "C" int main(int argc, char** argv) {
    Buffer buf{};
    const char* script = nullptr;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-e") == 0 && i + 1 < argc) {
            script = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("usage: ed [file] [-e \"cmd;cmd;...\"]\n");
            return 0;
        } else if (buf.path[0] == '\0') {
            set_path(buf, argv[i]);
        }
    }

    if (buf.path[0] != '\0') {
        if (load_file(buf, buf.path) && !script) {
            printf("%d lines\n", buf.count);
        }
    }

    bool had_err = false;
    if (script) {
        const char* p = script;
        char cmd_buf[kMaxLineLen];
        while (*p != '\0') {
            size_t len = 0;
            while (*p != '\0' && *p != ';') {
                if (len + 1 < sizeof(cmd_buf)) cmd_buf[len++] = *p;
                ++p;
            }
            cmd_buf[len] = '\0';
            if (*p == ';') ++p;
            if (!exec_cmd(buf, cmd_buf, false, had_err)) break;
        }
    } else {
        char line[kMaxLineLen];
        while (fgets(line, sizeof(line), stdin)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) --len;
            line[len] = '\0';
            if (!exec_cmd(buf, line, true, had_err)) break;
        }
    }

    clear_buf(buf);
    return had_err ? 1 : 0;
}
