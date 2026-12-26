// Un seul fil ici : le reste de l'ABI pthread ne sert à rien.
#define S(n) int n() { return 0; }
S(pthread_create) S(pthread_join) S(pthread_mutex_init) S(pthread_mutex_destroy) S(pthread_mutex_lock)
S(pthread_mutex_unlock) S(pthread_cond_init) S(pthread_cond_destroy) S(pthread_cond_wait)
S(pthread_cond_signal) S(pthread_cond_broadcast) S(pthread_once_unused) S(pthread_attr_init)
S(pthread_attr_destroy) S(pthread_attr_setstacksize) S(sched_getaffinity)
int pthread_once(int* o, void (*f)(void)) { if (!*o) { *o = 1; f(); } return 0; }
void* __aeabi_read_tp() { static char tls[1024]; return tls; }
// Fichiers : appels système « semihosting » de l'émulateur, à la place de ceux de la console.
#include <sys/reent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
static int semi(int op, const void* arg) {
    register int r0 __asm__("r0") = op;
    register const void* r1 __asm__("r1") = arg;
    __asm__ volatile("svc 0x123456" : "+r"(r0) : "r"(r1) : "memory");
    return r0;
}
static int pos[64], handle[64];
int _open_r(struct _reent* r, const char* path, int flags, int mode) {
    int m = (flags & O_ACCMODE) == O_RDONLY ? 1 : (flags & O_APPEND) ? 9 : (flags & O_TRUNC) ? 5 : 3;  // rb, ab, wb, r+b
    int a[3] = {(int)path, m, (int)strlen(path)};
    int h = semi(1, a);
    if (h < 0 && (flags & O_CREAT) && m == 3) { a[1] = 7; h = semi(1, a); }
    if (h < 0) { r->_errno = 2; return -1; }
    for (int fd = 3; fd < 64; fd++) if (!handle[fd]) { handle[fd] = h + 1; pos[fd] = 0; return fd; }
    return -1;
}
int _close_r(struct _reent* r, int fd) { if (fd > 2) { int a = handle[fd] - 1; semi(2, &a); handle[fd] = 0; } return 0; }
_ssize_t _read_r(struct _reent* r, int fd, void* buf, size_t n) {
    int a[3] = {handle[fd] - 1, (int)buf, (int)n}; int left = semi(6, a);
    pos[fd] += n - left; return n - left;
}
_ssize_t _write_r(struct _reent* r, int fd, const void* buf, size_t n) {
    if (fd <= 2) { static int out; if (!out) { int o[3] = {(int)":tt", 4, 3}; out = semi(1, o) + 1; }
        int a[3] = {out - 1, (int)buf, (int)n}; semi(5, a); return n; }
    int a[3] = {handle[fd] - 1, (int)buf, (int)n}; int left = semi(5, a);
    pos[fd] += n - left; return n - left;
}
_off_t _lseek_r(struct _reent* r, int fd, _off_t off, int whence) {
    if (fd <= 2) return 0;
    if (whence == SEEK_CUR) off += pos[fd];
    if (whence == SEEK_END) { int a = handle[fd] - 1; off += semi(12, &a); }
    int a[2] = {handle[fd] - 1, (int)off};
    if (semi(10, a) < 0) return -1;
    return pos[fd] = off;
}
int _fstat_r(struct _reent* r, int fd, struct stat* st) {
    memset(st, 0, sizeof *st);
    st->st_mode = fd <= 2 ? S_IFCHR : S_IFREG;
    st->st_blksize = 4096;
    if (fd > 2) { int a = handle[fd] - 1; st->st_size = semi(12, &a); }
    return 0;
}
int _isatty_r(struct _reent* r, int fd) { return fd <= 2; }
