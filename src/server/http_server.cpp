#include "server/http_server.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace server {

namespace {

constexpr int kMaxKalshiPageLimit = 1000;  // Kalshi rejects /markets?limit > 1000
constexpr int kMaxListLimit = 10000;       // cap for local list endpoints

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

}  // namespace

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
          {"category", event.category},
          {"market_count", event.market_count},
          {"total_volume", event.total_volume},
          {"updated_at", event.updated_at},
      });
    }
    res.set_content(out.dump(2), "application/json");
  });

  server_.Post("/markets/refresh", [this](const httplib::Request &req, httplib::Response &res) {
    int limit = 0;
    std::string error;
    if (!ParseIntParam(req, "limit", 100, 1, kMaxKalshiPageLimit, limit, error)) {
      return SendError(res, 400, error);
    }

    const RefreshResult result = RefreshMarkets(limit);
    if (!result.ok) {
      return SendJson(res, result.http_status,
                      {{"status", "error"}, {"error", result.error}, {"upstream_status", result.upstream_status}});
    }
    SendJson(res, 200,
             {{"status", "ok"}, {"limit", limit}, {"markets", result.markets}, {"alerts", result.alerts}});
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

RefreshResult HttpServer::RefreshMarkets(int limit) {
  RefreshResult result;

  const kalshi::ApiResult response = client_->GetMarkets(limit);
  if (!response.ok) {
    result.http_status = StatusForUpstreamFailure(response.http_status);
    result.upstream_status = response.http_status;
    result.error = response.error;
    return result;
  }

  const auto markets_it = response.body.find("markets");
  if (markets_it == response.body.end() || !markets_it->is_array()) {
    result.http_status = 502;
    result.upstream_status = response.http_status;
    result.error = "Kalshi /markets response has no 'markets' array";
    spdlog::error("{}", result.error);
    return result;
  }
  const nlohmann::json &markets = *markets_it;

  for (const auto &market : markets) {
    analytics::MarketSnapshot snapshot = features_->ParseMarketSnapshot(market);
    if (snapshot.ticker.empty()) {
      continue;
    }

    store_->UpsertMarket(snapshot, market.dump());

    analytics::FeatureRow feature = features_->ComputeFeatures(snapshot);
    store_->InsertFeature(feature, market.dump());

    const auto alerts = alerts_->Evaluate(feature);
    for (const auto &alert : alerts) {
      store_->InsertAlert(alert);
    }
    ++result.markets;
    result.alerts += static_cast<int>(alerts.size());
  }

  result.ok = true;
  spdlog::info("Refresh stored {} markets, raised {} alerts", result.markets, result.alerts);
  return result;
}

}  // namespace server
