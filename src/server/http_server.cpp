#include "server/http_server.h"

#include "kalshi/leagues.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace server {

namespace {

constexpr int kMaxKalshiPageLimit = 1000;  // Kalshi rejects /markets?limit > 1000
constexpr int kEventsPageLimit = 200;      // Kalshi rejects /events?limit > 200
constexpr int kMaxEventPages = 25;         // >= kMaxRefreshLimit events per series
constexpr int kMaxListLimit = 10000;       // cap for local list endpoints
const char *const kExcludeMultivariate = "exclude";

std::string JsonString(const nlohmann::json &obj, const char *key) {
  const auto it = obj.find(key);
  return (it != obj.end() && it->is_string()) ? it->get<std::string>() : "";
}

void SendJson(httplib::Response &res, int status, const nlohmann::json &body) {
  res.status = status;
  res.set_content(body.dump(2), "application/json");
}

void SendError(httplib::Response &res, int status, const std::string &message) {
  SendJson(res, status, {{"status", "error"}, {"error", message}});
}

// Reads an optional integer query parameter in [min_value, max_value].
// Returns false with a message on non-numeric or out-of-range input.
bool ParseIntParam(const httplib::Request &req, const char *name, int default_value, int min_value,
                   int max_value, int &out, std::string &error) {
  out = default_value;
  if (!req.has_param(name)) {
    return true;
  }
  const std::string raw = req.get_param_value(name);
  errno = 0;
  char *end = nullptr;
  const long value = std::strtol(raw.c_str(), &end, 10);
  if (raw.empty() || end != raw.c_str() + raw.size() || errno == ERANGE || value < min_value ||
      value > max_value) {
    error = std::string("invalid ") + name + " '" + raw + "': expected an integer between " +
            std::to_string(min_value) + " and " + std::to_string(max_value);
    return false;
  }
  out = static_cast<int>(value);
  return true;
}

// Kalshi 400 means the parameters we forwarded were rejected, which is the
// caller's to fix; anything else (network, auth, rate limit, 5xx) is a gateway
// failure on our side.
int StatusForUpstreamFailure(long upstream_status) {
  return upstream_status == 400 ? 400 : 502;
}

// Collects every value of a query param (?league=nfl&league=nba); each value
// may also be a comma-separated list, which ResolveSeries splits.
std::vector<std::string> ParamValues(const httplib::Request &req, const char *name) {
  std::vector<std::string> values;
  const size_t count = req.get_param_value_count(name);
  for (size_t i = 0; i < count; ++i) {
    values.push_back(req.get_param_value(name, i));
  }
  return values;
}

}  // namespace

bool BuildRefreshOptions(int limit,
                         const std::vector<std::string> &leagues,
                         const std::vector<std::string> &series,
                         const std::string &status,
                         RefreshOptions &out,
                         std::string &error) {
  if (limit < 1 || limit > kMaxRefreshLimit) {
    error = "invalid limit " + std::to_string(limit) + ": expected an integer between 1 and " +
            std::to_string(kMaxRefreshLimit);
    return false;
  }
  out.limit = limit;

  if (!kalshi::ResolveSeries(leagues, series, out.series, error)) {
    return false;
  }

  // Kalshi validates the status value itself; an invalid one surfaces as a 400.
  std::string normalized;
  for (const unsigned char c : status) {
    if (!std::isspace(c)) {
      normalized.push_back(static_cast<char>(std::tolower(c)));
    }
  }
  out.status = normalized == "all" ? "" : normalized;
  return true;
}

HttpServer::HttpServer(std::shared_ptr<kalshi::KalshiClient> client,
                       std::shared_ptr<storage::SQLiteStore> store,
                       std::shared_ptr<analytics::FeatureEngine> features,
                       std::shared_ptr<analytics::AlertEngine> alerts)
    : client_(std::move(client)),
      store_(std::move(store)),
      features_(std::move(features)),
      alerts_(std::move(alerts)) {
  RegisterRoutes();
}

void HttpServer::Run(int port) {
  spdlog::info("Starting HTTP server on port {}", port);
  if (!server_.listen("0.0.0.0", port)) {
    spdlog::error("HTTP server failed to bind to port {}", port);
  }
}

void HttpServer::RegisterRoutes() {
  auto serve_file = [](const std::string &path, const std::string &content_type, httplib::Response &res) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
      res.status = 404;
      res.set_content("file not found", "text/plain");
      return;
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    res.set_content(buffer.str(), content_type);
  };

  server_.Get("/", [serve_file](const httplib::Request &, httplib::Response &res) {
    serve_file("ui/index.html", "text/html", res);
  });

  server_.Get("/styles.css", [serve_file](const httplib::Request &, httplib::Response &res) {
    serve_file("ui/styles.css", "text/css", res);
  });

  server_.Get("/app.js", [serve_file](const httplib::Request &, httplib::Response &res) {
    serve_file("ui/app.js", "application/javascript", res);
  });

  server_.Get("/health", [](const httplib::Request &, httplib::Response &res) {
    res.set_content("ok", "text/plain");
  });

  server_.Get("/markets", [this](const httplib::Request &req, httplib::Response &res) {
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 200, 1, kMaxListLimit, limit, error)) {
      return SendError(res, 400, error);
    }
    std::string search;
    if (req.has_param("search")) {
      search = req.get_param_value("search");
    }

    const auto markets = store_->ListMarkets(limit, search);
    nlohmann::json out = nlohmann::json::array();
    for (const auto &market : markets) {
      out.push_back({
          {"ticker", market.ticker},
          {"event_ticker", market.event_ticker},
          {"series_ticker", market.series_ticker},
          {"title", market.title},
          {"yes_sub_title", market.yes_sub_title},
          {"event_title", market.event_title},
          {"event_sub_title", market.event_sub_title},
          {"status", market.status},
          {"category", market.category},
          {"yes_bid", market.yes_bid},
          {"yes_ask", market.yes_ask},
          {"no_bid", market.no_bid},
          {"no_ask", market.no_ask},
          {"last_price", market.last_price},
          {"volume", market.volume},
          {"volume_24h", market.volume_24h},
          {"open_interest", market.open_interest},
          {"updated_at", market.updated_at},
      });
    }
    res.set_content(out.dump(2), "application/json");
  });

  server_.Get("/events", [this](const httplib::Request &req, httplib::Response &res) {
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 200, 1, kMaxListLimit, limit, error)) {
      return SendError(res, 400, error);
    }
    std::string search;
    if (req.has_param("search")) {
      search = req.get_param_value("search");
    }

    const auto events = store_->ListEvents(limit, search);
    nlohmann::json out = nlohmann::json::array();
    for (const auto &event : events) {
      out.push_back({
          {"event_ticker", event.event_ticker},
          {"series_ticker", event.series_ticker},
          {"title", event.title},
          {"sub_title", event.sub_title},
          {"category", event.category},
          {"market_count", event.market_count},
          {"total_volume", event.total_volume},
          {"updated_at", event.updated_at},
      });
    }
    res.set_content(out.dump(2), "application/json");
  });

  server_.Get("/leagues", [](const httplib::Request &, httplib::Response &res) {
    nlohmann::json out = nlohmann::json::array();
    for (const auto &league : kalshi::Leagues()) {
      out.push_back({{"league", league.name}, {"series_ticker", league.series_ticker}, {"title", league.title}});
    }
    SendJson(res, 200, out);
  });

  // POST /markets/refresh?limit=100&league=nfl,nba&series_ticker=KXNHLGAME&status=open
  server_.Post("/markets/refresh", [this](const httplib::Request &req, httplib::Response &res) {
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 100, 1, kMaxRefreshLimit, limit, error)) {
      return SendError(res, 400, error);
    }
    const std::string status = req.has_param("status") ? req.get_param_value("status") : "open";

    RefreshOptions options;
    if (!BuildRefreshOptions(limit, ParamValues(req, "league"), ParamValues(req, "series_ticker"), status,
                             options, error)) {
      return SendError(res, 400, error);
    }

    const RefreshResult result = RefreshMarkets(options);
    if (!result.ok) {
      return SendJson(res, result.http_status,
                      {{"status", "error"}, {"error", result.error}, {"upstream_status", result.upstream_status}});
    }

    nlohmann::json per_series = nlohmann::json::array();
    for (const auto &[series, count] : result.per_series) {
      per_series.push_back({{"series_ticker", series}, {"markets", count}});
    }
    SendJson(res, 200,
             {{"status", "ok"},
              {"limit", options.limit},
              {"market_status", options.status.empty() ? "all" : options.status},
              {"series", per_series},
              {"markets", result.markets},
              {"alerts", result.alerts},
              {"warnings", result.warnings}});
  });

  server_.Get("/alerts", [this](const httplib::Request &req, httplib::Response &res) {
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 50, 1, kMaxListLimit, limit, error)) {
      return SendError(res, 400, error);
    }

    const auto alerts = store_->RecentAlerts(limit);
    nlohmann::json out = nlohmann::json::array();
    for (const auto &alert : alerts) {
      out.push_back({
          {"ticker", alert.ticker},
          {"ts", alert.ts},
          {"type", alert.type},
          {"score", alert.score},
          {"details", alert.details},
      });
    }

    res.set_content(out.dump(2), "application/json");
  });

  server_.Get(R"(/features/([A-Za-z0-9_-]+))", [this](const httplib::Request &req, httplib::Response &res) {
    const std::string ticker = req.matches[1];
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 50, 1, kMaxListLimit, limit, error)) {
      return SendError(res, 400, error);
    }

    const auto features = store_->LatestFeatures(ticker, limit);
    nlohmann::json out = nlohmann::json::array();
    for (const auto &feature : features) {
      out.push_back({
          {"ticker", feature.ticker},
          {"ts", feature.ts},
          {"mid", feature.mid},
          {"spread", feature.spread},
          {"prob", feature.prob},
          {"volume", feature.volume},
      });
    }

    res.set_content(out.dump(2), "application/json");
  });
}

bool HttpServer::FetchSeries(const std::string &series,
                             const RefreshOptions &options,
                             std::vector<nlohmann::json> &out,
                             RefreshResult &result) {
  const std::string label = series.empty() ? "all series" : "series " + series;
  kalshi::MarketQuery query;
  query.series_ticker = series;
  query.status = options.status;
  query.mve_filter = kExcludeMultivariate;

  const size_t limit = static_cast<size_t>(options.limit);
  while (out.size() < limit) {
    query.limit = static_cast<int>(std::min(limit - out.size(), static_cast<size_t>(kMaxKalshiPageLimit)));
    const kalshi::ApiResult response = client_->GetMarkets(query);
    if (!response.ok) {
      result.http_status = StatusForUpstreamFailure(response.http_status);
      result.upstream_status = response.http_status;
      result.error = label + ": " + response.error;
      return false;
    }

    const auto markets = response.body.find("markets");
    if (markets == response.body.end() || !markets->is_array()) {
      result.http_status = 502;
      result.upstream_status = response.http_status;
      result.error = label + ": Kalshi /markets response has no 'markets' array";
      spdlog::error("{}", result.error);
      return false;
    }
    for (const auto &market : *markets) {
      if (out.size() >= limit) {
        break;
      }
      out.push_back(market);
    }

    const auto cursor = response.body.find("cursor");
    query.cursor = (cursor != response.body.end() && cursor->is_string()) ? cursor->get<std::string>() : "";
    if (markets->empty() || query.cursor.empty()) {
      break;  // last page
    }
  }
  return true;
}

// Fetches title/sub_title/category for the events referenced by a series'
// markets. Best effort: failures become warnings, and markets are still stored.
void HttpServer::FetchEventMeta(const std::string &series,
                                const std::string &market_status,
                                const std::vector<nlohmann::json> &markets,
                                std::unordered_map<std::string, EventMeta> &out,
                                RefreshResult &result) {
  std::unordered_set<std::string> missing;
  for (const auto &market : markets) {
    const std::string event_ticker = JsonString(market, "event_ticker");
    if (!event_ticker.empty() && out.find(event_ticker) == out.end()) {
      missing.insert(event_ticker);
    }
  }

  kalshi::EventQuery query;
  query.limit = kEventsPageLimit;
  query.series_ticker = series;
  // /events accepts fewer status values than /markets; forward only shared ones.
  if (market_status == "open" || market_status == "closed" || market_status == "settled") {
    query.status = market_status;
  }

  for (int page = 0; page < kMaxEventPages && !missing.empty(); ++page) {
    const kalshi::ApiResult response = client_->GetEvents(query);
    if (!response.ok) {
      result.warnings.push_back("series " + series + ": event metadata unavailable: " + response.error);
      return;
    }
    const auto events = response.body.find("events");
    if (events == response.body.end() || !events->is_array()) {
      result.warnings.push_back("series " + series + ": Kalshi /events response has no 'events' array");
      return;
    }
    for (const auto &event : *events) {
      const std::string event_ticker = JsonString(event, "event_ticker");
      if (missing.erase(event_ticker) > 0) {
        out[event_ticker] = EventMeta{JsonString(event, "series_ticker"), JsonString(event, "title"),
                                      JsonString(event, "sub_title"), JsonString(event, "category")};
      }
    }
    query.cursor = JsonString(response.body, "cursor");
    if (events->empty() || query.cursor.empty()) {
      break;
    }
  }

  if (!missing.empty()) {
    result.warnings.push_back("series " + series + ": no event metadata found for " +
                              std::to_string(missing.size()) + " event(s)");
  }
}

RefreshResult HttpServer::RefreshMarkets(const RefreshOptions &options) {
  std::lock_guard<std::mutex> lock(refresh_mutex_);
  RefreshResult result;

  // An empty series ticker means "no series filter".
  std::vector<std::string> targets = options.series;
  if (targets.empty()) {
    targets.emplace_back();
  }

  // Fetch everything first so an upstream failure part-way through leaves
  // the store untouched.
  std::vector<std::pair<std::string, std::vector<nlohmann::json>>> batches;
  for (const auto &series : targets) {
    std::vector<nlohmann::json> markets;
    if (!FetchSeries(series, options, markets, result)) {
      return result;
    }
    if (!series.empty()) {
      result.per_series.emplace_back(series, static_cast<int>(markets.size()));
    }
    batches.emplace_back(series, std::move(markets));
  }

  // Event titles/categories can only be looked up per series; an unfiltered
  // refresh spans too many events to enrich cheaply.
  std::unordered_map<std::string, EventMeta> events;
  for (const auto &[series, markets] : batches) {
    if (!series.empty() && !markets.empty()) {
      FetchEventMeta(series, options.status, markets, events, result);
    }
  }
  for (const auto &warning : result.warnings) {
    spdlog::warn("Refresh: {}", warning);
  }

  for (const auto &[series, batch] : batches) {
    for (const auto &market : batch) {
      analytics::MarketSnapshot snapshot = features_->ParseMarketSnapshot(market);
      if (snapshot.ticker.empty()) {
        continue;
      }
      if (snapshot.series_ticker.empty()) {
        snapshot.series_ticker = series;
      }
      const auto meta = events.find(snapshot.event_ticker);
      if (meta != events.end()) {
        if (!meta->second.series_ticker.empty()) {
          snapshot.series_ticker = meta->second.series_ticker;
        }
        if (!meta->second.category.empty()) {
          snapshot.category = meta->second.category;
        }
        snapshot.event_title = meta->second.title;
        snapshot.event_sub_title = meta->second.sub_title;
      }

      store_->UpsertMarket(snapshot, market.dump());

      analytics::FeatureRow feature = features_->ComputeFeatures(snapshot);
      store_->InsertFeature(feature);

      const auto alerts = alerts_->Evaluate(feature);
      for (const auto &alert : alerts) {
        store_->InsertAlert(alert);
      }
      ++result.markets;
      result.alerts += static_cast<int>(alerts.size());
    }
  }

  result.ok = true;
  std::string series_list;
  for (const auto &series : options.series) {
    series_list += (series_list.empty() ? "" : ",") + series;
  }
  spdlog::info("Refresh (status={}, series=[{}]) stored {} markets, raised {} alerts",
               options.status.empty() ? "all" : options.status, series_list, result.markets, result.alerts);
  return result;
}

}  // namespace server
