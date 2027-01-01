#pragma once

#include <string>

namespace analytics {

// Units used throughout the analytics pipeline, storage and HTTP API:
//   * Prices (bid/ask/last/mid/spread) are in CENTS, 0-100. Kalshi's current API
//     quotes dollar strings ("0.4300"); these are converted so $0.43 == 43.0.
//     This matches Kalshi's legacy integer-cent fields, so alert thresholds
//     (KALSHI_ALERT_JUMP, KALSHI_ALERT_SPREAD) are also expressed in cents.
//   * Quantities (volume, volume_24h, open_interest) are in contracts and may
//     be fractional (Kalshi "*_fp" fields).
//   * prob is price / 100, i.e. 0-1.
struct MarketSnapshot {
  std::string ticker;
  std::string event_ticker;
  std::string series_ticker;
  std::string status;
  std::string category;         // from the parent event (markets no longer carry it)
  std::string title;            // e.g. "New England wins"
  std::string yes_sub_title;    // e.g. "New England"
  std::string event_title;      // e.g. "Denver vs New England"
  std::string event_sub_title;  // e.g. "DEN vs NE (Jan 3)"
  double yes_bid = 0.0;
  double yes_ask = 0.0;
  double no_bid = 0.0;
  double no_ask = 0.0;
  double last_price = 0.0;
  double volume = 0.0;
  double volume_24h = 0.0;
  double open_interest = 0.0;
  // Time this snapshot was observed by us (UTC ISO-8601).
  std::string updated_at;
};

struct FeatureRow {
  std::string ticker;
  std::string ts;
  double mid = 0.0;     // cents
  double spread = 0.0;  // cents
  double prob = 0.0;    // 0-1
  double volume = 0.0;  // contracts
};

struct Alert {
  std::string ticker;
  std::string ts;
  std::string type;
  double score = 0.0;
  std::string details;
};

struct EventSummary {
  std::string event_ticker;
  std::string series_ticker;
  std::string title;
  std::string sub_title;
  std::string category;
  int market_count = 0;
  double total_volume = 0.0;
  std::string updated_at;
};

}  // namespace analytics
