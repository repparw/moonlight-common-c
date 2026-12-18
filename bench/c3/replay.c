#include "Limelight-internal.h"
#include <arpa/inet.h>
#include <sys/wait.h>
#include <openssl/sha.h>
#ifdef UPSTREAM_API
static void quiet(const char *format, ...) { (void)format; }
LiLogMessage LogMessageCb = quiet;
#endif
static int mode, skips;
static SHA256_CTX digest;
static long long *started;
#include <time.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
int AppVersionQuad[4] = {7, 1, 431, 0};
STREAM_CONFIGURATION StreamConfig = {.packetSize = 1392, .fps = 60, .width = 3840, .height = 2160};
CONNECTION_LISTENER_CALLBACKS ListenerCallbacks;
uint32_t EncryptionFeaturesEnabled;
int NegotiatedVideoFormat = VIDEO_FORMAT_H265_MAIN10;
bool LiGetCurrentHostDisplayHdrMode(void) { return true; }
bool isReferenceFrameInvalidationEnabled(void) { return false; }
void connectionSawFrame(uint32_t n) {}
void connectionSendFrameFecStatus(PSS_FRAME_FEC_STATUS s) {}
void connectionReceivedCompleteFrame(uint32_t n, bool ltr) {}
void connectionDetectedFrameLoss(uint32_t a, uint32_t b) { abort(); }
void LiRequestIdrFrame(void) {
    fprintf(stderr, "IDR requested\n");
    abort();
}
static unsigned char *packets, buffer[2097152];
static int count, total, frames, skips;
static long long ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts))
        abort();
    return (long long)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static long long last, cpus[180], doneAt[180];
// Match the contiguous decoder input copy. Stop before calling any decoder.
static int submit(PDECODE_UNIT d) {
    size_t len = 0;
    if (frames >= 180 || d->frameNumber != ++frames)
        abort();
    for (PLENTRY e = d->bufferList; e; e = e->next) {
        if (e->length < 1 || len + e->length > sizeof(buffer))
            abort();
        memcpy(buffer + len, e->data, e->length);
        len += e->length;
    }
    if (len != d->fullLength || !len)
        abort();
    if (mode >= 2)
        SHA256_Update(&digest, buffer, len);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    doneAt[frames - 1] = (long long)now.tv_sec * 1000000000 + now.tv_nsec;
    long long cpu = ns();
    cpus[frames - 1] = cpu - last;
    last = cpu;
    return DR_OK;
}
DECODER_RENDERER_CALLBACKS VideoCallbacks = {.capabilities = CAPABILITY_DIRECT_SUBMIT,
                                             .submitDecodeUnit = submit};
static bool done(PLT_THREAD *t) { return count >= total; }
// Mode 0 verifies each incoming header over UDP. Modes 1 to 3 replay from RAM.
// Mode 2 hashes all submitted buffers. Mode 3 also skips data shard 7 per block.
static int replay(SOCKET s, char *buf, int size, bool select) {
    if (mode) {
        if (size < 1408 || count >= total)
            abort();
        unsigned char *p = packets + 1408 * count++;
        if (mode == 3 &&
            (((p[28] | p[29] << 8 | p[30] << 16 | ((uint32_t)p[31] << 24)) >> 12) & 1023) == 7) {
            skips++;
            if (count >= total)
                abort();
            p = packets + 1408 * count++;
        }
        memcpy(buf, p, 1408);
        return 1408;
    }
#ifdef UPSTREAM_API
    int n = recvUdpSocket(s, buf, size, select, NULL, NULL);
#else
    int n = recvUdpSocket(s, buf, size, select);
#endif
    if (n == 0 && !count)
        return 0;
    if (n != 1408 || count >= total || memcmp(buf, packets + 1408 * count, 32)) {
        fprintf(stderr, "unexpected packet size=%d index=%d\n", n, count);
        abort();
    }
    count++;
    return n;
}
// Use the real receive loop with a fixed stopping point and an input adapter.
#define PltIsThreadInterrupted done
#ifdef UPSTREAM_API
#define recvUdpSocket(s, b, n, sel, addr, len) replay(s, b, n, sel)
#else
#define recvUdpSocket replay
#endif
#include "VideoStream.c"
#include <pthread.h>
static void *init_worker(void *p) { return p; }

static long long now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts))
        abort();
    return (long long)ts.tv_sec * 1000000000 + ts.tv_nsec;
}
static void until(long long n) {
    struct timespec t = {n / 1000000000, n % 1000000000};
    if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL))
        abort();
}
static int frame_id(int k) {
    uint32_t frame;
    memcpy(&frame, packets + k * 1408 + 20, 4);
    return frame;
}
static void sender(int fd, int burst) {
    long long base = now_ns() + 30000000;
    int k = 0;
    for (int f = 0; f < 180; f++) {
        int i = k;
        while (k < total && frame_id(k) == f + 1)
            k++;
        if (k == i)
            abort();
        long long start = base + 1000000000LL * f / 60;
        until(start);
        started[f] = now_ns();
        for (int j = i; j < k; j++) {
            if (j != i && (j - i) % burst == 0)
                until(start + 8000000LL * (j - i) / (k - i));
            if (send(fd, packets + j * 1408, 1408, 0) != 1408)
                abort();
        }
    }
    if (k != total)
        abort();
}
// A separate process sends the prebuilt frames over connected loopback sockets.
static int udp_receiver(int burst) {
    int fd[2], sz = 4 * 1024 * 1024;
    struct sockaddr_in addr[2] = {0};
    socklen_t len = sizeof(addr[0]);
    for (int i = 0; i < 2; i++) {
        fd[i] = socket(AF_INET, SOCK_DGRAM, 0);
        addr[i].sin_family = AF_INET;
        addr[i].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (fd[i] < 0 || bind(fd[i], (void *)&addr[i], len) ||
            getsockname(fd[i], (void *)&addr[i], &len))
            abort();
    }
    for (int i = 0; i < 2; i++)
        if (connect(fd[i], (void *)&addr[1 - i], len))
            abort();
    setsockopt(fd[0], SOL_SOCKET, SO_RCVBUF, &sz, sizeof(sz));
    len = sizeof(sz);
    if (getsockopt(fd[0], SOL_SOCKET, SO_RCVBUF, &sz, &len))
        abort();
    fprintf(stderr, "rcvbuf=%d burst=%d\n", sz, burst);
    started =
        mmap(NULL, 180 * sizeof(*started), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (started == MAP_FAILED)
        abort();
    int pid = fork();
    if (pid < 0)
        abort();
    if (!pid) {
        close(fd[0]);
        sender(fd[1], burst);
        _exit(0);
    }
    close(fd[1]);
    rtpSocket = fd[0];
    return pid;
}
int main(int argc, char **argv) {
    pthread_t worker;
    if (pthread_create(&worker, NULL, init_worker, NULL) || pthread_join(worker, NULL))
        abort();
    int fd = open("packets.bin", O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size % 1408)
        return 1;
    packets = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (packets == MAP_FAILED)
        return 2;
    total = st.st_size / 1408;
    volatile unsigned warm = 0;
    for (int i = 0; i < st.st_size; i += 4096)
        warm += packets[i];

    if (argc != 2 || total != 49287)
        return 3;
    mode = atoi(argv[1]);
    if (mode < 0 || mode > 3)
        return 4;
    alarm(9);
    if (mode >= 2)
        SHA256_Init(&digest);
    initializeVideoStream();
    int pid = mode ? 0 : udp_receiver(16);
    last = ns();
    long long start = last;
    VideoReceiveThreadProc(NULL);
    long long cpu = ns() - start;
    destroyVideoStream();
    if (frames != 180 || count != total || skips != (mode == 3 ? 279 : 0))
        abort();
    if (!mode) {
        int st;
        if (waitpid(pid, &st, 0) != pid || st != 0)
            abort();
        for (int i = 0; i < 180; i++) {
            if (!started[i] || started[i] >= doneAt[i])
                abort();
            printf("R %d %lld %lld %lld\n", i + 1, cpus[i], doneAt[i] - started[i],
                   started[i] - started[0]);
        }
    }
    if (mode >= 2) {
        unsigned char d[32];
        SHA256_Final(d, &digest);
        for (int i = 0; i < 32; i++)
            printf("%02x", d[i]);
        puts("");
    }
    printf("OK %d %d %d %lld\n", frames, count, skips, cpu);
    return 0;
}
