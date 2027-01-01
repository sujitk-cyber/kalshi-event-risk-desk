#pragma once

#include <string>
#include <vector>

namespace kalshi {

// Convenience aliases for Kalshi sports series (single-game winner markets
// unless noted). Each series ticker was checked against the production API.
struct League {
  const char *name;           // e.g. "nfl"
  const char *series_ticker;  // e.g. "KXNFLGAME"
  const char *title;          // Kalshi's series title
};

const std::vector<League> &Leagues();

// Resolves league aliases and explicit series tickers into a de-duplicated,
// order-preserving list of series tickers. Each input entry may itself be a
// comma-separated list ("nfl,nba"). League names are case-insensitive; series
// tickers are upper-cased (Kalshi tickers are upper-case). Returns false and
// sets error for an unknown league.
bool ResolveSeries(const std::vector<std::string> &leagues,
                   const std::vector<std::string> &series_tickers,
                   std::vector<std::string> &out,
                   std::string &error);

}  // namespace kalshi
