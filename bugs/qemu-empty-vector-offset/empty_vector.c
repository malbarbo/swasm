#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/uio.h>
int main(void) {
    int fd = open("/tmp", O_TMPFILE | O_RDWR, 0600);
    struct iovec v = { 0 };
    ssize_t w = pwritev(fd, &v, 0, -1); int e = w < 0 ? errno : 0;
    ssize_t r = preadv(fd, &v, 0, -1); int f = r < 0 ? errno : 0;
    printf("fd %d pwritev %zd %s, preadv %zd %s\n", fd, w, strerror(e), r, strerror(f));
}
