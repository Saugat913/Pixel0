#include "pixelzero/storage/storage.hpp"

#include "sqlite3.h"

#include <algorithm>
#include <cstring>

namespace pixelzero::storage {

Database::~Database() {
    close();
}

Status Database::open(const std::string& path) {
    std::lock_guard<std::mutex> lock(db_mutex_);
    if (db_) { sqlite3_close(db_); db_ = nullptr; }
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
        return Status::Error(ErrorDomain::Storage, 1, "Failed to open SQLite database");
    }
    return Status::Ok();
}

void Database::close() {
    std::lock_guard<std::mutex> lock(db_mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

Promise<bool> Database::exec_async(Runtime& rt, std::string sql) {
    return rt.run_async<bool>([this, sql = std::move(sql)]() -> Result<bool> {
        std::lock_guard<std::mutex> lock(db_mutex_);
        if (!db_) return Err<bool>(Status::Error(ErrorDomain::Storage, 2, "Database not open"));
        char* errmsg = nullptr;
        int rc = sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &errmsg);
        if (rc != SQLITE_OK) {
            std::string msg = errmsg ? errmsg : "SQLite exec error";
            if (errmsg) sqlite3_free(errmsg);
            return Err<bool>(Status::Error(ErrorDomain::Storage, rc, msg));
        }
        return true;
    });
}

Promise<std::vector<SqlRow>> Database::query_async(Runtime& rt, std::string sql) {
    return rt.run_async<std::vector<SqlRow>>([this, sql = std::move(sql)]() -> Result<std::vector<SqlRow>> {
        std::lock_guard<std::mutex> lock(db_mutex_);
        if (!db_) return Err<std::vector<SqlRow>>(Status::Error(ErrorDomain::Storage, 2, "Database not open"));
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            return Err<std::vector<SqlRow>>(Status::Error(ErrorDomain::Storage, 3, sqlite3_errmsg(db_)));
        }
        std::vector<SqlRow> rows;
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            int cols = sqlite3_column_count(stmt);
            SqlRow row;
            row.columns.reserve(static_cast<size_t>(cols));
            row.values.reserve(static_cast<size_t>(cols));
            for (int i = 0; i < cols; ++i) {
                row.columns.emplace_back(sqlite3_column_name(stmt, i));
                const unsigned char* txt = sqlite3_column_text(stmt, i);
                row.values.emplace_back(txt ? reinterpret_cast<const char*>(txt) : "");
            }
            rows.push_back(std::move(row));
        }
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            return Err<std::vector<SqlRow>>(Status::Error(ErrorDomain::Storage, rc, sqlite3_errmsg(db_)));
        }
        return rows;
    });
}

Promise<bool> Database::migrate_async(Runtime& rt, std::vector<Migration> migrations) {
    return rt.run_async<bool>([this, migrations = std::move(migrations)]() mutable -> Result<bool> {
        std::lock_guard<std::mutex> lock(db_mutex_);
        if (!db_) return Err<bool>(Status::Error(ErrorDomain::Storage, 2, "Database not open"));

        std::sort(migrations.begin(), migrations.end(),
                  [](const Migration& a, const Migration& b) { return a.version < b.version; });

        int64_t current_ver = 0;
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &stmt, nullptr) == SQLITE_OK) {
            if (sqlite3_step(stmt) == SQLITE_ROW) current_ver = sqlite3_column_int64(stmt, 0);
            sqlite3_finalize(stmt);
        }

        for (const auto& m : migrations) {
            if (m.version <= current_ver) continue;
            if (sqlite3_exec(db_, "BEGIN", nullptr, nullptr, nullptr) != SQLITE_OK) {
                return Err<bool>(Status::Error(ErrorDomain::Storage, 4, "BEGIN failed"));
            }
            char* errmsg = nullptr;
            if (sqlite3_exec(db_, m.sql.c_str(), nullptr, nullptr, &errmsg) != SQLITE_OK) {
                sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
                std::string msg = errmsg ? errmsg : "Migration failed";
                if (errmsg) sqlite3_free(errmsg);
                return Err<bool>(Status::Error(ErrorDomain::Storage, 5, msg));
            }
            std::string set_ver = "PRAGMA user_version = " + std::to_string(m.version);
            sqlite3_exec(db_, set_ver.c_str(), nullptr, nullptr, nullptr);
            sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr);
            current_ver = m.version;
        }
        return true;
    });
}

EncryptedKvStore::EncryptedKvStore(crypto::Key256 master_key) : key_(master_key) {}

Status EncryptedKvStore::put(std::string_view key, std::string_view plaintext) {
    auto rnd = crypto::random_bytes(12);
    crypto::Nonce96 nonce{};
    std::memcpy(nonce.data(), rnd.data(), 12);
    auto aad = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(key.data()), key.size());
    auto pt = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(plaintext.data()), plaintext.size());
    auto enc = crypto::aead_encrypt(key_, nonce, pt, aad);

    std::lock_guard<std::mutex> lock(mutex_);
    store_[std::string(key)] = Record{nonce, std::move(enc.ciphertext), enc.tag};
    return Status::Ok();
}

Result<std::string> EncryptedKvStore::get(std::string_view key) const {
    Record rec;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = store_.find(std::string(key));
        if (it == store_.end()) return Err<std::string>(Status::NotFound("KV key not found"));
        rec = it->second;
    }
    auto aad = std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(key.data()), key.size());
    auto dec = crypto::aead_decrypt(key_, rec.nonce, rec.ciphertext, rec.tag, aad);
    if (!dec.has_value()) return Err<std::string>(dec.error());
    return std::string(reinterpret_cast<const char*>(dec->data()), dec->size());
}

void EncryptedKvStore::erase(std::string_view key) {
    std::lock_guard<std::mutex> lock(mutex_);
    store_.erase(std::string(key));
}

} // namespace pixelzero::storage
