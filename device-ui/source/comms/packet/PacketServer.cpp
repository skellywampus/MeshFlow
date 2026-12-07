#include "comms/PacketServer.h"
#include "util/SharedQueue.h"
#include <assert.h>

// The M9 replays its node database to the UI during startup. Each queued
// FromRadio owns a complete protobuf object, so allowing 300 in flight can
// consume the internal heap just as Wi-Fi needs it. PacketAPI checks
// available() before advancing its replay, so this applies backpressure
// without discarding node records or live packets.
#ifdef ELECROW_ThinkNode_M9
const uint32_t max_packet_queue_size = 16;
#else
const uint32_t max_packet_queue_size = 300;
#endif

SharedQueue *sharedQueue = nullptr;

PacketServer *packetServer = nullptr;

PacketServer::PacketServer() : queue(nullptr) {}

PacketServer *PacketServer::init(void)
{
    packetServer = new PacketServer;
    sharedQueue = new SharedQueue;
    packetServer->begin(sharedQueue);
    return packetServer;
}

void PacketServer::begin(SharedQueue *_queue)
{
    queue = _queue;
}

Packet::PacketPtr PacketServer::receivePacket(void)
{
    assert(queue);
    if (queue->clientQueueSize() == 0)
        return {nullptr};
    return queue->serverReceive();
}

bool PacketServer::sendPacket(Packet &&p)
{
    assert(queue);
    if (queue->serverQueueSize() >= max_packet_queue_size) {
        return false;
    }
    queue->serverSend(std::move(p));
    return true;
}

bool PacketServer::hasData() const
{
    assert(queue);
    return queue->clientQueueSize() > 0;
}

bool PacketServer::available() const
{
    assert(queue);
    return queue->serverQueueSize() < max_packet_queue_size;
}
