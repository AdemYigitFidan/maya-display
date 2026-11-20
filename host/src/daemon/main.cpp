#include <cstdio>
#include <cstring>

#include "maya_proto.h"

#ifndef MAYA_VERSION
#define MAYA_VERSION "0.0.0"
#endif

namespace {
void print_usage(std::FILE *out) {
    std::fprintf(out, "Usage: maya-hostd [--version | --help]\n"
                      "  --version  print version and exit\n"
                      "  --help     print this help and exit\n");
}
} // namespace

int main(int argc, char **argv) {
    if (argc == 1) {
        std::fprintf(stderr, "maya-hostd: not implemented until S08\n");
        return 1;
    }
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("maya-hostd %s (maya-proto %u)\n", MAYA_VERSION, MAYA_PROTO_VERSION);
            return 0;
        }
        if (std::strcmp(argv[i], "--help") == 0) {
            print_usage(stdout);
            return 0;
        }
        std::fprintf(stderr, "maya-hostd: unknown argument '%s'\n", argv[i]);
        print_usage(stderr);
        return 2;
    }
    return 2;
}
