#include <doctest/doctest.h>

#include "comms/PacketServer.h"
#include "util/SharedQueue.h"

TEST_CASE("M9 packet replay applies backpressure and preserves FIFO order")
{
    SharedQueue queue;
    PacketServer server;
    server.begin(&queue);

    for (int i = 0; i < 16; ++i) {
        CHECK(server.available());
        CHECK(server.sendPacket(DataPacket<int>(i, i)));
    }
    CHECK_FALSE(server.available());
    CHECK_FALSE(server.sendPacket(DataPacket<int>(16, 16)));
    CHECK(queue.serverQueueSize() == 16);

    for (int i = 0; i < 16; ++i) {
        auto packet = queue.clientReceive();
        REQUIRE(packet);
        CHECK(packet->getPacketId() == i);
        CHECK(static_cast<DataPacket<int> *>(packet.get())->getData() == i);
    }
    CHECK(server.available());
    CHECK(server.sendPacket(DataPacket<int>(16, 16)));
    CHECK(queue.clientReceive()->getPacketId() == 16);
}

TEST_CASE("A large replay resumes after the M9 queue fills")
{
    SharedQueue queue;
    PacketServer server;
    server.begin(&queue);
    int produced = 0;
    int consumed = 0;
    while (consumed < 500) {
        while (produced < 500 && server.available()) {
            REQUIRE(server.sendPacket(DataPacket<int>(produced, produced)));
            ++produced;
        }
        CHECK(queue.serverQueueSize() <= 16);
        auto packet = queue.clientReceive();
        REQUIRE(packet);
        CHECK(packet->getPacketId() == consumed++);
    }
    CHECK(produced == 500);
    CHECK(queue.serverQueueSize() == 0);
}
