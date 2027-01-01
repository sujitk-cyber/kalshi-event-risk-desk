#include "storage/sqlite_store.h"

#include <spdlog/spdlog.h>

#include <stdexcept>

namespace storage {

namespace {
// sqlite3_column_text returns NULL for SQL NULL (e.g. columns added by a
// migration on pre-existing rows); constructing std::string from it is UB.
std::string ColumnText(sqlite3_stmt *stmt, int col) {
  const unsigned char *text = sqlite3_column_text(stmt, col);
  return text ? reinterpret_cast<const char *>(text) : "";
}
}  // namespace

SQLiteStore::SQLiteStore(const std::string &path) : path_(path) {
  if (sqlite3_open(path_.c_str(), &db_) != SQLITE_OK) {
    throw std::runtime_error("Failed to open sqlite db");
  }
  sqlite3_busy_timeout(db_, 5000);
}

SQLiteStore::~SQLiteStore() {
  if (db_) {
    sqlite3_close(db_);
  }
}

void SQLiteStore::Init() {
  Exec("CREATE TABLE IF NOT EXISTS markets ("
       "ticker TEXT PRIMARY KEY,"
       "event_ticker TEXT,"
       "status TEXT,"
       "category TEXT,"
       "yes_bid REAL,"
       "yes_ask REAL,"
       "last_price REAL,"
       "volume REAL,"
       "updated_at TEXT,"
       "raw_json TEXT,"
       "no_bid REAL,"
       "no_ask REAL,"
       "volume_24h REAL,"
       "open_interest REAL,"
       "series_ticker TEXT,"
       "title TEXT,"
       "yes_sub_title TEXT,"
       "event_title TEXT,"
       "event_sub_title TEXT"
       ");");

  // Columns added after the initial schema: no-ops for new databases, ALTER
  // databases created by older versions in place.
  EnsureColumn("markets", "no_bid", "REAL");
  EnsureColumn("markets", "no_ask", "REAL");
  EnsureColumn("markets", "volume_24h", "REAL");
  EnsureColumn("markets", "open_interest", "REAL");
  EnsureColumn("markets", "series_ticker", "TEXT");
  EnsureColumn("markets", "title", "TEXT");
  EnsureColumn("markets", "yes_sub_title", "TEXT");
  EnsureColumn("markets", "event_title", "TEXT");
  EnsureColumn("markets", "event_sub_title", "TEXT");

  Exec("CREATE TABLE IF NOT EXISTS features ("
       "id INTEGER PRIMARY KEY AUTOINCREMENT,"
       "ticker TEXT,"
       "ts TEXT,"
       "mid REAL,"
       "spread REAL,"
       "prob REAL,"
       "volume REAL,"
       "raw_json TEXT"
       ");");

  Exec("CREATE TABLE IF NOT EXISTS alerts ("
       "id INTEGER PRIMARY KEY AUTOINCREMENT,"
       "ticker TEXT,"
       "ts TEXT,"
       "type TEXT,"
       "score REAL,"
       "details TEXT"
       ");");
}

void SQLiteStore::UpsertMarket(const analytics::MarketSnapshot &snapshot, const std::string &raw_json) {
  std::lock_guard<std::mutex> lock(mutex_);
  // Event-derived fields (category, series, event titles) keep their stored
  // value when a refresh could not fetch event metadata.
  const char *sql =
      "INSERT INTO markets (ticker, event_ticker, status, category, yes_bid, yes_ask, last_price, volume, updated_at,"
      " raw_json, no_bid, no_ask, volume_24h, open_interest,"
      " series_ticker, title, yes_sub_title, event_title, event_sub_title)"
      " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"
      " ON CONFLICT(ticker) DO UPDATE SET"
      " event_ticker=excluded.event_ticker,"
      " status=excluded.status,"
      " category=COALESCE(NULLIF(excluded.category, ''), markets.category),"
      " series_ticker=COALESCE(NULLIF(excluded.series_ticker, ''), markets.series_ticker),"
      " event_title=COALESCE(NULLIF(excluded.event_title, ''), markets.event_title),"
      " event_sub_title=COALESCE(NULLIF(excluded.event_sub_title, ''), markets.event_sub_title),"
      " title=excluded.title,"
      " yes_sub_title=excluded.yes_sub_title,"
      " yes_bid=excluded.yes_bid,"
      " yes_ask=excluded.yes_ask,"
      " last_price=excluded.last_price,"
      " volume=excluded.volume,"
      " updated_at=excluded.updated_at,"
      " raw_json=excluded.raw_json,"
      " no_bid=excluded.no_bid,"
      " no_ask=excluded.no_ask,"
      " volume_24h=excluded.volume_24h,"
      " open_interest=excluded.open_interest";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare upsert market");
    return;
  }

  sqlite3_bind_text(stmt, 1, snapshot.ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, snapshot.event_ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, snapshot.status.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 4, snapshot.category.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 5, snapshot.yes_bid);
  sqlite3_bind_double(stmt, 6, snapshot.yes_ask);
  sqlite3_bind_double(stmt, 7, snapshot.last_price);
  sqlite3_bind_double(stmt, 8, snapshot.volume);
  sqlite3_bind_text(stmt, 9, snapshot.updated_at.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 10, raw_json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 11, snapshot.no_bid);
  sqlite3_bind_double(stmt, 12, snapshot.no_ask);
  sqlite3_bind_double(stmt, 13, snapshot.volume_24h);
  sqlite3_bind_double(stmt, 14, snapshot.open_interest);
  sqlite3_bind_text(stmt, 15, snapshot.series_ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 16, snapshot.title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 17, snapshot.yes_sub_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 18, snapshot.event_title.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 19, snapshot.event_sub_title.c_str(), -1, SQLITE_TRANSIENT);

  if (sqlite3_step(stmt) != SQLITE_DONE) {
    spdlog::error("Failed to upsert market: {}", sqlite3_errmsg(db_));
  }

  sqlite3_finalize(stmt);
}

// features.raw_json is left NULL: the payload is already on the markets row,
// and copying it into every time-series row multiplied the database size.
void SQLiteStore::InsertFeature(const analytics::FeatureRow &feature) {
  std::lock_guard<std::mutex> lock(mutex_);
  const char *sql =
      "INSERT INTO features (ticker, ts, mid, spread, prob, volume)"
      " VALUES (?, ?, ?, ?, ?, ?)";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare insert feature");
    return;
  }

  sqlite3_bind_text(stmt, 1, feature.ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, feature.ts.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 3, feature.mid);
  sqlite3_bind_double(stmt, 4, feature.spread);
  sqlite3_bind_double(stmt, 5, feature.prob);
  sqlite3_bind_double(stmt, 6, feature.volume);

  if (sqlite3_step(stmt) != SQLITE_DONE) {
    spdlog::error("Failed to insert feature");
  }

  sqlite3_finalize(stmt);
}

void SQLiteStore::InsertAlert(const analytics::Alert &alert) {
  std::lock_guard<std::mutex> lock(mutex_);
  const char *sql =
      "INSERT INTO alerts (ticker, ts, type, score, details)"
      " VALUES (?, ?, ?, ?, ?)";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare insert alert");
    return;
  }

  sqlite3_bind_text(stmt, 1, alert.ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, alert.ts.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, alert.type.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(stmt, 4, alert.score);
  sqlite3_bind_text(stmt, 5, alert.details.c_str(), -1, SQLITE_TRANSIENT);

  if (sqlite3_step(stmt) != SQLITE_DONE) {
    spdlog::error("Failed to insert alert");
  }

  sqlite3_finalize(stmt);
}

std::vector<analytics::Alert> SQLiteStore::RecentAlerts(int limit) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<analytics::Alert> results;
  const char *sql = "SELECT ticker, ts, type, score, details FROM alerts ORDER BY id DESC LIMIT ?";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare recent alerts");
    return results;
  }

  sqlite3_bind_int(stmt, 1, limit);

  while (sqlite3_step(stmt) == SQLITE_ROW) {
    analytics::Alert alert;
    alert.ticker = ColumnText(stmt, 0);
    alert.ts = ColumnText(stmt, 1);
    alert.type = ColumnText(stmt, 2);
    alert.score = sqlite3_column_double(stmt, 3);
    alert.details = ColumnText(stmt, 4);
    results.push_back(alert);
  }

  sqlite3_finalize(stmt);
  return results;
}

std::vector<analytics::FeatureRow> SQLiteStore::LatestFeatures(const std::string &ticker, int limit) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<analytics::FeatureRow> results;
  const char *sql =
      "SELECT ticker, ts, mid, spread, prob, volume FROM features WHERE ticker = ? ORDER BY id DESC LIMIT ?";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare latest features");
    return results;
  }

  sqlite3_bind_text(stmt, 1, ticker.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 2, limit);

  while (sqlite3_step(stmt) == SQLITE_ROW) {
    analytics::FeatureRow feature;
    feature.ticker = ColumnText(stmt, 0);
    feature.ts = ColumnText(stmt, 1);
    feature.mid = sqlite3_column_double(stmt, 2);
    feature.spread = sqlite3_column_double(stmt, 3);
    feature.prob = sqlite3_column_double(stmt, 4);
    feature.volume = sqlite3_column_double(stmt, 5);
    results.push_back(feature);
  }

  sqlite3_finalize(stmt);
  return results;
}

std::vector<analytics::MarketSnapshot> SQLiteStore::ListMarkets(int limit, const std::string &search) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<analytics::MarketSnapshot> results;
  std::string sql =
      "SELECT ticker, event_ticker, status, category, yes_bid, yes_ask, last_price, volume, updated_at,"
      " no_bid, no_ask, volume_24h, open_interest,"
      " series_ticker, title, yes_sub_title, event_title, event_sub_title "
      "FROM markets";
  const bool has_search = !search.empty();
  if (has_search) {
    sql += " WHERE ticker LIKE :q OR event_ticker LIKE :q OR series_ticker LIKE :q OR category LIKE :q"
           " OR title LIKE :q OR yes_sub_title LIKE :q OR event_title LIKE :q OR event_sub_title LIKE :q";
  }
  sql += " ORDER BY updated_at DESC LIMIT :limit";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare list markets: {}", sqlite3_errmsg(db_));
    return results;
  }

  if (has_search) {
    const std::string wildcard = "%" + search + "%";
    sqlite3_bind_text(stmt, sqlite3_bind_parameter_index(stmt, ":q"), wildcard.c_str(), -1, SQLITE_TRANSIENT);
  }
  sqlite3_bind_int(stmt, sqlite3_bind_parameter_index(stmt, ":limit"), limit);

  while (sqlite3_step(stmt) == SQLITE_ROW) {
    analytics::MarketSnapshot snapshot;
    snapshot.ticker = ColumnText(stmt, 0);
    snapshot.event_ticker = ColumnText(stmt, 1);
    snapshot.status = ColumnText(stmt, 2);
    snapshot.category = ColumnText(stmt, 3);
    snapshot.yes_bid = sqlite3_column_double(stmt, 4);
    snapshot.yes_ask = sqlite3_column_double(stmt, 5);
    snapshot.last_price = sqlite3_column_double(stmt, 6);
    snapshot.volume = sqlite3_column_double(stmt, 7);
    snapshot.updated_at = ColumnText(stmt, 8);
    snapshot.no_bid = sqlite3_column_double(stmt, 9);
    snapshot.no_ask = sqlite3_column_double(stmt, 10);
    snapshot.volume_24h = sqlite3_column_double(stmt, 11);
    snapshot.open_interest = sqlite3_column_double(stmt, 12);
    snapshot.series_ticker = ColumnText(stmt, 13);
    snapshot.title = ColumnText(stmt, 14);
    snapshot.yes_sub_title = ColumnText(stmt, 15);
    snapshot.event_title = ColumnText(stmt, 16);
    snapshot.event_sub_title = ColumnText(stmt, 17);
    results.push_back(snapshot);
  }

  sqlite3_finalize(stmt);
  return results;
}

std::vector<analytics::EventSummary> SQLiteStore::ListEvents(int limit, const std::string &search) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<analytics::EventSummary> results;
  // Event-level fields are aggregated with MAX() (NULL/'' sort first) so an
  // event still reports its title/category if only some of its markets carry
  // it; searching via HAVING keeps market_count over all of the event's markets.
  std::string sql =
      "SELECT event_ticker, MAX(series_ticker), MAX(event_title), MAX(event_sub_title), MAX(category),"
      " COUNT(*), COALESCE(SUM(volume), 0), MAX(updated_at) "
      "FROM markets "
      "WHERE event_ticker IS NOT NULL AND event_ticker != '' "
      "GROUP BY event_ticker";
  const bool has_search = !search.empty();
  if (has_search) {
    sql += " HAVING event_ticker LIKE :q OR MAX(series_ticker) LIKE :q OR MAX(category) LIKE :q"
           " OR MAX(event_title) LIKE :q OR MAX(event_sub_title) LIKE :q";
  }
  sql += " ORDER BY MAX(updated_at) DESC LIMIT :limit";

  sqlite3_stmt *stmt = nullptr;
  if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
    spdlog::error("Failed to prepare list events: {}", sqlite3_errmsg(db_));
    return results;
  }

  if (has_search) {
    const std::string wildcard = "%" + search + "%";
    sqlite3_bind_text(stmt, sqlite3_bind_parameter_index(stmt, ":q"), wildcard.c_str(), -1, SQLITE_TRANSIENT);
  }
  sqlite3_bind_int(stmt, sqlite3_bind_parameter_index(stmt, ":limit"), limit);

  while (sqlite3_step(stmt) == SQLITE_ROW) {
    analytics::EventSummary summary;
    summary.event_ticker = ColumnText(stmt, 0);
    summary.series_ticker = ColumnText(stmt, 1);
    summary.title = ColumnText(stmt, 2);
    summary.sub_title = ColumnText(stmt, 3);
    summary.category = ColumnText(stmt, 4);
    summary.market_count = sqlite3_column_int(stmt, 5);
    summary.total_volume = sqlite3_column_double(stmt, 6);
    summary.updated_at = ColumnText(stmt, 7);
    results.push_back(summary);
  }

  sqlite3_finalize(stmt);
  return results;
}

void SQLiteStore::EnsureColumn(const std::string &table, const std::string &column, const std::string &type) {
  bool exists = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::string pragma = "PRAGMA table_info(" + table + ")";
    sqlite3_stmt *stmt = nullptr;
    if (sqlite3_prepare_v2(db_, pragma.c_str(), -1, &stmt, nullptr) == SQLITE_OK) {
      while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (ColumnText(stmt, 1) == column) {
          exists = true;
          break;
        }
      }
    }
    sqlite3_finalize(stmt);
  }
  if (!exists) {
    spdlog::info("Migrating sqlite schema: adding {}.{}", table, column);
    Exec("ALTER TABLE " + table + " ADD COLUMN " + column + " " + type);
  }
}

void SQLiteStore::Exec(const std::string &sql) const {
  std::lock_guard<std::mutex> lock(mutex_);
  char *err = nullptr;
  if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
    spdlog::error("SQLite error: {}", err ? err : "unknown");
    sqlite3_free(err);
  }
}

}  // namespace storage
