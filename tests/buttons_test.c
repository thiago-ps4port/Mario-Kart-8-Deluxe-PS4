// For test_buttons.py: loads a RomFS as the game's file service does, with runtime/buttons.c in it, and writes the whole
// image to a file, read in pieces of an uneven size. Then reads at any places, which must give the same.
// buttons_test <folder of romfs_index.bin> <RomFS tree> <out>
#include <stdarg.h>

#include "fs.c"
#include "services_host.h"
#include "npdm.h"

RtNacp rt_nacp;   // (fs.c looks for add-on content by it: none here)

static RtConfig g_cfg;
unsigned rt_trace;
const RtConfig *rt_config(void) { return &g_cfg; }
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    puts("");
    va_end(ap);
}
void rt_fatal(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    puts("");
    exit(2);
}
// what gfx/pipe_ahead.c hears of the file the game streams from
static uint64_t g_streamed, g_stream_end;
void ahead_rom_read(uint64_t off, uint64_t n) {
    g_streamed += n;
    if (off + n > g_stream_end) g_stream_end = off + n;
}
int host_input_confirm_is_circle(void) { return getenv("CIRCLE") != NULL; }
const void *ipc_arg(const IpcRequest *rq, uint32_t off, uint32_t n) { (void)rq, (void)off, (void)n; abort(); }
void *ipc_guest(uint64_t a, uint64_t n) { (void)a, (void)n; abort(); }
IpcBuffer ipc_in_buf(const IpcRequest *rq, int i) { (void)rq, (void)i; abort(); }
IpcBuffer ipc_out_buf(const IpcRequest *rq, int i) { (void)rq, (void)i; abort(); }
void ipc_out(IpcResponse *rs, const void *p, uint32_t n) { (void)rs, (void)p, (void)n; abort(); }
void ipc_out_object(IpcResponse *rs, IpcObject *o) { (void)rs, (void)o; abort(); }
void ipc_unimplemented(IpcObject *o, const IpcRequest *rq, IpcResponse *rs) { (void)o, (void)rq, (void)rs; abort(); }
IpcObject *ipc_object_new(const char *name, IpcHandler h, void *state, void (*close)(void *)) {
    (void)name, (void)h, (void)state, (void)close;
    abort();
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    g_cfg.romfs = argv[1], g_cfg.romfs_root = argv[2], g_cfg.save = "/nonexistent/save";
    if (!rom_load()) return 3;
    FILE *out = fopen(argv[3], "w+b");
    static uint8_t b[70001], again[sizeof b];
    // a file begun, and time for the read-ahead's thread to fetch the rest: what follows is to find what it holds
    uint64_t data;
    rom_read(72, (uint8_t *)&data, sizeof data);
    rom_read(data, b, 1);
    for (int i = 0; i < 1000 && ahead_on() && !fs_cache_bytes(); i++) plat_sleep_ns(10000000);
    for (uint64_t at = 0; at < g_rom_size; at += sizeof b) {
        const uint64_t n = g_rom_size - at < sizeof b ? g_rom_size - at : sizeof b;
        rom_read(at, b, n);
        fwrite(b, 1, n, out);
    }
    printf("streamed %llu bytes, the last at %llu\n", (unsigned long long)g_streamed, (unsigned long long)g_stream_end);
    srand(1);
    for (int i = 0; i < 600; i++) {
        const uint64_t at = (uint64_t)rand() % g_rom_size, most = i % 2 ? sizeof b : 5000;
        uint64_t n = 1 + (uint64_t)rand() % most;
        if (n > g_rom_size - at) n = g_rom_size - at;
        rom_read(at, b, n);
        if (fseek(out, (long)at, SEEK_SET) || fread(again, 1, n, out) != n || memcmp(b, again, n)) return 4;
    }
    printf("cache %llu MiB\n", (unsigned long long)(fs_cache_bytes() >> 20));
    return fclose(out) != 0;
}
