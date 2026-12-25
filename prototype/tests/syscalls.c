// Appels système Linux minimaux pour exécuter un binaire devkitARM sous qemu-arm.
#include <sys/reent.h>
#include <sys/stat.h>
#include <stddef.h>
static long sys(long n, long a, long b, long c) {
    register long r7 __asm__("r7") = n, r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}
static char heap[HEAP_MB * 1024 * 1024] __attribute__((aligned(16)));
long emu_used, emu_peak;
void* _sbrk_r(struct _reent* r, ptrdiff_t n) { if (emu_used + n > (long)sizeof heap) return (void*)-1; void* p = heap + emu_used; emu_used += n; if (emu_used > emu_peak) emu_peak = emu_used; return p; }
_ssize_t _write_r(struct _reent* r, int fd, const void* b, size_t n) { return sys(4, fd, (long)b, n); }
_ssize_t _read_r(struct _reent* r, int fd, void* b, size_t n) { return sys(3, fd, (long)b, n); }
int _open_r(struct _reent* r, const char* p, int f, int m) { return sys(5, (long)p, 0, 0); }
int _close_r(struct _reent* r, int fd) { return sys(6, fd, 0, 0); }
_off_t _lseek_r(struct _reent* r, int fd, _off_t o, int w) { return sys(19, fd, o, w); }
int _fstat_r(struct _reent* r, int fd, struct stat* s) { *s = (struct stat){0}; s->st_mode = fd <= 2 ? S_IFCHR : S_IFREG; return 0; }
int _isatty_r(struct _reent* r, int fd) { return fd <= 2; }
int _stat_r(struct _reent* r, const char* p, struct stat* s) { return -1; }
void __attribute__((noreturn)) _exit(int c) { for (;;) sys(248, c, 0, 0); }
