#include "analytics/feature_engine.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>

namespace analytics {

namespace {
std::string GetString(const nlohmann::json &obj, const char *key) {
  if (obj.contains(key) && obj[key].is_string()) {
    return obj[key].get<std::string>();
  }
  return "";
}

// Reads a JSON number, or a string holding a number (Kalshi sends prices and
// quantities as strings such as "0.4300" and "61516.02"). Returns false when
// the key is absent or not numeric, so callers can fall back to legacy fields.
bool ReadNumber(const nlohmann::json &obj, const char *key, double &out) {
  if (!obj.is_object()) {
    return false;
  }
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return false;
  }
  if (it->is_number()) {
    out = it->get<double>();
    return std::isfinite(out);
  }
  if (it->is_string()) {
    const std::string &text = it->get_ref<const std::string &>();
    if (text.empty()) {
      return false;
    }
    char *end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    if (end != text.c_str() + text.size() || !std::isfinite(value)) {
      return false;
    }
    out = value;
    return true;
  }
  return false;
}

// Price in cents. Prefers the current "<name>_dollars" field and converts it
// to cents; falls back to the legacy integer-cent field.
double GetPriceCents(const nlohmann::json &obj, const char *dollars_key, const char *legacy_cents_key) {
  double value = 0.0;
  if (ReadNumber(obj, dollars_key, value)) {
    // Dollars carry at most 4 decimals; round so e.g. "0.4300" is exactly 43.0
    // and spreads compare cleanly against thresholds.
    return std::round(value * 10000.0) / 100.0;
  }
  if (ReadNumber(obj, legacy_cents_key, value)) {
    return value;
  }
  return 0.0;
}

// Quantity in contracts. Prefers the current "<name>_fp" field.
double GetQuantity(const nlohmann::json &obj, const char *fp_key, const char *legacy_key) {
  double value = 0.0;
  if (ReadNumber(obj, fp_key, value) || ReadNumber(obj, legacy_key, value)) {
    return value;
  }
  return 0.0;
}

std::string NowIso() {
  using namespace std::chrono;
  auto now = system_clock::now();
  auto now_time = system_clock::to_time_t(now);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &now_time);
#else
  gmtime_r(&now_time, &tm);
#endif
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm);
  return std::string(buffer);
}

}  // namespace

MarketSnapshot FeatureEngine::ParseMarketSnapshot(const nlohmann::json &market) const {
  MarketSnapshot snapshot;
  snapshot.ticker = GetString(market, "ticker");
  snapshot.event_ticker = GetString(market, "event_ticker");
  snapshot.status = GetString(market, "status");
  snapshot.series_ticker = GetString(market, "series_ticker");
  snapshot.category = GetString(market, "category");
  snapshot.title = GetString(market, "title");
  snapshot.yes_sub_title = GetString(market, "yes_sub_title");
  if (snapshot.yes_sub_title.empty()) {
    snapshot.yes_sub_title = GetString(market, "subtitle");  // legacy field
  }
  snapshot.yes_bid = GetPriceCents(market, "yes_bid_dollars", "yes_bid");
  snapshot.yes_ask = GetPriceCents(market, "yes_ask_dollars", "yes_ask");
  snapshot.no_bid = GetPriceCents(market, "no_bid_dollars", "no_bid");
  snapshot.no_ask = GetPriceCents(market, "no_ask_dollars", "no_ask");
  snapshot.last_price = GetPriceCents(market, "last_price_dollars", "last_price");
  snapshot.volume = GetQuantity(market, "volume_fp", "volume");
  snapshot.volume_24h = GetQuantity(market, "volume_24h_fp", "volume_24h");
  snapshot.open_interest = GetQuantity(market, "open_interest_fp", "open_interest");

  // Observation time. Kalshi's "updated_time" only tracks metadata edits (it
  // does not move when quotes change), so it is not used as the snapshot time.
  snapshot.updated_at = NowIso();

  return snapshot;
}

FeatureRow FeatureEngine::ComputeFeatures(const MarketSnapshot &snapshot) const {
  FeatureRow row;
  row.ticker = snapshot.ticker;
  row.ts = snapshot.updated_at;

  if (snapshot.yes_bid > 0.0 && snapshot.yes_ask > 0.0) {
    row.mid = (snapshot.yes_bid + snapshot.yes_ask) / 2.0;
    row.spread = snapshot.yes_ask - snapshot.yes_bid;
  } else {
    row.mid = snapshot.last_price;
    row.spread = 0.0;
  }

  // Prices are in cents, so dividing by 100 yields a 0-1 probability.
  if (snapshot.last_price > 0.0) {
    row.prob = snapshot.last_price / 100.0;
  } else if (row.mid > 0.0) {
    row.prob = row.mid / 100.0;
  }

  row.volume = snapshot.volume;
  return row;
}

}  // namespace analytics
