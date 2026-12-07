// Copyright 2026 XTX Markets Technologies Limited
//
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unistd.h>

#include "../dbtools/ShardDBTools.hpp"
#include "BlockServicesCacheDB.hpp"
#include "LogsDB.hpp"
#include "RocksDBUtils.hpp"
#include "ShardDB.hpp"
#include "SharedRocksDB.hpp"

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

namespace fs = std::filesystem;

struct CleanupTestDir {
    std::string path = "temp-db-cleanup.XXXXXX";
    Logger logger{LogLevel::LOG_ERROR, STDERR_FILENO, false, false};
    std::shared_ptr<XmonAgent> xmon;

    CleanupTestDir() {
        if (!mkdtemp(path.data())) { throw SYSCALL_EXCEPTION("mkdtemp"); }
    }

    ~CleanupTestDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    std::unique_ptr<SharedRocksDB> open(const std::string& dbPath, bool create = false) {
        auto db = std::make_unique<SharedRocksDB>(logger, xmon, dbPath, "");
        db->registerCFDescriptors(ShardDB::getColumnFamilyDescriptors());
        db->registerCFDescriptors(LogsDB::getColumnFamilyDescriptors());
        db->registerCFDescriptors(BlockServicesCacheDB::getColumnFamilyDescriptors());
        rocksdb::Options options;
        options.create_if_missing = create;
        options.create_missing_column_families = create;
        db->open(options);
        return db;
    }
};

TEST_CASE("Interrupted shard cleanup preserves the recovery checkpoint") {
    CleanupTestDir dir;
    auto dbPath = dir.path + "/db";
    auto checkpointPath = dbPath + "_clean";
    {
        auto checkpoint = dir.open(checkpointPath, true);
        REQUIRE(checkpoint->db()->Put({}, "marker", "recovery checkpoint").ok());
    }

    bool originalComplete = false;
    bool originalPartial = false;
    SUBCASE("original is missing") {}
    SUBCASE("original was partly removed") {
        originalPartial = true;
        fs::create_directory(dbPath);
        std::ofstream(dbPath + "/remaining-file") << "original fragment";
    }
    SUBCASE("both copies survived") {
        originalComplete = true;
        auto original = dir.open(dbPath, true);
        REQUIRE(original->db()->Put({}, "marker", "original database").ok());
    }

    CHECK_THROWS_AS(ShardDBTools::cleanBlockServicesToFiles(dbPath), TernException);
    REQUIRE(fs::exists(checkpointPath));
    auto checkpoint = dir.open(checkpointPath);
    std::string value;
    REQUIRE(checkpoint->db()->Get({}, "marker", &value).ok());
    CHECK(value == "recovery checkpoint");
    if (originalComplete) {
        auto original = dir.open(dbPath);
        REQUIRE(original->db()->Get({}, "marker", &value).ok());
        CHECK(value == "original database");
    } else if (originalPartial) {
        std::ifstream remaining(dbPath + "/remaining-file");
        std::getline(remaining, value);
        CHECK(value == "original fragment");
    } else {
        CHECK_FALSE(fs::exists(dbPath));
    }
}

TEST_CASE("Shard cleanup refuses to run over a leftover original backup") {
    // State after an interrupted publish: the original was moved aside and the
    // cleaned copy was not (or only partly) moved into place.
    CleanupTestDir dir;
    auto dbPath = dir.path + "/db";
    auto backupPath = dbPath + "_old";
    {
        auto backup = dir.open(backupPath, true);
        REQUIRE(backup->db()->Put({}, "marker", "original database").ok());
    }
    {
        auto current = dir.open(dbPath, true);
        REQUIRE(current->db()->Put({}, "marker", "cleaned database").ok());
    }

    CHECK_THROWS_AS(ShardDBTools::cleanBlockServicesToFiles(dbPath), TernException);
    CHECK_FALSE(fs::exists(dbPath + "_clean"));
    std::string value;
    auto backup = dir.open(backupPath);
    REQUIRE(backup->db()->Get({}, "marker", &value).ok());
    CHECK(value == "original database");
    auto current = dir.open(dbPath);
    REQUIRE(current->db()->Get({}, "marker", &value).ok());
    CHECK(value == "cleaned database");
}

TEST_CASE("Shard cleanup publishes the cleaned database and can run again") {
    CleanupTestDir dir;
    auto dbPath = dir.path + "/db";
    auto retained = I64Value::Static(7);
    {
        auto original = dir.open(dbPath, true);
        REQUIRE(original->db()->Put({}, "marker", "unchanged metadata").ok());
        auto* cf = original->getCF("blockServicesToFiles");
        REQUIRE(original->db()->Put({}, cf, "zero", I64Value::Static(0).toSlice()).ok());
        REQUIRE(original->db()->Put({}, cf, "live", retained.toSlice()).ok());
    }

    for (int attempt = 0; attempt < 2; ++attempt) {
        REQUIRE_NOTHROW(ShardDBTools::cleanBlockServicesToFiles(dbPath));
        CHECK_FALSE(fs::exists(dbPath + "_clean"));
        CHECK_FALSE(fs::exists(dbPath + "_old"));
        auto cleaned = dir.open(dbPath);
        std::string value;
        REQUIRE(cleaned->db()->Get({}, "marker", &value).ok());
        CHECK(value == "unchanged metadata");
        auto* cf = cleaned->getCF("blockServicesToFiles");
        CHECK(cleaned->db()->Get({}, cf, "zero", &value).IsNotFound());
        REQUIRE(cleaned->db()->Get({}, cf, "live", &value).ok());
        CHECK(value == retained.toSlice().ToString());
    }
}
