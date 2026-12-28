/*
 * Host test double for what nm writes to: /dev/kmsg and its standard output.
 * userspace/src/nm.c is compiled with -Dopen=nm_test_open -Dwrite=nm_test_write
 * -Dwritev=nm_test_writev and linked with this file and nm_fake_driver.c.
 *
 * /dev/kmsg answers as the kernel's devkmsg_write(): one call is one record, a
 * "<N>" in front of it is its level (4 without one), one newline at the end is
 * dropped, and a call with more than 976 bytes (the smallest limit of the
 * kernels NoMount is built for) fails with EINVAL and leaves no record. Records
 * are appended to $NM_FAKE_KMSG, one per line: "<level>|<text>", a newline
 * inside a record as \n.
 *   NM_FAKE_KMSG unset: /dev/kmsg cannot be opened (EACCES)
 *   NM_FAKE_KMSG_ERRNO=<n>: every write to it fails with n
 * Standard output is the real one, except for
 *   NM_FAKE_OUT_FAIL=<k>:<errno>: the k-th write to it fails, the others do not
 *   NM_FAKE_OUT_MAX=<bytes>: a write takes at most that many bytes
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <unistd.h>

#define FAKE_KMSG_MAX 976

static int kmsg_fd = -1;

int nm_test_open(const char *path, int flags, ...)
{
    va_list ap;
    int mode;

    va_start(ap, flags);
    mode = flags & O_CREAT ? va_arg(ap, int) : 0;
    va_end(ap);
    if (strcmp(path, "/dev/kmsg")) {
        int fd = open(path, flags, mode);
        if (fd >= 0 && fd == kmsg_fd) kmsg_fd = -1; /* nm closed the log, its number is in use again */
        return fd;
    }
    if (!getenv("NM_FAKE_KMSG")) { errno = EACCES; return -1; }
    return kmsg_fd = open(getenv("NM_FAKE_KMSG"), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
}

static ssize_t kmsg_write(const char *text, size_t len)
{
    char line[2 * FAKE_KMSG_MAX + 32], *end;
    size_t n, i = 0, stop = len;
    unsigned long level = 4;

    if (getenv("NM_FAKE_KMSG_ERRNO")) { errno = atoi(getenv("NM_FAKE_KMSG_ERRNO")); return -1; }
    if (len > FAKE_KMSG_MAX) { errno = EINVAL; return -1; }
    if (len && text[0] == '<') {
        unsigned long u = strtoul(text + 1, &end, 10);
        if (*end == '>') { level = u & 7; i = (size_t)(end + 1 - text); }
    }
    if (stop > i && text[stop - 1] == '\n') stop--;
    n = (size_t)sprintf(line, "%lu|", level);
    for (; i < stop; i++) {
        if (text[i] == '\n') { line[n++] = '\\'; line[n++] = 'n'; }
        else line[n++] = text[i];
    }
    line[n++] = '\n';
    return write(kmsg_fd, line, n) == (ssize_t)n ? (ssize_t)len : -1;
}

ssize_t nm_test_write(int fd, const void *data, size_t len)
{
    static int calls;
    const char *fail = getenv("NM_FAKE_OUT_FAIL"), *most = getenv("NM_FAKE_OUT_MAX");

    if (fd >= 0 && fd == kmsg_fd) {
        char text[FAKE_KMSG_MAX + 1]; /* ends with a 0 for strtoul */
        if (len > FAKE_KMSG_MAX) return kmsg_write(data, len);
        memcpy(text, data, len);
        text[len] = 0;
        return kmsg_write(text, len);
    }
    if (fd == STDOUT_FILENO) {
        if (fail && ++calls == atoi(fail)) { errno = atoi(strchr(fail, ':') + 1); return -1; }
        if (most && len > (size_t)atoi(most)) len = (size_t)atoi(most);
    }
    return write(fd, data, len);
}

ssize_t nm_test_writev(int fd, const struct iovec *iov, int count)
{
    static char all[1 << 20];
    size_t len = 0;

    for (int i = 0; i < count; i++) {
        if (iov[i].iov_len > sizeof(all) - len) { errno = EINVAL; return -1; }
        memcpy(all + len, iov[i].iov_base, iov[i].iov_len);
        len += iov[i].iov_len;
    }
    return nm_test_write(fd, all, len);
}
