// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <filesystem>

// Exercise the real CDC loop without starting registry or shard threads.
#include "../cdc/CDC.cpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

struct CDCLeadershipTestDir {
    std::string path = "temp-cdc-leadership.XXXXXX";

    CDCLeadershipTestDir() {
        if (mkdtemp(path.data()) == nullptr) {
            throw SYSCALL_EXCEPTION("mkdtemp");
        }
    }

    ~CDCLeadershipTestDir() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

TEST_CASE("CDC promotion resets its append index to the released log") {
    bool abandonedAppend = false;
    SUBCASE("follower applied entries since startup") {}
    SUBCASE("previous leader abandoned an uncommitted append") {
        abandonedAppend = true;
    }

    _setCurrentTime(TernTime(1));
    CDCLeadershipTestDir dir;
    Logger logger(LogLevel::LOG_ERROR, STDERR_FILENO, false, false);
    std::shared_ptr<XmonAgent> xmon;
    Env env(logger, xmon, "cdc_leadership_test");
    CDCOptions options;
    options.logsDBOptions.dbDir = dir.path;

    SharedRocksDB sharedDB(logger, xmon, dir.path + "/db", dir.path + "/statistics");
    sharedDB.registerCFDescriptors(LogsDB::getColumnFamilyDescriptors());
    sharedDB.registerCFDescriptors(CDCDB::getColumnFamilyDescriptors());
    rocksdb::Options dbOptions;
    dbOptions.create_if_missing = true;
    dbOptions.create_missing_column_families = true;
    sharedDB.openTransactionDB(dbOptions);
    CDCDB db(logger, xmon, sharedDB);
    // Skip election voting for deterministic promotion, but retain replication
    // when an append must stay uncommitted across a leadership change.
    LogsDB logsDB(logger, xmon, sharedDB, 0, db.lastAppliedLogEntry(),
                  !abandonedAppend, true, false);
    AddrsInfo loopback;
    loopback[0].ip = Ip({127, 0, 0, 1});
    CDCShared shared(sharedDB, db, logsDB,
        {UDPSocketPair(env, loopback), UDPSocketPair(env, loopback)},
        logger, xmon, options.registryClientOptions);
    UDPSocketPair peer(env, loopback);
    std::array<AddrsInfo, LogsDB::REPLICA_COUNT> replicas{};
    replicas[0] = shared.socks[CDC_SOCK].addr();
    replicas[1] = peer.addr();
    shared.setReplicas(std::move(replicas));
    for (auto& shard : shared.shards) {
        shard.addrs = peer.addr();
    }
    CDCServer server(logger, xmon, options, shared);
    AES128Key key;
    expandKey(CDCKey, key);
    UDPSender sender;
    auto send = [&](const LogReqMsg& request) {
        sender.prepareOutgoingMessage(env, peer.addr(), 0, shared.socks[CDC_SOCK].addr()[0],
            [&](BincodeBuf& buf) { request.pack(buf, key); });
        sender.sendMessages(env, peer);
        server.step();
    };
    auto promote = [&] {
        _setCurrentTime(ternNow() + LogsDB::LEADER_INACTIVE_TIMEOUT + 1_ns);
        // A log read wakes the socket without refreshing leader activity.
        LogReqMsg request;
        request.id = 10;
        request.body.setLogRead().idx = 1;
        send(request);
        REQUIRE(logsDB.isLeader());
    };

    if (abandonedAppend) {
        promote();
        REQUIRE(logsDB.getLastReleased() == LogIdx(0));
        REQUIRE(db.lastAppliedLogEntry() == 0);

        LogReqMsg request;
        request.id = 11;
        auto& confirm = request.body.setNewLeaderConfirm();
        confirm.nomineeToken = LeaderToken(ReplicaId(1), Epoch(2));
        confirm.releasedIdx = 0;
        send(request);
        REQUIRE_FALSE(logsDB.isLeader());
    } else {
        auto bootstrap = CDCLogEntry::prepareBootstrapEntry();
        LogReqMsg request;
        request.id = 11;
        auto& write = request.body.setLogWrite();
        write.token = LeaderToken(ReplicaId(1), Epoch(1));
        write.idx = 1;
        write.lastReleased = 1;
        write.value.els.resize(bootstrap.packedSize());
        BincodeBuf buf((char*)write.value.els.data(), write.value.els.size());
        bootstrap.pack(buf);
        send(request);
        REQUIRE_FALSE(logsDB.isLeader());
        REQUIRE(db.lastAppliedLogEntry() == 1);
    }

    // Old code asserts: its counter is ahead after an abandoned append and
    // behind after following; LogsDB assigns from the current release point.
    promote();
    CHECK(logsDB.getLastReleased() == LogIdx(abandonedAppend ? 0 : 2));
    CHECK(db.lastAppliedLogEntry() == (abandonedAppend ? 0 : 2));
}
