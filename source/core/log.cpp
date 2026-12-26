#include "log.hpp"
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include "sync.hpp"

namespace {
Mutex gMutex;
FILE* gFile = nullptr;
time_t gStart = 0;
int gLines = 0;
}

void logOpen(const std::string& file) {
    Lock lock(gMutex);
    if (gFile) fclose(gFile);
    // Recommencé à chaque lancement ; le précédent est gardé, pour un incident passé.
    std::string old = file + ".old.txt";
    remove(old.c_str());
    rename(file.c_str(), old.c_str());
    gFile = fopen(file.c_str(), "w");
    gStart = time(nullptr);
    gLines = 0;
}

void logf(const char* format, ...) {
    Lock lock(gMutex);
    if (!gFile || gLines > 3000) return;
    fprintf(gFile, "%4ld ", long(time(nullptr) - gStart));
    va_list args;
    va_start(args, format);
    vfprintf(gFile, format, args);
    va_end(args);
    fputc('\n', gFile);
    fflush(gFile);
    gLines++;
}
