// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <filesystem>

#include "../shard/Shard.cpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

struct RequestCleanupTestDir {
    std::string path = "temp-shard-request-cleanup.XXXXXX";

    RequestCleanupTestDir() {
        if (mkdtemp(path.data()) == nullptr) {
            throw SYSCALL_EXCEPTION("mkdtemp");
        }
    }

    ~RequestCleanupTestDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct RequestCleanupTestClock {
    RequestCleanupTestClock() { _setCurrentTime(TernTime(1'000'000'000)); }
    ~RequestCleanupTestClock() { _setCurrentTime(TernTime(0)); }
};

TEST_CASE("A reused log index answers the new request after leadership loss") {
    RequestCleanupTestClock clock;
    RequestCleanupTestDir dir;
    Logger logger(LogLevel::LOG_ERROR, STDERR_FILENO, false, false);
    std::shared_ptr<XmonAgent> xmon;
    Env env(logger, xmon, "request_cleanup_test");
    ShardOptions options;
    options.shardId = 0;
    options.logsDBOptions.dbDir = dir.path;
    options.logsDBOptions.replicaId = 0;
    options.logsDBOptions.avoidBeingLeader = false;
    options.heartbeatEmissionInterval = 0;

    SharedRocksDB db(logger, xmon, dir.path + "/db", dir.path + "/statistics");
    db.registerCFDescriptors(ShardDB::getColumnFamilyDescriptors());
    db.registerCFDescriptors(LogsDB::getColumnFamilyDescriptors());
    db.registerCFDescriptors(BlockServicesCacheDB::getColumnFamilyDescriptors());
    rocksdb::Options dbOptions;
    dbOptions.create_if_missing = true;
    dbOptions.create_missing_column_families = true;
    dbOptions.manual_wal_flush = true;
    db.open(dbOptions);
    BlockServicesCacheDB cache(logger, xmon, db, 0_sec, 0, 0, 0);
    ShardDB shardDB(logger, xmon, options.shardId, 0, DEFAULT_DEADLINE_INTERVAL, db, cache);
    // Skip quorum election, but retain replication so writes stay pending until acknowledged.
    LogsDB logsDB(logger, xmon, db, 0, shardDB.lastAppliedLogEntry(), false, true, false);

    AddrsInfo loopback;
    loopback[0].ip = Ip({127, 0, 0, 1});
    ShardShared shared(options, db, cache, shardDB, logsDB, UDPSocketPair(env, loopback), logger, xmon);
    shared.isBlockServiceCacheInitiated = true;
    auto writer = std::make_unique<ShardWriter>(logger, xmon, shared);
    std::array<UDPSocketPair, 1> client{UDPSocketPair(env, loopback)};

    auto submit = [&](uint64_t id) {
        ShardReq request;
        request.protocol = SHARD_REQ_PROTOCOL_VERSION;
        request.msg.id = id;
        request.msg.body.setSetDirectoryInfo().id = ROOT_DIR_INODE_ID;
        request.receivedAt = ternNow();
        request.clientAddr = client[0].addr()[0];
        request.sockIx = 0;
        std::vector<ShardReq> requests;
        requests.emplace_back(std::move(request));
        REQUIRE(shared.writerShardReqQueue.push(requests) == 1);
        writer->step();
    };

    _setCurrentTime(ternNow() + LogsDB::LEADER_INACTIVE_TIMEOUT + 1_ns);
    submit(100);
    REQUIRE(logsDB.isLeader());
    REQUIRE(logsDB.getLastReleased() == LogIdx(0));

    // A higher-term leader discards the uncommitted entry and its client request.
    std::vector<LogsDBRequest> preemption;
    auto& preempt = preemption.emplace_back();
    preempt.replicaId = 1;
    preempt.msg.id = 1;
    auto& confirm = preempt.msg.body.setNewLeaderConfirm();
    confirm.nomineeToken = LeaderToken(ReplicaId(1), Epoch(2));
    confirm.releasedIdx = LogIdx(0);
    REQUIRE(shared.logsDBRequestQueue.push(preemption) == 1);
    writer->step();
    REQUIRE_FALSE(logsDB.isLeader());

    // Re-election starts at the same released index. Request 200 must replace 100.
    _setCurrentTime(ternNow() + LogsDB::LEADER_INACTIVE_TIMEOUT + 1_ns);
    submit(200);
    REQUIRE(logsDB.isLeader());
    REQUIRE(logsDB.getLastReleased() == LogIdx(0));

    // Acknowledge two real replication requests, committing the reused log index.
    _setCurrentTime(ternNow() + LogsDB::RESPONSE_TIMEOUT + 1_ns);
    std::vector<LogsDBRequest> incoming;
    std::vector<LogsDBResponse> acknowledgements;
    logsDB.processIncomingMessages(incoming, acknowledgements);
    std::vector<LogsDBRequest*> outgoing;
    std::vector<LogsDBResponse> responses;
    logsDB.getOutgoingMessages(outgoing, responses);
    for (const auto* request : outgoing) {
        if (request->msg.body.kind() != LogMessageKind::LOG_WRITE) { continue; }
        REQUIRE(request->msg.body.getLogWrite().idx == LogIdx(1));
        auto& response = acknowledgements.emplace_back();
        response.replicaId = request->replicaId;
        response.msg.id = request->msg.id;
        response.msg.body.setLogWrite().result = TernError::NO_ERROR;
        if (acknowledgements.size() == 2) { break; }
    }
    REQUIRE(acknowledgements.size() == 2);
    logsDB.processIncomingMessages(incoming, acknowledgements);
    REQUIRE(logsDB.getLastReleased() == LogIdx(1));
    writer->step();

    UDPReceiver<1> receiver;
    REQUIRE(receiver.receiveMessages(env, client, -1, 1_sec));
    auto& received = receiver.messages()[0];
    REQUIRE(received.size() == 1);
    ShardRespMsg response;
    response.unpack(received[0].buf);
    CHECK(response.id == 200);
    CHECK(response.body.kind() == ShardMessageKind::SET_DIRECTORY_INFO);
}
