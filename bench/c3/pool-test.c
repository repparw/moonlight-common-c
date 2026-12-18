// Standalone check for the upstream port. Only this test includes pool internals.
#include "RtpVideoQueue.c"
#define CHECK(expr)                                                                                     \
    do {                                                                                                \
        if (!(expr))                                                                                    \
            abort();                                                                                    \
    } while (0)
#include <pthread.h>

STREAM_CONFIGURATION StreamConfig = {.packetSize = 1392};
#define WORKERS 4
#define ROUNDS 256
static void *held[VIDEO_PACKET_SLOTS];
static pthread_barrier_t ready, returned;

static void *releasePackets(void *arg) {
    unsigned int first = *(unsigned int *)arg;
    for (int round = 0; round < ROUNDS; round++) {
        pthread_barrier_wait(&ready);
        for (unsigned int i = first; i < VIDEO_PACKET_SLOTS; i += WORKERS) {
            RtpvFreePacket(held[i]);
        }
        pthread_barrier_wait(&returned);
    }
    return NULL;
}

static void fill(RTP_VIDEO_QUEUE *q, size_t size) {
    bool seen[VIDEO_PACKET_SLOTS] = {0};
    for (unsigned int i = 0; i < VIDEO_PACKET_SLOTS; i++) {
        held[i] = RtpvAllocatePacket(q, size);
        CHECK(held[i]);
        VIDEO_PACKET_HEADER *h = (VIDEO_PACKET_HEADER *)held[i] - 1;
        CHECK(h->slot.pool == q->packetPool);
        CHECK(h->slot.index < VIDEO_PACKET_SLOTS && !seen[h->slot.index]);
        seen[h->slot.index] = true;
        memset(held[i], 1, size);
    }
}

int main(void) {
    RTP_VIDEO_QUEUE queue;
    const size_t size = StreamConfig.packetSize + MAX_RTP_HEADER_SIZE + sizeof(RTPV_QUEUE_ENTRY);
    RtpvInitializeQueue(&queue);
    CHECK(queue.packetPool);
    pthread_t workers[WORKERS];
    unsigned int ids[WORKERS];
    CHECK(!pthread_barrier_init(&ready, NULL, WORKERS + 1));
    CHECK(!pthread_barrier_init(&returned, NULL, WORKERS + 1));
    for (unsigned int i = 0; i < WORKERS; i++) {
        ids[i] = i;
        CHECK(!pthread_create(&workers[i], NULL, releasePackets, &ids[i]));
    }
    for (int round = 0; round < ROUNDS; round++) {
        fill(&queue, size);
        void *extra = RtpvAllocatePacket(&queue, size);
        CHECK(extra && !((VIDEO_PACKET_HEADER *)extra - 1)->slot.pool);
        RtpvFreePacket(extra);
        pthread_barrier_wait(&ready);
        for (int i = 0; i < 64; i++) {
            void *p = RtpvAllocatePacket(&queue, size);
            CHECK(p);
            memset(p, 0, size);
            RtpvFreePacket(p);
        }
        pthread_barrier_wait(&returned);
    }
    for (int i = 0; i < WORKERS; i++) {
        CHECK(!pthread_join(workers[i], NULL));
    }
    pthread_barrier_destroy(&ready);
    pthread_barrier_destroy(&returned);
    fill(&queue, size);
    RtpvCleanupQueue(&queue);
    RtpvInitializeQueue(&queue);
    for (int i = 0; i < VIDEO_PACKET_SLOTS; i++) {
        CHECK(*(unsigned char *)held[i] == 1);
        RtpvFreePacket(held[i]);
    }
    RtpvCleanupQueue(&queue);
    StreamConfig.packetSize = 4096;
    RtpvInitializeQueue(&queue);
    CHECK(!queue.packetPool);
    void *big = RtpvAllocatePacket(&queue, 4200);
    CHECK(big);
    RtpvFreePacket(big);
    RtpvCleanupQueue(&queue);
    puts("Pool reuse, fallback, concurrent returns and late release passed");
}
