#include <defs.h>
#include <stdio.h>
#include <syscall.h>
#include <unistd.h>

// One bounded ecall per chunk prevents preemption between short printf characters.
struct output {
    char data[CONSOLE_CHUNK];
    size_t used;
    int total;
};

static void flush(struct output *out)
{
    if (out->used && out->total >= 0) {
        int n = sys_console_write(out->data, out->used);
        out->total = n < 0 ? n : out->total + n;
        out->used = 0;
    }
}

static void cputch(int c, void *arg)
{
    struct output *out = arg;
    if (out->total < 0)
        return;
    out->data[out->used++] = c;
    if (out->used == sizeof(out->data))
        flush(out);
}

int vcprintf(const char *fmt, va_list ap)
{
    struct output out = {0};
    vprintfmt(cputch, &out, fmt, ap);
    flush(&out);
    return out.total;
}

int cprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int cnt = vcprintf(fmt, ap);
    va_end(ap);
    return cnt;
}

int cputs(const char *str)
{
    return cprintf("%s\n", str);
}
