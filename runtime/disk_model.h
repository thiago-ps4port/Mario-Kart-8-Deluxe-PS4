// A console's hard disk for tests on the PC (platform_linux.c, ps4/ps4_shim_linux.c): FF_DISK=<ms>,<MiB/s>[,<open ms>]
// makes opening a file for reading and reading from it take what they take there. One head, reads wait in turn, a MiB of
// each at a time: a seek of <ms> when a read does not go on where the last one ended (a short way ahead: the time to
// pass over it), then the data at that rate. Opening a file takes <open ms> and moves the head away.
// 9,108 is near a console's log of a game with one big file (3,080 RomFS reads, 699 MiB in 25.8 s), 14,100,14 near one of a
// game with thousands of files (28 ms a file and 10 ms a MiB: 169 files, 48 MiB in 5.8 s).
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static struct { int state; double seek, rate, open; uint64_t file, at; double free; pthread_mutex_t lock; } dm = {.lock = PTHREAD_MUTEX_INITIALIZER};

static double dm_now(void) {   // ms
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
static int dm_on(void) {
    if (!dm.state) {
        const char *e = getenv("FF_DISK");
        if (!e) e = getenv("NX2J_DISK");
        dm.state = e && sscanf(e, "%lf,%lf,%lf", &dm.seek, &dm.rate, &dm.open) >= 2 && dm.rate > 0 ? 1 : 2;
    }
    return dm.state == 1;
}
static void dm_wait(double until) {
    for (double left; (left = until - dm_now()) > 0;)
        nanosleep(&(struct timespec){(time_t)(left / 1e3), (long)((left - 1e3 * (double)(long)(left / 1e3)) * 1e6)}, NULL);
}
static double dm_book(uint64_t file, uint64_t off, uint64_t n) {   // n 0: opening it. When it is done
    pthread_mutex_lock(&dm.lock);
    const double over = off > dm.at ? (double)(off - dm.at) / 1048576.0 / dm.rate * 1e3 : dm.seek, now = dm_now();
    double ms = n ? (double)n / 1048576.0 / dm.rate * 1e3 : dm.open;
    if (n && (dm.file != file || off != dm.at)) ms += dm.file == file && over < dm.seek ? over : dm.seek;
    dm.free = (dm.free > now ? dm.free : now) + ms;
    dm.file = n ? file : 0, dm.at = off + n;
    const double done = dm.free;
    pthread_mutex_unlock(&dm.lock);
    return done;
}
static inline void dm_opened(void) {
    if (dm_on() && dm.open > 0) dm_wait(dm_book(0, 0, 0));
}
static ssize_t dm_pread(int fd, void *buf, size_t n, off_t off) {
    struct stat st;
    if (!n || !dm_on() || fstat(fd, &st) || off >= st.st_size) return pread(fd, buf, n, off);
    if (n > 1u << 20) n = 1u << 20;   // (the caller asks for the rest)
    if (n > (size_t)(st.st_size - off)) n = (size_t)(st.st_size - off);
    const double done = dm_book(st.st_ino, (uint64_t)off, n);
    const ssize_t r = pread(fd, buf, n, off);
    dm_wait(done);
    return r;
}
