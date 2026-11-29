#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>

// Native grandchild only: checks inherited environment and the real Win32 temp
// file API. No production code, device aliases, or external output locations.
int main(int argc, char** argv)
{
    if (argc != 2) return 2;
    unsigned checks = 0;
    for (const char* name : { "TMP", "TEMP", "TMPDIR", "PYTHONDONTWRITEBYTECODE" }) {
        char value[32768]{};
        if (!GetEnvironmentVariableA(name, value, sizeof(value))) return 3;
        const char* expected = std::strcmp(name, "PYTHONDONTWRITEBYTECODE") == 0 ? "1" : argv[1];
        if (std::strcmp(value, expected) != 0) return 4;
        ++checks;
    }
    char temporary[MAX_PATH]{};
    if (!GetTempPathA(MAX_PATH, temporary)) return 5;
    const size_t length = std::strlen(argv[1]);
    if (std::strncmp(temporary, argv[1], length) != 0 || temporary[length] != '\\') return 6;
    ++checks;
    char created[MAX_PATH]{};
    if (!GetTempFileNameA(temporary, "lgr", 0, created)) return 7;
    if (std::strncmp(created, temporary, std::strlen(temporary)) != 0) return 8;
    ++checks;
    std::printf("NATIVE_ENVIRONMENT_CHECKS=%u EXIT=0 CREATED_TEMP=%s\n", checks, created);
    return 0;
}
