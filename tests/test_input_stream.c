#include "Limelight-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Globals required by InputStream.c / Platform.c / PlatformSockets.c
LiLogMessage LogMessageCb = NULL;
int AppVersionQuad[4] = { 7, 1, 431, -1 }; // Sunshine mode
STREAM_CONFIGURATION StreamConfig;
CONNECTION_LISTENER_CALLBACKS ListenerCallbacks;
uint32_t SunshineFeatureFlags = 0;

// Scripted clock and sleep tracking for InputStream.c
static atomic_uint_fast64_t gClockUs = 0;
static atomic_uint_fast64_t gSendStepUs = 0;
static atomic_uint_fast32_t gSleepCalls = 0;
static atomic_uint_fast32_t gSleepTotalMs = 0;
static atomic_uint_fast32_t gFlushCalls = 0;
static atomic_uint_fast32_t gSendCalls = 0;

static uint64_t testGetMillis(void) {
    return (uint64_t)(atomic_load_explicit(&gClockUs, memory_order_relaxed) / 1000ULL);
}

static void testSleepMs(uint32_t ms) {
    atomic_fetch_add_explicit(&gSleepCalls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gSleepTotalMs, ms, memory_order_relaxed);
    atomic_fetch_add_explicit(&gClockUs, (uint64_t)ms * 1000ULL, memory_order_relaxed);
}

// Loopback ENet transport mirroring ControlStream.c's moreData / flush semantics
static PLT_MUTEX gEnetMutex;
static ENetHost* gClient = NULL;
static ENetPeer* gClientPeer = NULL;
static ENetHost* gServer = NULL;
static ENetPeer* gServerPeer = NULL;

int sendInputPacketOnControlStream(unsigned char* data, unsigned int length, uint8_t channelId, uint32_t flags, bool moreData) {
    ENetPacket* pkt;
    int sendErr;
    int serviceErr = 0;

    atomic_fetch_add_explicit(&gSendCalls, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&gClockUs, atomic_load_explicit(&gSendStepUs, memory_order_relaxed), memory_order_relaxed);

    pkt = enet_packet_create(data, length, flags);
    if (pkt == NULL) {
        return -1;
    }

    PltLockMutex(&gEnetMutex);
    sendErr = enet_peer_send(gClientPeer, channelId, pkt);
    if (sendErr == 0 && !moreData) {
        serviceErr = enet_host_service(gClient, NULL, 0);
    }
    PltUnlockMutex(&gEnetMutex);

    if (sendErr != 0) {
        enet_packet_destroy(pkt);
        return -1;
    }

    if (serviceErr < 0) {
        return -1;
    }

    return 0;
}

void flushInputOnControlStream(void) {
    atomic_fetch_add_explicit(&gFlushCalls, 1, memory_order_relaxed);
    PltLockMutex(&gEnetMutex);
    enet_host_flush(gClient);
    PltUnlockMutex(&gEnetMutex);
}

bool isControlDataInTransit(void) {
    return false;
}

#define PltGetMillis testGetMillis
#define PltSleepMs testSleepMs
#include "../src/InputStream.c"
#undef PltGetMillis
#undef PltSleepMs

static void testConnectionTerminated(int errorCode) {
    fprintf(stderr, "Unexpected connectionTerminated(%d)\n", errorCode);
}

typedef struct _RECEIVED_PACKET {
    uint32_t magic;
    int16_t relDeltaX;
    int16_t relDeltaY;
    uint8_t button;
    int16_t absX;
    int16_t absY;
} RECEIVED_PACKET;

static bool setupLoopbackEnet(void) {
    ENetAddress bindAddr;
    ENetAddress connectAddr;
    struct sockaddr_in sin;
    ENetEvent event;
    bool clientConnected = false;
    bool serverConnected = false;

    if (enet_initialize() != 0) {
        fprintf(stderr, "enet_initialize() failed\n");
        return false;
    }

    PltCreateMutex(&gEnetMutex);

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;

    memset(&bindAddr, 0, sizeof(bindAddr));
    enet_address_set_address(&bindAddr, (struct sockaddr*)&sin, sizeof(sin));
    enet_address_set_port(&bindAddr, 0);

    gServer = enet_host_create(AF_INET, &bindAddr, 1, CTRL_CHANNEL_COUNT, 0, 0);
    if (gServer == NULL) {
        fprintf(stderr, "enet_host_create(server) failed\n");
        return false;
    }

    memset(&connectAddr, 0, sizeof(connectAddr));
    if (enet_socket_get_address(gServer->socket, &connectAddr) != 0) {
        fprintf(stderr, "enet_socket_get_address() failed\n");
        return false;
    }

    gClient = enet_host_create(AF_INET, NULL, 1, CTRL_CHANNEL_COUNT, 0, 0);
    if (gClient == NULL) {
        fprintf(stderr, "enet_host_create(client) failed\n");
        return false;
    }

    gClientPeer = enet_host_connect(gClient, &connectAddr, CTRL_CHANNEL_COUNT, 0);
    if (gClientPeer == NULL) {
        fprintf(stderr, "enet_host_connect() failed\n");
        return false;
    }

    for (int i = 0; i < 200 && !(clientConnected && serverConnected); i++) {
        if (enet_host_service(gClient, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                clientConnected = true;
            }
            else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
        if (enet_host_service(gServer, &event, 5) > 0) {
            if (event.type == ENET_EVENT_TYPE_CONNECT) {
                serverConnected = true;
                gServerPeer = event.peer;
            }
            else if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
    }

    if (!clientConnected || !serverConnected) {
        fprintf(stderr, "Loopback ENet handshake failed\n");
        return false;
    }

    return true;
}

static void teardownLoopbackEnet(void) {
    if (gClient != NULL) {
        enet_host_destroy(gClient);
        gClient = NULL;
        gClientPeer = NULL;
    }
    if (gServer != NULL) {
        enet_host_destroy(gServer);
        gServer = NULL;
        gServerPeer = NULL;
    }
    PltDeleteMutex(&gEnetMutex);
    enet_deinitialize();
}

static void parseReceivedPacket(const ENetPacket* pkt, RECEIVED_PACKET* out) {
    memset(out, 0, sizeof(*out));
    if (pkt->dataLength < sizeof(NV_INPUT_HEADER)) {
        return;
    }

    NV_INPUT_HEADER header;
    memcpy(&header, pkt->data, sizeof(header));
    out->magic = LE32(header.magic);

    if (out->magic == MOUSE_MOVE_REL_MAGIC && pkt->dataLength >= sizeof(NV_REL_MOUSE_MOVE_PACKET)) {
        NV_REL_MOUSE_MOVE_PACKET rel;
        memcpy(&rel, pkt->data, sizeof(rel));
        out->relDeltaX = (int16_t)BE16(rel.deltaX);
        out->relDeltaY = (int16_t)BE16(rel.deltaY);
    }
    else if ((out->magic == MOUSE_BUTTON_DOWN_EVENT_MAGIC || out->magic == MOUSE_BUTTON_UP_EVENT_MAGIC) &&
             pkt->dataLength >= sizeof(NV_MOUSE_BUTTON_PACKET)) {
        NV_MOUSE_BUTTON_PACKET btn;
        memcpy(&btn, pkt->data, sizeof(btn));
        out->button = btn.button;
    }
    else if (out->magic == MOUSE_MOVE_ABS_MAGIC && pkt->dataLength >= sizeof(NV_ABS_MOUSE_MOVE_PACKET)) {
        NV_ABS_MOUSE_MOVE_PACKET absPkt;
        memcpy(&absPkt, pkt->data, sizeof(absPkt));
        out->absX = (int16_t)BE16(absPkt.x);
        out->absY = (int16_t)BE16(absPkt.y);
    }
}

// Receive packets on the loopback ENet server WITHOUT flushing or servicing the client.
static int receiveServerPacketsNoClientFlush(RECEIVED_PACKET* out, int expectedCount, uint32_t timeoutMs) {
    int count = 0;
    uint64_t deadline = PltGetMillis() + timeoutMs;

    while (count < expectedCount) {
        ENetEvent event;
        int rc = enet_host_service(gServer, &event, 0);
        if (rc > 0) {
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                if (count < expectedCount) {
                    parseReceivedPacket(event.packet, &out[count]);
                }
                count++;
                enet_packet_destroy(event.packet);
            }
            continue;
        }
        if (PltGetMillis() >= deadline) {
            break;
        }
        PltSleepMs(1);
    }

    return count;
}

// Exchange pending ACKs and drain any residual packets between test cases.
static void settleLoopbackEnet(void) {
    ENetEvent event;
    PltLockMutex(&gEnetMutex);
    enet_host_flush(gClient);
    PltUnlockMutex(&gEnetMutex);

    for (int i = 0; i < 10; i++) {
        bool activity = false;
        while (enet_host_service(gServer, &event, 0) > 0) {
            activity = true;
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
        PltLockMutex(&gEnetMutex);
        while (enet_host_service(gClient, &event, 0) > 0) {
            activity = true;
            if (event.type == ENET_EVENT_TYPE_RECEIVE) {
                enet_packet_destroy(event.packet);
            }
        }
        PltUnlockMutex(&gEnetMutex);
        if (!activity) {
            break;
        }
    }
}

// Clean up an initialized input stream when inputSendThread was never started.
// Signal shutdown on the queues first so LbqDestroyLinkedBlockingQueue's debug assertion holds.
static void destroyUnstartedInputStream(void) {
    atomic_store_explicit(&initialized, false, memory_order_release);
    LbqSignalQueueShutdown(&packetHolderFreeList);
    LbqSignalQueueShutdown(&packetQueue);
    destroyInputStream();
}

// Wait until inputSendThreadProc has finished processing expectedHolders holders
// (they are returned to packetHolderFreeList right before looping back to wait).
static bool waitForHoldersDrained(int expectedHolders, uint32_t timeoutMs) {
    uint64_t deadline = PltGetMillis() + timeoutMs;
    while (LbqGetItemCount(&packetQueue) > 0 || LbqGetItemCount(&packetHolderFreeList) < expectedHolders) {
        if (PltGetMillis() >= deadline) {
            return false;
        }
        PltSleepMs(1);
    }
    return true;
}

// Regression test for PR #4 review:
// Queue rel +1, left down, rel +1, left up, rel +1, rel -1 before draining.
// Across all 1,000 sub-millisecond start phases (10,000..10,999 us, 12 us per send),
// verify all 4 packets arrive on the loopback ENet receiver immediately upon drain,
// before any subsequent input or teardown flush.
static bool testZeroDeltaCoalescedTailFlushesAllPhases(void) {
    int failedPhases = 0;
    int firstFailedPhase = -1;
    int firstFailedCount = -1;

    for (int phase = 0; phase < 1000; phase++) {
        RECEIVED_PACKET received[4];
        int rxCount;

        initializeInputStream();
        atomic_store_explicit(&initialized, true, memory_order_release);

        atomic_store_explicit(&gClockUs, 10000ULL + (uint64_t)phase, memory_order_relaxed);
        atomic_store_explicit(&gSendStepUs, 12ULL, memory_order_relaxed);
        atomic_store_explicit(&gSleepCalls, 0, memory_order_relaxed);
        atomic_store_explicit(&gSleepTotalMs, 0, memory_order_relaxed);
        atomic_store_explicit(&gFlushCalls, 0, memory_order_relaxed);
        atomic_store_explicit(&gSendCalls, 0, memory_order_relaxed);

        // Queue 6 events -> 5 packet holders (the last two relative moves coalesce to (0, 0))
        if (LiSendMouseMoveEvent(1, 0) != 0 ||
            LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_LEFT) != 0 ||
            LiSendMouseMoveEvent(1, 0) != 0 ||
            LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_LEFT) != 0 ||
            LiSendMouseMoveEvent(1, 0) != 0 ||
            LiSendMouseMoveEvent(-1, 0) != 0) {
            fprintf(stderr, "Failed to queue events at phase %d\n", phase);
            destroyUnstartedInputStream();
            return false;
        }

        if (LbqGetItemCount(&packetQueue) != 5) {
            fprintf(stderr, "Expected 5 queued holders, got %d\n", LbqGetItemCount(&packetQueue));
            destroyUnstartedInputStream();
            return false;
        }

        // Start inputSendThread directly so only our 5 queued holders drain
        if (PltCreateThread("InputSend", inputSendThreadProc, NULL, &inputSendThread) != 0) {
            fprintf(stderr, "PltCreateThread failed at phase %d\n", phase);
            destroyUnstartedInputStream();
            return false;
        }

        if (!waitForHoldersDrained(5, 500)) {
            fprintf(stderr, "Timed out waiting for holders to drain at phase %d\n", phase);
            stopInputStream();
            destroyInputStream();
            return false;
        }

        // Check delivery BEFORE any subsequent input or teardown flush
        rxCount = receiveServerPacketsNoClientFlush(received, 4, 5);
        if (rxCount != 4) {
            failedPhases++;
            if (firstFailedPhase < 0) {
                firstFailedPhase = phase;
                firstFailedCount = rxCount;
            }
        }
        else {
            if (received[0].magic != MOUSE_MOVE_REL_MAGIC || received[0].relDeltaX != 1 || received[0].relDeltaY != 0 ||
                received[1].magic != MOUSE_BUTTON_DOWN_EVENT_MAGIC || received[1].button != BUTTON_LEFT ||
                received[2].magic != MOUSE_MOVE_REL_MAGIC || received[2].relDeltaX != 1 || received[2].relDeltaY != 0 ||
                received[3].magic != MOUSE_BUTTON_UP_EVENT_MAGIC || received[3].button != BUTTON_LEFT) {
                fprintf(stderr, "Unexpected packet contents/ordering at phase %d\n", phase);
                stopInputStream();
                destroyInputStream();
                return false;
            }
        }

        stopInputStream();
        destroyInputStream();
        settleLoopbackEnet();
    }

    if (failedPhases > 0) {
        fprintf(stderr,
                "FAIL: testZeroDeltaCoalescedTailFlushesAllPhases: %d/1000 phases deferred delivery "
                "(first failure at phase %d: %d/4 received before flush)\n",
                failedPhases, firstFailedPhase, firstFailedCount);
        return false;
    }

    printf("PASS: testZeroDeltaCoalescedTailFlushesAllPhases (1000/1000 phases delivered 4/4 before flush)\n");
    return true;
}

// Verify queued clicks after relative and absolute mouse moves skip the batching sleep.
static bool testQueuedClickSkipsBatchingSleep(void) {
    RECEIVED_PACKET received[4];
    int rxCount;

    // 1. Relative mouse + click burst within the same millisecond
    initializeInputStream();
    atomic_store_explicit(&initialized, true, memory_order_release);
    atomic_store_explicit(&gClockUs, 20000ULL, memory_order_relaxed);
    atomic_store_explicit(&gSendStepUs, 10ULL, memory_order_relaxed);
    atomic_store_explicit(&gSleepCalls, 0, memory_order_relaxed);

    if (LiSendMouseMoveEvent(5, -3) != 0 ||
        LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_LEFT) != 0 ||
        LiSendMouseMoveEvent(2, 4) != 0 ||
        LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_LEFT) != 0) {
        fprintf(stderr, "Failed to queue relative click burst\n");
        destroyUnstartedInputStream();
        return false;
    }

    if (PltCreateThread("InputSend", inputSendThreadProc, NULL, &inputSendThread) != 0) {
        fprintf(stderr, "PltCreateThread failed for relative click burst\n");
        destroyUnstartedInputStream();
        return false;
    }

    if (!waitForHoldersDrained(4, 500)) {
        fprintf(stderr, "Timed out draining relative click burst\n");
        stopInputStream();
        destroyInputStream();
        return false;
    }

    rxCount = receiveServerPacketsNoClientFlush(received, 4, 20);
    uint32_t relSleepCalls = (uint32_t)atomic_load_explicit(&gSleepCalls, memory_order_relaxed);
    stopInputStream();
    destroyInputStream();
    settleLoopbackEnet();

    if (rxCount != 4 || relSleepCalls != 0) {
        fprintf(stderr, "FAIL: relative click burst: rx=%d/4, sleepCalls=%u (expected 4, 0)\n",
                rxCount, relSleepCalls);
        return false;
    }

    // 2. Absolute mouse + click burst within the same millisecond
    initializeInputStream();
    atomic_store_explicit(&initialized, true, memory_order_release);
    atomic_store_explicit(&gClockUs, 30000ULL, memory_order_relaxed);
    atomic_store_explicit(&gSendStepUs, 10ULL, memory_order_relaxed);
    atomic_store_explicit(&gSleepCalls, 0, memory_order_relaxed);

    if (LiSendMousePositionEvent(100, 200, 1920, 1080) != 0 ||
        LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, BUTTON_LEFT) != 0 ||
        LiSendMousePositionEvent(120, 220, 1920, 1080) != 0 ||
        LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, BUTTON_LEFT) != 0) {
        fprintf(stderr, "Failed to queue absolute click burst\n");
        destroyUnstartedInputStream();
        return false;
    }

    if (PltCreateThread("InputSend", inputSendThreadProc, NULL, &inputSendThread) != 0) {
        fprintf(stderr, "PltCreateThread failed for absolute click burst\n");
        destroyUnstartedInputStream();
        return false;
    }

    if (!waitForHoldersDrained(4, 500)) {
        fprintf(stderr, "Timed out draining absolute click burst\n");
        stopInputStream();
        destroyInputStream();
        return false;
    }

    rxCount = receiveServerPacketsNoClientFlush(received, 4, 20);
    uint32_t absSleepCalls = (uint32_t)atomic_load_explicit(&gSleepCalls, memory_order_relaxed);
    stopInputStream();
    destroyInputStream();
    settleLoopbackEnet();

    if (rxCount != 4 || absSleepCalls != 0) {
        fprintf(stderr, "FAIL: absolute click burst: rx=%d/4, sleepCalls=%u (expected 4, 0)\n",
                rxCount, absSleepCalls);
        return false;
    }

    printf("PASS: testQueuedClickSkipsBatchingSleep (rel and abs bursts: 4/4 delivered, 0 sleeps)\n");
    return true;
}

// Verify standalone motion-only mouse events still batch via PltSleepMs when packetQueue is empty.
static bool testMotionOnlyPreservesBatchingSleep(void) {
    RECEIVED_PACKET received[2];
    int rxCount;

    initializeInputStream();
    atomic_store_explicit(&initialized, true, memory_order_release);
    atomic_store_explicit(&gClockUs, 40000ULL, memory_order_relaxed);
    atomic_store_explicit(&gSendStepUs, 0ULL, memory_order_relaxed);
    atomic_store_explicit(&gSleepCalls, 0, memory_order_relaxed);
    atomic_store_explicit(&gSleepTotalMs, 0, memory_order_relaxed);

    if (PltCreateThread("InputSend", inputSendThreadProc, NULL, &inputSendThread) != 0) {
        fprintf(stderr, "PltCreateThread failed in motion-only test\n");
        destroyUnstartedInputStream();
        return false;
    }

    // Send first motion event and wait for it to drain (sets lastMousePacketTime = 40)
    if (LiSendMouseMoveEvent(3, 0) != 0 || !waitForHoldersDrained(1, 500)) {
        fprintf(stderr, "Failed to send first motion event\n");
        stopInputStream();
        destroyInputStream();
        return false;
    }

    // Send second motion event within the same millisecond with an empty queue
    if (LiSendMouseMoveEvent(4, 0) != 0 || !waitForHoldersDrained(1, 500)) {
        fprintf(stderr, "Failed to send second motion event\n");
        stopInputStream();
        destroyInputStream();
        return false;
    }

    // Wait for the second send call to complete
    uint64_t deadline = PltGetMillis() + 500;
    while (atomic_load_explicit(&gSendCalls, memory_order_relaxed) < 2 && PltGetMillis() < deadline) {
        PltSleepMs(1);
    }

    rxCount = receiveServerPacketsNoClientFlush(received, 2, 20);
    uint32_t sleepCalls = (uint32_t)atomic_load_explicit(&gSleepCalls, memory_order_relaxed);
    uint32_t sleepTotalMs = (uint32_t)atomic_load_explicit(&gSleepTotalMs, memory_order_relaxed);

    stopInputStream();
    destroyInputStream();
    settleLoopbackEnet();

    if (rxCount != 2 || sleepCalls != 1 || sleepTotalMs != MOUSE_BATCHING_INTERVAL_MS) {
        fprintf(stderr,
                "FAIL: motion-only batching: rx=%d/2, sleepCalls=%u, sleepTotalMs=%u (expected 2, 1, %d)\n",
                rxCount, sleepCalls, sleepTotalMs, MOUSE_BATCHING_INTERVAL_MS);
        return false;
    }

    printf("PASS: testMotionOnlyPreservesBatchingSleep (2/2 delivered, 1 sleep of %u ms)\n", sleepTotalMs);
    return true;
}

int main(void) {
    bool ok = true;

    memset(&StreamConfig, 0, sizeof(StreamConfig));
    memset(&ListenerCallbacks, 0, sizeof(ListenerCallbacks));
    ListenerCallbacks.connectionTerminated = testConnectionTerminated;

    if (initializePlatform() != 0) {
        fprintf(stderr, "initializePlatform() failed\n");
        return 1;
    }

    if (!setupLoopbackEnet()) {
        cleanupPlatform();
        return 1;
    }

    if (!testZeroDeltaCoalescedTailFlushesAllPhases()) {
        ok = false;
    }
    if (!testQueuedClickSkipsBatchingSleep()) {
        ok = false;
    }
    if (!testMotionOnlyPreservesBatchingSleep()) {
        ok = false;
    }

    teardownLoopbackEnet();
    cleanupPlatform();

    return ok ? 0 : 1;
}
