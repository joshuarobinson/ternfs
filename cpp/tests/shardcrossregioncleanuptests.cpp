// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <filesystem>

#include "../shard/Shard.cpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

struct ShardCrossRegionCleanupTest {
    static void addWaits(ShardWriter& writer, IpPort client) {
        // Model a completed CDC operation still waiting for a secondary.
        auto& wait = writer._crossRegionWaitResponses[101];
        wait.idx = 0;
        wait.createdAt = ternNow();
        wait.originalRequest.protocol = CDC_TO_SHARD_REQ_PROTOCOL_VERSION;
        wait.originalRequest.msg.id = 101;
        wait.originalRequest.msg.body.setStatDirectory().id = ROOT_DIR_INODE_ID;
        wait.originalRequest.receivedAt = ternNow();
        wait.originalRequest.clientAddr = client;
        wait.originalRequest.sockIx = 0;
        wait.responseToSend.id = 101;
        wait.responseToSend.body.checkPointIdx = 0;
        wait.responseToSend.body.resp.setStatDirectory();
        wait.locationStates.emplace(1, CrossRegionLocationState{ternNow(), 102});
        writer._waitReqIdToResponseId.emplace(102, 101);
        writer._inFlightRequestKeys.emplace(101, client);

        // Incoming wait requests also belong to this leader's request keys.
        ShardReq request;
        request.protocol = SHARD_REQ_PROTOCOL_VERSION;
        request.msg.id = 103;
        request.msg.body.setWaitStateApplied().idx = 1;
        request.receivedAt = ternNow();
        request.clientAddr = client;
        request.sockIx = 0;
        writer._waitStateRequests.emplace(std::make_pair(LogIdx(1), 103), std::move(request));
        writer._inFlightRequestKeys.emplace(103, client);
    }

    static void preempt(ShardWriter& writer, uint64_t epoch) {
        auto& request = writer._logsDBRequests.emplace_back();
        request.replicaId = 1;
        request.sentTime = ternNow();
        request.msg.id = 104;
        request.msg.body.setNewLeader().nomineeToken = LeaderToken(1, Epoch(epoch + 1));
    }

    static void acknowledge(ShardWriter& writer, IpPort secondary) {
        auto& response = writer._waitResponses.emplace_back();
        response.msg.id = 102;
        response.msg.body.setWaitStateApplied();
        response.clientAddr = secondary;
    }

    static bool waitsEmpty(const ShardWriter& writer) {
        return writer._waitStateRequests.empty() &&
            writer._crossRegionWaitResponses.empty() &&
            writer._waitReqIdToResponseId.empty() &&
            writer._inFlightRequestKeys.empty();
    }
};

TEST_CASE("Leadership loss abandons cross-region replies and their request keys together") {
    std::string path = "temp-shard-cross-region.XXXXXX";
    REQUIRE(mkdtemp(path.data()) != nullptr);
    struct Cleanup {
        std::string path;
        ~Cleanup() {
            std::error_code error;
            std::filesystem::remove_all(path, error);
        }
    } cleanup{path};

    Logger logger(LogLevel::LOG_ERROR, STDERR_FILENO, false, false);
    std::shared_ptr<XmonAgent> xmon;
    Env env(logger, xmon, "cross_region_cleanup_test");
    ShardOptions options;
    options.shardId = 0;
    options.logsDBOptions.dbDir = path;
    options.logsDBOptions.replicaId = 0;
    options.logsDBOptions.noReplication = true;
    options.heartbeatEmissionInterval = 0;
    options.regionStalenessThreshold = 1_hours;

    SharedRocksDB db(logger, xmon, path + "/db", path + "/statistics");
    db.registerCFDescriptors(ShardDB::getColumnFamilyDescriptors());
    db.registerCFDescriptors(LogsDB::getColumnFamilyDescriptors());
    db.registerCFDescriptors(BlockServicesCacheDB::getColumnFamilyDescriptors());
    rocksdb::Options dbOptions;
    dbOptions.create_if_missing = true;
    dbOptions.create_missing_column_families = true;
    dbOptions.manual_wal_flush = true;
    db.open(dbOptions);
    BlockServicesCacheDB cache(logger, xmon, db, 0_sec, 0, 0, 0);
    ShardDB shardDB(logger, xmon, 0, 0, DEFAULT_DEADLINE_INTERVAL, db, cache);
    LogsDB logsDB(logger, xmon, db, 0, shardDB.lastAppliedLogEntry(), true, false, false);
    AddrsInfo loopback;
    loopback[0].ip = Ip({127, 0, 0, 1});
    ShardShared shared(options, db, cache, shardDB, logsDB, UDPSocketPair(env, loopback), logger, xmon);
    auto writer = std::make_unique<ShardWriter>(logger, xmon, shared);
    writer->logsDBStep();
    REQUIRE(logsDB.isLeader());

    UDPSocketPair client(env, loopback);
    FullShardInfo secondary;
    secondary.locationId = 1;
    secondary.isLeader = true;
    secondary.lastSeen = ternNow();
    secondary.addrs = client.addr();
    shared.setLeadersAtOtherLocations({secondary});
    ShardCrossRegionCleanupTest::addWaits(*writer, client.addr()[0]);

    SUBCASE("secondary disappears during failover") {
        shared.setLeadersAtOtherLocations({});
    }
    SUBCASE("late secondary acknowledgement arrives during failover") {
        ShardCrossRegionCleanupTest::acknowledge(*writer, client.addr()[0]);
    }

    ShardCrossRegionCleanupTest::preempt(*writer, logsDB.getStats().currentEpoch.load());
    // The production step loses leadership, clears request keys, then handles
    // wait completions. A disappearing secondary used to reach a fatal erase.
    writer->logsDBStep();
    CHECK_FALSE(logsDB.isLeader());
    CHECK(ShardCrossRegionCleanupTest::waitsEmpty(*writer));
}
