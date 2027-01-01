#pragma once

#include "analytics/models.h"

#include <sqlite3.h>

#include <mutex>
#include <string>
#include <vector>

namespace storage {

class SQLiteStore {
 public:
  explicit SQLiteStore(const std::string &path);
  ~SQLiteStore();

  void Init();

  // raw_json is the latest Kalshi payload for the market (kept on markets only).
  void UpsertMarket(const analytics::MarketSnapshot &snapshot, const std::string &raw_json);
  void InsertFeature(const analytics::FeatureRow &feature);
  void InsertAlert(const analytics::Alert &alert);

  std::vector<analytics::Alert> RecentAlerts(int limit = 50) const;
  std::vector<analytics::FeatureRow> LatestFeatures(const std::string &ticker, int limit = 50) const;
  std::vector<analytics::MarketSnapshot> ListMarkets(int limit = 200, const std::string &search = "") const;
  std::vector<analytics::EventSummary> ListEvents(int limit = 200, const std::string &search = "") const;

 private:
  sqlite3 *db_ = nullptr;
  std::string path_;
  mutable std::mutex mutex_;

  void Exec(const std::string &sql) const;
  void EnsureColumn(const std::string &table, const std::string &column, const std::string &type);
};

}  // namespace storage
