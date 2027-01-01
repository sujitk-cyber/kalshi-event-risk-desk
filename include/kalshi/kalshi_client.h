#pragma once

#include "utils/http_client.h"

#include <map>
#include <memory>
#include <string>

#include <nlohmann/json.hpp>

namespace kalshi {

struct KalshiClientConfig {
  std::string base_url;
  std::string api_key;
  std::string private_key_path;
  bool use_demo = false;
};

// Outcome of a Kalshi API call. ok is true only for a 2xx response with a
// JSON body; otherwise error describes what went wrong (transport failure,
// Kalshi's own error message, or an unparseable body).
struct ApiResult {
  bool ok = false;
  long http_status = 0;  // 0 = no HTTP response (network/transport failure)
  std::string error;
  nlohmann::json body = nlohmann::json::object();
};

// Query for GET /markets. Empty strings are omitted from the request.
struct MarketQuery {
  int limit = 100;            // page size; Kalshi allows 1-1000
  std::string cursor;         // pagination cursor from the previous page
  std::string series_ticker;  // one series (Kalshi ignores comma-separated lists)
  std::string status;         // unopened | open | paused | closed | settled
  std::string mve_filter;     // "exclude" drops multivariate (combo) markets
};

// Query for GET /events. Empty strings are omitted from the request.
struct EventQuery {
  int limit = 200;            // page size; Kalshi allows 1-200
  std::string cursor;
  std::string series_ticker;
  std::string status;         // open | closed | settled
};

class KalshiClient {
 public:
  KalshiClient(KalshiClientConfig config, std::shared_ptr<utils::HttpClient> http);

  ApiResult GetMarkets(const MarketQuery &query);
  ApiResult GetMarket(const std::string &ticker);
  ApiResult GetEvents(const EventQuery &query);

  // Requires auth
  ApiResult GetPortfolio();

 private:
  std::string BuildUrl(const std::string &path) const;
  ApiResult Fetch(const std::string &path, const std::map<std::string, std::string> &headers = {});
  std::map<std::string, std::string> BuildAuthHeaders(const std::string &method,
                                                      const std::string &path,
                                                      const std::string &body) const;

  KalshiClientConfig config_;
  std::shared_ptr<utils::HttpClient> http_;
};

}  // namespace kalshi
