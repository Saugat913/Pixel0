#pragma once

#include "pixelzero/crypto/crypto.hpp"
#include "pixelzero/foundation/promise.hpp"
#include "pixelzero/foundation/runtime.hpp"
#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct sqlite3;

namespace pixelzero::storage {

struct SqlRow {
    std::vector<std::string> columns;
    std::vector<std::string> values;
};

struct Migration {
    int64_t version = 1;
    std::string sql;
};

// Async SQLite Database backed by vendored SQLite + Worker Pool
class Database {
public:
    Database() = default;
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    Status open(const std::string& path);
    // Wait for the current statement. Pending operations on this connection
    // fail once closed, even if the Database is reopened on a different file.
    void close();

    Promise<bool> exec_async(Runtime& rt, std::string sql);
    Promise<std::vector<SqlRow>> query_async(Runtime& rt, std::string sql);
    Promise<bool> migrate_async(Runtime& rt, std::vector<Migration> migrations);

private:
    struct Connection;
    std::shared_ptr<Connection> connection();
    void close_locked();

    std::mutex db_mutex_;
    std::shared_ptr<Connection> connection_;
};

// Encrypted Key-Value Store (AEAD-encrypted values; backed by Keystore/Keychain key on device)
class EncryptedKvStore {
public:
    explicit EncryptedKvStore(crypto::Key256 master_key);

    Status put(std::string_view key, std::string_view plaintext);
    Result<std::string> get(std::string_view key) const;
    void erase(std::string_view key);

private:
    struct Record {
        crypto::Nonce96 nonce{};
        std::vector<uint8_t> ciphertext;
        crypto::AuthTag128 tag{};
    };

    crypto::Key256 key_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, Record> store_;
};

} // namespace pixelzero::storage
