#pragma once
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

#define SQLITE_OK         0
#define SQLITE_ERROR      1
#define SQLITE_BUSY       5
#define SQLITE_CONSTRAINT 19
#define SQLITE_ROW        100
#define SQLITE_DONE       101

#define SQLITE_INTEGER    1
#define SQLITE_FLOAT      2
#define SQLITE_TEXT       3
#define SQLITE_BLOB       4
#define SQLITE_NULL       5

#define SQLITE_TRANSIENT  ((void(*)(void*))-1)

struct sqlite3;
struct sqlite3_stmt;

typedef int (*sqlite3_callback)(void*, int, char**, char**);

int sqlite3_open(const char* filename, sqlite3** ppDb);
int sqlite3_close(sqlite3* db);
const char* sqlite3_errmsg(sqlite3* db);
int sqlite3_exec(sqlite3* db, const char* sql, sqlite3_callback callback, void* arg, char** errmsg);
void sqlite3_free(void* ptr);

int sqlite3_prepare_v2(sqlite3* db, const char* zSql, int nByte, sqlite3_stmt** ppStmt, const char** pzTail);
int sqlite3_bind_int64(sqlite3_stmt* stmt, int idx, int64_t val);
int sqlite3_bind_double(sqlite3_stmt* stmt, int idx, double val);
int sqlite3_bind_text(sqlite3_stmt* stmt, int idx, const char* val, int n, void(*destructor)(void*));
int sqlite3_bind_null(sqlite3_stmt* stmt, int idx);
int sqlite3_step(sqlite3_stmt* stmt);
int sqlite3_finalize(sqlite3_stmt* stmt);

int sqlite3_column_count(sqlite3_stmt* stmt);
const char* sqlite3_column_name(sqlite3_stmt* stmt, int col);
int sqlite3_column_type(sqlite3_stmt* stmt, int col);
int64_t sqlite3_column_int64(sqlite3_stmt* stmt, int col);
double sqlite3_column_double(sqlite3_stmt* stmt, int col);
const unsigned char* sqlite3_column_text(sqlite3_stmt* stmt, int col);

#ifdef __cplusplus
}
#endif
