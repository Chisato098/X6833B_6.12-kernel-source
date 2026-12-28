// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic records only. Execute inside the disposable QEMU guest. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "tranlog: line %d: %s (errno=%d)\n", \
                                       __LINE__, #c, errno); exit(1); } } while (0)
#define ERROR(expr, code) do { errno = 0; CHECK((expr) == -1 && errno == (code)); } while (0)

struct record {
    char tag[32], timestamp[24];
    uint32_t flags, type, length;
    char text[4096 - 68];
};
struct tid { int64_t id; uint32_t enabled, reserved; };
_Static_assert(sizeof(struct tid) == 16, "tid ABI");
_Static_assert(sizeof(struct record) == 4096, "record ABI");

static int device(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "/dev/%s", name);
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    CHECK(fd >= 0);
    return fd;
}

static ssize_t send_record(int fd, struct record *r)
{
    struct iovec v[2] = {{r, 68}, {r->text, r->length}};
    return writev(fd, v, 2);
}

static void queue_tests(int fd, unsigned capacity)
{
    struct record r = {.tag = "fixture", .timestamp = "2026-12-28 01:02:03",
                       .flags = 1, .type = 1, .length = 4}, out;
    memcpy(r.text, "test", 4);
    struct pollfd poller = {.fd = fd, .events = POLLIN};
    ERROR(read(fd, &out, sizeof(out)), EAGAIN);
    CHECK(read(fd, &out, 0) == 0 && poll(&poller, 1, 0) == 0);
    CHECK(send_record(fd, &r) == 72);
    CHECK(poll(&poller, 1, 0) == 1 && (poller.revents & POLLIN));
    ERROR(read(fd, &out, 71), EMSGSIZE);
    ERROR(syscall(SYS_read, fd, (void *)1, sizeof(out)), EFAULT);
    CHECK(read(fd, &out, sizeof(out)) == 72 && !memcmp(&r, &out, 72));
    ERROR(read(fd, &out, sizeof(out)), EAGAIN);
    r.length = 3;
    ERROR(write(fd, &r, 72), EINVAL);
    ERROR(write(fd, &r, 67), EMSGSIZE);
    ERROR(write(fd, &r, 4096), EMSGSIZE);
    r.length = 4;
    memset(r.tag, 'a', sizeof(r.tag));
    ERROR(send_record(fd, &r), EINVAL);
    memset(r.tag, 0, sizeof(r.tag));
    strcpy(r.tag, "fixture");
    r.type = 4;
    r.length = 217;
    ERROR(send_record(fd, &r), EMSGSIZE);
    r.type = 1;
    r.length = 4095 - 68;
    memset(r.text, 'q', r.length);
    unsigned n = 0;
    while (send_record(fd, &r) >= 0) CHECK(++n <= capacity / 4097);
    CHECK(errno == ENOSPC && n == capacity / 4097);
    for (unsigned i = 0; i < n; i++) {
        CHECK(read(fd, &out, sizeof(out)) == 4095);
        CHECK(!memcmp(&out, &r, 4095));
    }
    ERROR(read(fd, &out, sizeof(out)), EAGAIN);
    printf("queue %u-byte: %u maximum records, FIFO and bounds OK\n", capacity, n);
}

static void tid_tests(int ctl)
{
    struct tid t = {.id = 123456789, .reserved = 99};
    CHECK(ioctl(ctl, _IOWR('F', 4, struct tid), &t) == 0 && !t.enabled && !t.reserved);
    t.enabled = 1;
    CHECK(ioctl(ctl, _IOW('F', 1, struct tid), &t) == 0);
    CHECK(ioctl(ctl, _IOWR('F', 4, struct tid), &t) == 0 && !t.enabled);
    int consent = 2;
    ERROR(ioctl(ctl, _IOW('F', 6, int), &consent), EINVAL);
    consent = 1;
    CHECK(ioctl(ctl, _IOW('F', 6, int), &consent) == 0);
    CHECK(ioctl(ctl, _IOWR('F', 4, struct tid), &t) == 0 && t.enabled);
    t.enabled = 2;
    ERROR(ioctl(ctl, _IOW('F', 1, struct tid), &t), EINVAL);
    int64_t ids[] = {2, 123456789, 123456789};
    ERROR(ioctl(ctl, _IOW('F', 2, int), ids), EINVAL);
    ids[0] = 513;
    ERROR(ioctl(ctl, _IOW('F', 2, int), ids), EINVAL);
    ids[0] = 2; ids[2] = 17;
    CHECK(ioctl(ctl, _IOW('F', 2, int), ids) == 0);
    CHECK(ioctl(ctl, _IO('F', 5)) == 0);
    ERROR(ioctl(ctl, _IOWR('F', 4, struct tid), (void *)1), EFAULT);
    ERROR(ioctl(ctl, _IO('F', 99)), ENOTTY);
}

static void cloud_test(int config, int cloud, int fixture)
{
    static const char text[] = "fixture;";
    char reply[64];
    struct iovec vec[] = {{(void *)text, 4}, {(void *)text + 4, sizeof(text) - 5}};
    CHECK(writev(config, vec, 2) == sizeof(text) - 1);
    ERROR(read(config, reply, 2), EMSGSIZE);
    CHECK(read(config, reply, sizeof(reply)) == sizeof(text) && !memcmp(reply, text, sizeof(text)));
    char packet[128] = {0};
    const char id[] = "fixture", value[] = "enabled+true;count+37;";
    uint32_t idlen = strlen(id), len = strlen(value), total = 12 + idlen + len;
    memcpy(packet, &total, 4); memcpy(packet + 4, &idlen, 4);
    memcpy(packet + 8, id, idlen); memcpy(packet + 8 + idlen, &len, 4);
    memcpy(packet + 12 + idlen, value, len);
    CHECK(ioctl(cloud, _IOW('F', 1, uint64_t), packet) == 0);
    CHECK(ioctl(fixture, _IO('T', 2)) == 0);
    uint32_t bad = 3;
    ERROR(ioctl(cloud, _IOW('F', 1, uint64_t), &bad), EINVAL);
    ERROR(ioctl(cloud, _IOW('F', 1, uint64_t), (void *)1), EFAULT);
    packet[8] = 0;
    ERROR(ioctl(cloud, _IOW('F', 1, uint64_t), packet), EINVAL);
}

static void nv_write(const char *str, int error)
{
    int fd = open("/sys/kernel/tranv/nvlist", O_WRONLY);
    CHECK(fd >= 0);
    if (error) ERROR(write(fd, str, strlen(str)), error);
    else CHECK(write(fd, str, strlen(str)) == (ssize_t)strlen(str));
    CHECK(close(fd) == 0);
}

static uint32_t u32(const char *p) { uint32_t x; memcpy(&x, p, 4); return x; }
static int64_t s64(const char *p) { int64_t x; memcpy(&x, p, 8); return x; }

static void exported_record_tests(int fixture, int kernel)
{
    CHECK(ioctl(fixture, _IO('T', 1)) == 0);
    struct record r;
    CHECK(read(kernel, &r, sizeof(r)) > 68);
    CHECK(r.type == 2 && r.flags == 1 && !strcmp(r.tag, "fixture"));
    CHECK(strlen(r.timestamp) == 19 && r.timestamp[4] == '-' && r.timestamp[10] == ' ');
    CHECK(u32(r.text) == 4 && s64(r.text + 4) == 123456789 && u32(r.text + 12) == 7);
    const uint32_t types[] = {1, 4, 5, 2}, sizes[] = {4, 8, 8, 6};
    const char *keys[] = {"int", "long", "ll", "str"};
    size_t off = 16;
    for (unsigned i = 0; i < 4; i++) {
        CHECK(u32(r.text + off) == types[i]);
        uint32_t keylen = u32(r.text + off + 4);
        CHECK(keylen == strlen(keys[i]) + 1 && u32(r.text + off + 8) == sizes[i]);
        CHECK(!strcmp(r.text + off + 12, keys[i]));
        const char *v = r.text + off + 12 + keylen;
        if (i == 0) CHECK((int32_t)u32(v) == -12);
        if (i == 1) CHECK(s64(v) == 12345678901LL);
        if (i == 2) CHECK(s64(v) == -1234567890123LL);
        if (i == 3) CHECK(!strcmp(v, "value"));
        off += 12 + keylen + sizes[i];
    }
    CHECK(off == r.length);
    const uint32_t flags[] = {1, 0x103, 0x10204, 0x50304, 0x20004, 1, 1};
    const char *texts[] = {"hello 17", "retain", "-123", "-9223372036854775807", "str value", "dump-test", "trigger"};
    for (unsigned i = 0; i < 7; i++) {
        CHECK(read(kernel, &r, sizeof(r)) == (ssize_t)(68 + strlen(texts[i])));
        CHECK(r.type == (i == 5 ? 4U : i == 6 ? 5U : 1U) && r.flags == flags[i]);
        CHECK(r.length == strlen(texts[i]) && !memcmp(r.text, texts[i], r.length));
    }
    ERROR(read(kernel, &r, sizeof(r)), EAGAIN);
}

static void denied_user(int uid, int user, int kernel, int ctl, int config, int cloud)
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        CHECK(setgid(uid) == 0 && setuid(uid) == 0);
        struct record r = {.tag = "private", .timestamp = "synthetic", .type = 1};
        ERROR(read(user, &r, sizeof(r)), EACCES);
        ERROR(read(kernel, &r, sizeof(r)), EACCES);
        ERROR(write(user, &r, 68), EACCES);
        ERROR(write(config, "denied", 6), EACCES);
        ERROR(read(config, &r, sizeof(r)), EACCES);
        ERROR(ioctl(ctl, _IO('F', 3)), EACCES);
        ERROR(ioctl(cloud, _IOW('F', 1, uint64_t), (void *)1), EACCES);
        struct tid t = {.id = 123456789};
        CHECK(ioctl(ctl, _IOWR('F', 4, struct tid), &t) == 0 && t.enabled);
        struct pollfd p = {.fd = user, .events = POLLIN};
        CHECK(poll(&p, 1, 0) == 1 && (p.revents & POLLERR));
        _exit(0);
    }
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}

static void service_and_blocking_read(int user)
{
    int ready[2], reader = device("tranlog_user");
    CHECK(fcntl(reader, F_SETFL, 0) == 0 && pipe(ready) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        close(ready[0]);
        CHECK(setgid(1000) == 0 && setuid(1000) == 0);
        struct record r;
        CHECK(write(ready[1], "r", 1) == 1);
        CHECK(read(reader, &r, sizeof(r)) == 72 && !memcmp(r.text, "wake", 4));
        CHECK(send_record(user, &r) == 72);
        close(ready[1]); close(reader);
        _exit(0);
    }
    close(ready[1]);
    char byte;
    CHECK(read(ready[0], &byte, 1) == 1);
    struct record r = {.tag = "fixture", .timestamp = "synthetic", .type = 1, .length = 4};
    memcpy(r.text, "wake", 4);
    CHECK(send_record(user, &r) == 72);
    int status;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    CHECK(read(user, &r, sizeof(r)) == 72 && !memcmp(r.text, "wake", 4));
    close(reader); close(ready[0]);
}

int main(void)
{
    int user = device("tranlog_user"), kernel = device("tranlog_kernel");
    int ctl = device("tranlog_ctl"), config = device("tranlog_config");
    int cloud = device("tranlog_cloudctl"), fixture = device("tranlog_fixture");
    queue_tests(user, 262144); queue_tests(kernel, 32768);
    service_and_blocking_read(user);
    ERROR(ioctl(fixture, _IO('T', 1)), EACCES);
    tid_tests(ctl);
    cloud_test(config, cloud, fixture);
    nv_write("unknown 17", ENOENT); nv_write("fixture32 2147483648", ERANGE);
    nv_write("fixture32 314", 0); nv_write("fixture64 -9223372036854775807", 0);
    CHECK(ioctl(fixture, _IO('T', 3)) == 0);
    exported_record_tests(fixture, kernel);
    denied_user(10000, user, kernel, ctl, config, cloud);
    denied_user(2000, user, kernel, ctl, config, cloud);
    CHECK(ioctl(fixture, _IO('T', 4)) == 0);
    CHECK(ioctl(ctl, _IO('F', 3)) == 0);
    struct tid t = {.id = 123456789};
    CHECK(ioctl(ctl, _IOWR('F', 4, struct tid), &t) == 0 && !t.enabled);
    int consent = 0;
    CHECK(ioctl(ctl, _IOW('F', 6, int), &consent) == 0);
    close(user); close(kernel); close(ctl); close(config); close(cloud); close(fixture);
    puts("TRANLOG client=0");
    return 0;
}
