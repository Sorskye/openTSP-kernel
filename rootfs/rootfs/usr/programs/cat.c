/*
 * Minimal cat for newlib-based systems.
 * No stdio, no malloc: just open/read/write/close on a static buffer.
 *
 * Required syscall stubs from your OS/libgloss layer:
 *   _open, _read, _write, _close, _exit  (plus errno support)
 *
 * Build (example, cross-toolchain targeting your OS):
 *   $TARGET-gcc -O2 -static -o cat cat.c
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define BUFSZ (64 * 1024)

static char buf[BUFSZ];

static int write_all(const char *p, size_t n)
{
    while (n) {
        ssize_t w = write(STDOUT_FILENO, p, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    write(STDOUT_FILENO, "\n", 1);
    return 0;
}

/* Returns 0 on success, 1 on read error, -1 on write error (fatal). */
static int cat_fd(int fd)
{
    for (;;) {
        ssize_t r = read(fd, buf, BUFSZ);
        if (r > 0) {
            if (write_all(buf, (size_t)r) < 0)
                return -1;
        } else if (r == 0) {
            return 0;
        } else if (errno != EINTR) {
            return 1;
        }
    }
}

static void report(const char *name)
{
    const char *msg = strerror(errno);
    write(STDERR_FILENO, "cat: ", 5);
    write(STDERR_FILENO, name, strlen(name));
    write(STDERR_FILENO, ": ", 2);
    write(STDERR_FILENO, msg, strlen(msg));
    write(STDERR_FILENO, "\n", 1);
}

int main(int argc, char **argv)
{
    int status = 0;

    if (argc < 2)
        return cat_fd(STDIN_FILENO) != 0;

    for (int i = 1; i < argc; i++) {
        int fd, rc;

        if (argv[i][0] == '-' && argv[i][1] == '\0') {
            fd = STDIN_FILENO;
        } else {
            fd = open(argv[i], O_RDONLY);
            if (fd < 0) {
                report(argv[i]);
                status = 1;
                continue;
            }
        }

        rc = cat_fd(fd);
        if (rc != 0) {
            report(rc < 0 ? "write error" : argv[i]);
            status = 1;
        }
        if (fd != STDIN_FILENO)
            close(fd);
        if (rc < 0)
            break;
    }
    return status;
}
