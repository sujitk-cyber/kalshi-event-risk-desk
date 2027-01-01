#pragma once

#include "analytics/alert_engine.h"
#include "analytics/feature_engine.h"
#include "kalshi/kalshi_client.h"
#include "storage/sqlite_store.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace server {

// Upper bound on markets fetched per series in one refresh (paginated in
// pages of up to 1000, Kalshi's max page size).
constexpr int kMaxRefreshLimit = 5000;

struct RefreshOptions {
  int limit = 100;                    // max markets per series (in total when series is empty)
  std::vector<std::string> series;    // Kalshi series tickers; empty = no series filter
  std::string status = "open";        // Kalshi market status filter; empty = any status
};

// Validates and normalizes refresh inputs shared by POST /markets/refresh and
// the startup refresh env vars. leagues/series entries may be comma-separated.
// status is lower-cased; "all" (or empty) disables the status filter.
bool BuildRefreshOptions(int limit,
                         const std::vector<std::string> &leagues,
                         const std::vector<std::string> &series,
                         const std::string &status,
                         RefreshOptions &out,
                         std::string &error);

struct RefreshResult {
  bool ok = false;
  int http_status = 200;      // status to return to API callers
  long upstream_status = 0;   // Kalshi HTTP status on failure (0 = no response)
  std::string error;
  int markets = 0;            // markets stored
  int alerts = 0;             // alerts raised
  std::vector<std::pair<std::string, int>> per_series;  // markets fetched per series
  std::vector<std::string> warnings;  // non-fatal issues (e.g. event metadata unavailable)
};

// Event-level metadata attached to markets (titles and category live on the
// event, not the market, in Kalshi's current API).
struct EventMeta {
  std::string series_ticker;
  std::string title;
  std::string sub_title;
  std::string category;
};

class HttpServer {
 public:
  HttpServer(std::shared_ptr<kalshi::KalshiClient> client,
             std::shared_ptr<storage::SQLiteStore> store,
             std::shared_ptr<analytics::FeatureEngine> features,
             std::shared_ptr<analytics::AlertEngine> alerts);

  void Run(int port);

  // Fetches every requested series (cursor-paginated, multivariate markets
  // excluded) and only then stores them, so a failed refresh stores nothing.
  RefreshResult RefreshMarkets(const RefreshOptions &options);

 private:
  void RegisterRoutes();
  bool FetchSeries(const std::string &series,
                   const RefreshOptions &options,
                   std::vector<nlohmann::json> &out,
                   RefreshResult &result);
  void FetchEventMeta(const std::string &series,
                      const std::string &market_status,
                      const std::vector<nlohmann::json> &markets,
                      std::unordered_map<std::string, EventMeta> &out,
                      RefreshResult &result);

  std::shared_ptr<kalshi::KalshiClient> client_;
  std::shared_ptr<storage::SQLiteStore> store_;
  std::shared_ptr<analytics::FeatureEngine> features_;
  std::shared_ptr<analytics::AlertEngine> alerts_;
  // Serializes refreshes: AlertEngine keeps unsynchronized per-ticker state,
  // and overlapping refreshes would interleave their snapshots anyway.
  std::mutex refresh_mutex_;
  httplib::Server server_;
};

}  // namespace server
