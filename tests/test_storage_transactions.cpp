#include "sqlite3.h"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

static void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static int64_t scalar(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    check(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK, sql);
    check(sqlite3_step(stmt) == SQLITE_ROW, sql);
    const auto result = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return result;
}

int main() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = fs::temp_directory_path() / ("pixelzero-tx-" + std::to_string(stamp));
    check(fs::create_directory(dir), "Expected a fresh temporary directory");
    const auto path = (dir / "sample.db").string();
    auto open = [&] {
        sqlite3* db = nullptr;
        check(sqlite3_open(path.c_str(), &db) == SQLITE_OK, "open");
        return db;
    };
    auto exec = [](sqlite3* db, const char* sql) {
        check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK, sql);
    };
    auto* db = open();
    exec(db, "CREATE TABLE items (id INTEGER); PRAGMA user_version = 1");
    exec(db, "BEGIN; PRAGMA user_version = 2");
    check(sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_ERROR, "nested begin");
    exec(db, "ROLLBACK");
    check(scalar(db, "PRAGMA user_version") == 1, "rolled back version");

    exec(db, "BEGIN; INSERT INTO items VALUES (9); PRAGMA user_version = 3");
    sqlite3_close(db);
    db = open();
    check(scalar(db, "PRAGMA user_version") == 1, "uncommitted version after close");
    sqlite3_stmt* stmt = nullptr;
    check(sqlite3_prepare_v2(db, "SELECT id FROM items", -1, &stmt, nullptr) == SQLITE_OK, "select");
    check(sqlite3_step(stmt) == SQLITE_DONE, "uncommitted row after close");
    sqlite3_finalize(stmt);

    auto* reader = open();
    exec(db, "BEGIN; INSERT INTO items VALUES (7); PRAGMA user_version = 4; COMMIT");
    sqlite3_close(db);
    check(sqlite3_exec(reader, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_ERROR, "idle commit");
    sqlite3_close(reader);
    db = open();
    check(scalar(db, "PRAGMA user_version") == 4, "stale reader lost version");
    check(scalar(db, "SELECT id FROM items") == 7, "stale reader lost row");
    sqlite3_close(db);
    fs::remove(dir / "sample.db");
    fs::remove(dir);
    std::cout << "[PASS] File-backed transaction rollback, close and reopen\n";
}
