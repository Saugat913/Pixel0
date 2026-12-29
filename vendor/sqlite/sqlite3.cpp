#include "sqlite3.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <variant>
#include <vector>

namespace {

struct Cell {
    int type = SQLITE_NULL;
    int64_t i64 = 0;
    double f64 = 0.0;
    std::string text;

    std::string as_string() const {
        if (type == SQLITE_INTEGER) return std::to_string(i64);
        if (type == SQLITE_FLOAT) return std::to_string(f64);
        if (type == SQLITE_TEXT) return text;
        return "";
    }
};

struct Table {
    std::vector<std::string> columns;
    std::vector<std::vector<Cell>> rows;
};

std::string trim(std::string s) {
    auto is_ws = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && is_ws(s.front())) s.erase(s.begin());
    while (!s.empty() && is_ws(s.back())) s.pop_back();
    return s;
}

std::string to_upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::vector<std::string> split_csv(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quote = false;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '\'') {
            in_quote = !in_quote;
            cur.push_back(c);
        } else if (c == ',' && !in_quote) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!trim(cur).empty()) out.push_back(trim(cur));
    return out;
}

Cell parse_literal(const std::string& raw, const std::vector<Cell>& bindings, size_t& bind_cursor) {
    std::string s = trim(raw);
    if (s == "?") {
        if (bind_cursor < bindings.size()) return bindings[bind_cursor++];
        return Cell{};
    }
    if (to_upper(s) == "NULL") return Cell{};
    if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
        Cell c; c.type = SQLITE_TEXT; c.text = s.substr(1, s.size() - 2);
        return c;
    }
    if (s.find('.') != std::string::npos) {
        Cell c; c.type = SQLITE_FLOAT; c.f64 = std::atof(s.c_str()); c.i64 = static_cast<int64_t>(c.f64);
        return c;
    }
    Cell c; c.type = SQLITE_INTEGER; c.i64 = std::atoll(s.c_str()); c.f64 = static_cast<double>(c.i64);
    return c;
}

} // namespace

struct sqlite3 {
    std::string path;
    std::map<std::string, Table> tables;
    std::map<std::string, Table> tx_snapshot;
    int64_t tx_user_version = 0;
    bool in_tx = false;
    int64_t user_version = 0;
    std::string last_error;

    void save_if_file() {
        if (path.empty() || path == ":memory:") return;
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << "CHSQL1\n" << user_version << "\n" << tables.size() << "\n";
        for (const auto& [name, tbl] : tables) {
            out << name << "\n" << tbl.columns.size() << "\n";
            for (const auto& col : tbl.columns) out << col << "\n";
            out << tbl.rows.size() << "\n";
            for (const auto& row : tbl.rows) {
                for (const auto& cell : row) {
                    out << cell.type << "\n";
                    if (cell.type == SQLITE_INTEGER) out << cell.i64 << "\n";
                    else if (cell.type == SQLITE_FLOAT) out << cell.f64 << "\n";
                    else if (cell.type == SQLITE_TEXT) out << cell.text.size() << "\n" << cell.text << "\n";
                }
            }
        }
    }

    void load_if_file() {
        if (path.empty() || path == ":memory:") return;
        std::ifstream in(path, std::ios::binary);
        if (!in) return;
        std::string magic;
        if (!std::getline(in, magic) || magic != "CHSQL1") return;
        size_t tcount = 0;
        in >> user_version >> tcount;
        in.ignore(1);
        for (size_t t = 0; t < tcount; ++t) {
            std::string name;
            std::getline(in, name);
            size_t ccount = 0;
            in >> ccount; in.ignore(1);
            Table tbl;
            for (size_t c = 0; c < ccount; ++c) {
                std::string col; std::getline(in, col);
                tbl.columns.push_back(col);
            }
            size_t rcount = 0;
            in >> rcount; in.ignore(1);
            for (size_t r = 0; r < rcount; ++r) {
                std::vector<Cell> row(ccount);
                for (size_t c = 0; c < ccount; ++c) {
                    in >> row[c].type; in.ignore(1);
                    if (row[c].type == SQLITE_INTEGER) { in >> row[c].i64; in.ignore(1); row[c].f64 = static_cast<double>(row[c].i64); }
                    else if (row[c].type == SQLITE_FLOAT) { in >> row[c].f64; in.ignore(1); row[c].i64 = static_cast<int64_t>(row[c].f64); }
                    else if (row[c].type == SQLITE_TEXT) {
                        size_t len = 0; in >> len; in.ignore(1);
                        row[c].text.resize(len);
                        in.read(row[c].text.data(), static_cast<std::streamsize>(len));
                        in.ignore(1);
                    }
                }
                tbl.rows.push_back(std::move(row));
            }
            tables[name] = std::move(tbl);
        }
    }
};

struct sqlite3_stmt {
    sqlite3* db = nullptr;
    std::string sql;
    std::vector<Cell> bindings;
    bool executed = false;
    std::vector<std::string> result_cols;
    std::vector<std::vector<Cell>> result_rows;
    size_t cursor = 0;
    std::vector<std::string> text_cache;
};

static int execute_single(sqlite3* db, const std::string& raw_sql,
                          const std::vector<Cell>& bindings,
                          std::vector<std::string>& out_cols,
                          std::vector<std::vector<Cell>>& out_rows) {
    std::string sql = trim(raw_sql);
    while (!sql.empty() && sql.back() == ';') sql.pop_back();
    sql = trim(sql);
    if (sql.empty()) return SQLITE_OK;

    std::string up = to_upper(sql);
    size_t bind_cursor = 0;

    if (up.rfind("BEGIN", 0) == 0) {
        if (db->in_tx) {
            db->last_error = "transaction already active";
            return SQLITE_ERROR;
        }
        db->tx_snapshot = db->tables;
        db->tx_user_version = db->user_version;
        db->in_tx = true;
        return SQLITE_OK;
    }
    if (up.rfind("COMMIT", 0) == 0) {
        if (!db->in_tx) {
            db->last_error = "no active transaction";
            return SQLITE_ERROR;
        }
        db->in_tx = false;
        db->tx_snapshot.clear();
        db->save_if_file();
        return SQLITE_OK;
    }
    if (up.rfind("ROLLBACK", 0) == 0) {
        if (db->in_tx) {
            db->tables = std::move(db->tx_snapshot);
            db->user_version = db->tx_user_version;
            db->in_tx = false;
        }
        return SQLITE_OK;
    }
    if (up.rfind("PRAGMA USER_VERSION", 0) == 0) {
        auto eq = sql.find('=');
        if (eq != std::string::npos) {
            db->user_version = std::atoll(trim(sql.substr(eq + 1)).c_str());
            if (!db->in_tx) db->save_if_file();
        } else {
            out_cols = {"user_version"};
            Cell c; c.type = SQLITE_INTEGER; c.i64 = db->user_version;
            out_rows.push_back({c});
        }
        return SQLITE_OK;
    }
    if (up.rfind("CREATE TABLE", 0) == 0) {
        auto lp = sql.find('(');
        auto rp = sql.rfind(')');
        if (lp == std::string::npos || rp == std::string::npos || rp <= lp) {
            db->last_error = "Invalid CREATE TABLE syntax";
            return SQLITE_ERROR;
        }
        std::string header = trim(sql.substr(12, lp - 12));
        std::string hup = to_upper(header);
        bool if_not_exists = false;
        if (hup.rfind("IF NOT EXISTS", 0) == 0) {
            if_not_exists = true;
            header = trim(header.substr(13));
        }
        if (db->tables.count(header)) {
            if (if_not_exists) return SQLITE_OK;
            db->last_error = "Table already exists: " + header;
            return SQLITE_ERROR;
        }
        Table tbl;
        for (const auto& def : split_csv(sql.substr(lp + 1, rp - lp - 1))) {
            std::istringstream iss(def);
            std::string col; iss >> col;
            if (!col.empty()) tbl.columns.push_back(col);
        }
        db->tables[header] = std::move(tbl);
        if (!db->in_tx) db->save_if_file();
        return SQLITE_OK;
    }
    if (up.rfind("INSERT", 0) == 0) {
        bool replace = up.find("OR REPLACE") != std::string::npos;
        auto into_pos = up.find("INTO");
        auto val_pos = up.find("VALUES");
        if (into_pos == std::string::npos || val_pos == std::string::npos) {
            db->last_error = "Invalid INSERT syntax";
            return SQLITE_ERROR;
        }
        std::string target = trim(sql.substr(into_pos + 4, val_pos - (into_pos + 4)));
        std::string tname = target;
        std::vector<std::string> col_names;
        auto lp = target.find('(');
        if (lp != std::string::npos) {
            tname = trim(target.substr(0, lp));
            auto rp = target.rfind(')');
            col_names = split_csv(target.substr(lp + 1, rp - lp - 1));
        }
        auto it = db->tables.find(tname);
        if (it == db->tables.end()) {
            db->last_error = "No such table: " + tname;
            return SQLITE_ERROR;
        }
        auto vlp = sql.find('(', val_pos);
        auto vrp = sql.rfind(')');
        if (vlp == std::string::npos || vrp == std::string::npos) return SQLITE_ERROR;
        auto vals = split_csv(sql.substr(vlp + 1, vrp - vlp - 1));
        std::vector<Cell> row(it->second.columns.size());
        if (col_names.empty()) {
            for (size_t i = 0; i < vals.size() && i < row.size(); ++i) {
                row[i] = parse_literal(vals[i], bindings, bind_cursor);
            }
        } else {
            for (size_t i = 0; i < col_names.size() && i < vals.size(); ++i) {
                auto cit = std::find(it->second.columns.begin(), it->second.columns.end(), col_names[i]);
                if (cit != it->second.columns.end()) {
                    size_t idx = static_cast<size_t>(std::distance(it->second.columns.begin(), cit));
                    row[idx] = parse_literal(vals[i], bindings, bind_cursor);
                }
            }
        }
        if (replace && !row.empty()) {
            std::string key = row[0].as_string();
            for (auto& existing : it->second.rows) {
                if (!existing.empty() && existing[0].as_string() == key) {
                    existing = std::move(row);
                    if (!db->in_tx) db->save_if_file();
                    return SQLITE_OK;
                }
            }
        }
        it->second.rows.push_back(std::move(row));
        if (!db->in_tx) db->save_if_file();
        return SQLITE_OK;
    }
    if (up.rfind("SELECT", 0) == 0) {
        auto from_pos = up.find(" FROM ");
        if (from_pos == std::string::npos) return SQLITE_ERROR;
        std::string sel = trim(sql.substr(6, from_pos - 6));
        std::string rest = trim(sql.substr(from_pos + 6));
        std::string rest_up = to_upper(rest);
        std::string tname = rest;
        std::string where_clause;
        auto where_pos = rest_up.find(" WHERE ");
        if (where_pos != std::string::npos) {
            tname = trim(rest.substr(0, where_pos));
            where_clause = trim(rest.substr(where_pos + 7));
        }
        auto it = db->tables.find(tname);
        if (it == db->tables.end()) {
            db->last_error = "No such table: " + tname;
            return SQLITE_ERROR;
        }
        const auto& tbl = it->second;
        std::vector<size_t> col_indices;
        if (sel == "*") {
            out_cols = tbl.columns;
            for (size_t i = 0; i < tbl.columns.size(); ++i) col_indices.push_back(i);
        } else {
            for (const auto& c : split_csv(sel)) {
                auto cit = std::find(tbl.columns.begin(), tbl.columns.end(), c);
                if (cit != tbl.columns.end()) {
                    out_cols.push_back(c);
                    col_indices.push_back(static_cast<size_t>(std::distance(tbl.columns.begin(), cit)));
                }
            }
        }
        std::string wcol;
        Cell wval;
        bool has_where = false;
        if (!where_clause.empty()) {
            auto eq = where_clause.find('=');
            if (eq != std::string::npos) {
                wcol = trim(where_clause.substr(0, eq));
                wval = parse_literal(where_clause.substr(eq + 1), bindings, bind_cursor);
                has_where = true;
            }
        }
        size_t widx = 0;
        if (has_where) {
            auto cit = std::find(tbl.columns.begin(), tbl.columns.end(), wcol);
            if (cit == tbl.columns.end()) return SQLITE_OK;
            widx = static_cast<size_t>(std::distance(tbl.columns.begin(), cit));
        }
        for (const auto& row : tbl.rows) {
            if (has_where && row[widx].as_string() != wval.as_string()) continue;
            std::vector<Cell> proj;
            proj.reserve(col_indices.size());
            for (size_t idx : col_indices) proj.push_back(row[idx]);
            out_rows.push_back(std::move(proj));
        }
        return SQLITE_OK;
    }
    if (up.rfind("DELETE FROM", 0) == 0) {
        std::string rest = trim(sql.substr(11));
        std::string rest_up = to_upper(rest);
        std::string tname = rest;
        std::string where_clause;
        auto where_pos = rest_up.find(" WHERE ");
        if (where_pos != std::string::npos) {
            tname = trim(rest.substr(0, where_pos));
            where_clause = trim(rest.substr(where_pos + 7));
        }
        auto it = db->tables.find(tname);
        if (it == db->tables.end()) return SQLITE_ERROR;
        if (where_clause.empty()) {
            it->second.rows.clear();
        } else {
            auto eq = where_clause.find('=');
            if (eq != std::string::npos) {
                std::string wcol = trim(where_clause.substr(0, eq));
                Cell wval = parse_literal(where_clause.substr(eq + 1), bindings, bind_cursor);
                auto cit = std::find(it->second.columns.begin(), it->second.columns.end(), wcol);
                if (cit != it->second.columns.end()) {
                    size_t widx = static_cast<size_t>(std::distance(it->second.columns.begin(), cit));
                    auto& rows = it->second.rows;
                    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto& r) {
                        return r[widx].as_string() == wval.as_string();
                    }), rows.end());
                }
            }
        }
        if (!db->in_tx) db->save_if_file();
        return SQLITE_OK;
    }

    db->last_error = "Unsupported SQL statement: " + sql;
    return SQLITE_ERROR;
}

extern "C" {

int sqlite3_open(const char* filename, sqlite3** ppDb) {
    if (!ppDb) return SQLITE_ERROR;
    auto* db = new sqlite3();
    db->path = filename ? filename : ":memory:";
    db->load_if_file();
    *ppDb = db;
    return SQLITE_OK;
}

int sqlite3_close(sqlite3* db) {
    // Autocommit mutations and COMMIT already persist their changes.
    // A close must never flush a pending transaction or a stale reader.
    delete db;
    return SQLITE_OK;
}

const char* sqlite3_errmsg(sqlite3* db) {
    return db ? db->last_error.c_str() : "null db";
}

int sqlite3_exec(sqlite3* db, const char* sql, sqlite3_callback callback, void* arg, char** errmsg) {
    if (!db || !sql) return SQLITE_ERROR;
    std::string all(sql);
    std::stringstream ss(all);
    std::string part;
    while (std::getline(ss, part, ';')) {
        if (trim(part).empty()) continue;
        std::vector<std::string> cols;
        std::vector<std::vector<Cell>> rows;
        int rc = execute_single(db, part, {}, cols, rows);
        if (rc != SQLITE_OK) {
            if (errmsg) {
                *errmsg = static_cast<char*>(std::malloc(db->last_error.size() + 1));
                std::memcpy(*errmsg, db->last_error.c_str(), db->last_error.size() + 1);
            }
            return rc;
        }
        if (callback && !rows.empty()) {
            std::vector<char*> cnames(cols.size());
            for (size_t i = 0; i < cols.size(); ++i) cnames[i] = const_cast<char*>(cols[i].c_str());
            for (const auto& r : rows) {
                std::vector<std::string> strs(r.size());
                std::vector<char*> cvals(r.size());
                for (size_t i = 0; i < r.size(); ++i) {
                    strs[i] = r[i].as_string();
                    cvals[i] = const_cast<char*>(strs[i].c_str());
                }
                if (callback(arg, static_cast<int>(cols.size()), cvals.data(), cnames.data()) != 0) {
                    return SQLITE_OK;
                }
            }
        }
    }
    return SQLITE_OK;
}

void sqlite3_free(void* ptr) {
    std::free(ptr);
}

int sqlite3_prepare_v2(sqlite3* db, const char* zSql, int nByte, sqlite3_stmt** ppStmt, const char** pzTail) {
    if (!db || !zSql || !ppStmt) return SQLITE_ERROR;
    auto* st = new sqlite3_stmt();
    st->db = db;
    st->sql = (nByte < 0) ? std::string(zSql) : std::string(zSql, static_cast<size_t>(nByte));
    if (pzTail) *pzTail = zSql + st->sql.size();
    *ppStmt = st;
    return SQLITE_OK;
}

static void ensure_bind(sqlite3_stmt* stmt, int idx) {
    if (idx > 0 && static_cast<size_t>(idx) > stmt->bindings.size()) {
        stmt->bindings.resize(static_cast<size_t>(idx));
    }
}

int sqlite3_bind_int64(sqlite3_stmt* stmt, int idx, int64_t val) {
    if (!stmt || idx <= 0) return SQLITE_ERROR;
    ensure_bind(stmt, idx);
    Cell c; c.type = SQLITE_INTEGER; c.i64 = val; c.f64 = static_cast<double>(val);
    stmt->bindings[static_cast<size_t>(idx - 1)] = c;
    return SQLITE_OK;
}

int sqlite3_bind_double(sqlite3_stmt* stmt, int idx, double val) {
    if (!stmt || idx <= 0) return SQLITE_ERROR;
    ensure_bind(stmt, idx);
    Cell c; c.type = SQLITE_FLOAT; c.f64 = val; c.i64 = static_cast<int64_t>(val);
    stmt->bindings[static_cast<size_t>(idx - 1)] = c;
    return SQLITE_OK;
}

int sqlite3_bind_text(sqlite3_stmt* stmt, int idx, const char* val, int n, void(*)(void*)) {
    if (!stmt || idx <= 0) return SQLITE_ERROR;
    ensure_bind(stmt, idx);
    Cell c; c.type = SQLITE_TEXT;
    c.text = !val ? "" : (n < 0 ? std::string(val) : std::string(val, static_cast<size_t>(n)));
    stmt->bindings[static_cast<size_t>(idx - 1)] = std::move(c);
    return SQLITE_OK;
}

int sqlite3_bind_null(sqlite3_stmt* stmt, int idx) {
    if (!stmt || idx <= 0) return SQLITE_ERROR;
    ensure_bind(stmt, idx);
    stmt->bindings[static_cast<size_t>(idx - 1)] = Cell{};
    return SQLITE_OK;
}

int sqlite3_step(sqlite3_stmt* stmt) {
    if (!stmt || !stmt->db) return SQLITE_ERROR;
    if (!stmt->executed) {
        stmt->executed = true;
        int rc = execute_single(stmt->db, stmt->sql, stmt->bindings, stmt->result_cols, stmt->result_rows);
        if (rc != SQLITE_OK) return rc;
        stmt->cursor = 0;
    }
    if (stmt->cursor < stmt->result_rows.size()) {
        stmt->cursor++;
        return SQLITE_ROW;
    }
    return SQLITE_DONE;
}

int sqlite3_finalize(sqlite3_stmt* stmt) {
    delete stmt;
    return SQLITE_OK;
}

int sqlite3_column_count(sqlite3_stmt* stmt) {
    return stmt ? static_cast<int>(stmt->result_cols.size()) : 0;
}

const char* sqlite3_column_name(sqlite3_stmt* stmt, int col) {
    if (!stmt || col < 0 || static_cast<size_t>(col) >= stmt->result_cols.size()) return "";
    return stmt->result_cols[static_cast<size_t>(col)].c_str();
}

int sqlite3_column_type(sqlite3_stmt* stmt, int col) {
    if (!stmt || stmt->cursor == 0 || stmt->cursor > stmt->result_rows.size()) return SQLITE_NULL;
    const auto& row = stmt->result_rows[stmt->cursor - 1];
    if (col < 0 || static_cast<size_t>(col) >= row.size()) return SQLITE_NULL;
    return row[static_cast<size_t>(col)].type;
}

int64_t sqlite3_column_int64(sqlite3_stmt* stmt, int col) {
    if (!stmt || stmt->cursor == 0 || stmt->cursor > stmt->result_rows.size()) return 0;
    const auto& row = stmt->result_rows[stmt->cursor - 1];
    if (col < 0 || static_cast<size_t>(col) >= row.size()) return 0;
    return row[static_cast<size_t>(col)].i64;
}

double sqlite3_column_double(sqlite3_stmt* stmt, int col) {
    if (!stmt || stmt->cursor == 0 || stmt->cursor > stmt->result_rows.size()) return 0.0;
    const auto& row = stmt->result_rows[stmt->cursor - 1];
    if (col < 0 || static_cast<size_t>(col) >= row.size()) return 0.0;
    return row[static_cast<size_t>(col)].f64;
}

const unsigned char* sqlite3_column_text(sqlite3_stmt* stmt, int col) {
    if (!stmt || stmt->cursor == 0 || stmt->cursor > stmt->result_rows.size()) return reinterpret_cast<const unsigned char*>("");
    const auto& row = stmt->result_rows[stmt->cursor - 1];
    if (col < 0 || static_cast<size_t>(col) >= row.size()) return reinterpret_cast<const unsigned char*>("");
    stmt->text_cache.resize(row.size());
    stmt->text_cache[static_cast<size_t>(col)] = row[static_cast<size_t>(col)].as_string();
    return reinterpret_cast<const unsigned char*>(stmt->text_cache[static_cast<size_t>(col)].c_str());
}

} // extern "C"
