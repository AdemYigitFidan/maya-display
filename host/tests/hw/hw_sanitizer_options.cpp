// Compiled into the hw test binaries only. These binaries carry file
// capabilities (setcap), which makes the process non-dumpable: it cannot read
// its own /proc/self/environ, so ASAN_OPTIONS/LSAN_OPTIONS from the environment
// never reach the sanitizer, and LeakSanitizer then dies with a fatal error
// ("does not work under ptrace") and a non-zero exit. Baking the option in works
// regardless. ASan/UBSan stay active; fd/GEM leaks are covered by
// HwCapture.NoFdLeak1000Captures.
#if defined(__SANITIZE_ADDRESS__)
extern "C" const char *__asan_default_options() { return "detect_leaks=0"; }
extern "C" const char *__lsan_default_options() { return "detect_leaks=0"; }
#endif
