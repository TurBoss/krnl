#include "libc/unistd.h"

extern "C" int main(int /*argc*/, char** /*argv*/) {
    sync();
    return 0;
}
