#include "kalshi/leagues.h"

#include <algorithm>
#include <cctype>

namespace kalshi {

namespace {

std::vector<std::string> SplitList(const std::string &value) {
  std::vector<std::string> parts;
  std::string current;
  auto flush = [&]() {
    const auto begin = current.find_first_not_of(" \t");
    if (begin != std::string::npos) {
      const auto end = current.find_last_not_of(" \t");
      parts.push_back(current.substr(begin, end - begin + 1));
    }
    current.clear();
  };
  for (const char c : value) {
    if (c == ',') {
      flush();
    } else {
      current.push_back(c);
    }
  }
  flush();
  return parts;
}

std::string Transform(std::string value, int (*fn)(int)) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [fn](unsigned char c) { return static_cast<char>(fn(c)); });
  return value;
}

void AppendUnique(std::vector<std::string> &out, const std::string &value) {
  if (std::find(out.begin(), out.end(), value) == out.end()) {
    out.push_back(value);
  }
}

}  // namespace

const std::vector<League> &Leagues() {
  static const std::vector<League> leagues = {
      {"nfl", "KXNFLGAME", "NFL Game"},
      {"nba", "KXNBAGAME", "NBA Game"},
      {"ncaaf", "KXNCAAFGAME", "College Football Game"},
      {"ncaaf_champ", "KXNCAAF", "NCAAF Championship (CFP national title winner)"},
      {"ncaamb", "KXNCAAMBGAME", "Men's College Basketball Game"},
      {"ncaawb", "KXNCAAWBGAME", "Women's College Basketball Game"},
      {"nhl", "KXNHLGAME", "NHL Game"},
      {"mlb", "KXMLBGAME", "Professional Baseball Game"},
      {"epl", "KXEPLGAME", "English Premier League Game"},
  };
  return leagues;
}

bool ResolveSeries(const std::vector<std::string> &leagues,
                   const std::vector<std::string> &series_tickers,
                   std::vector<std::string> &out,
                   std::string &error) {
  out.clear();
  for (const auto &entry : leagues) {
    for (const auto &raw : SplitList(entry)) {
      const std::string name = Transform(raw, ::tolower);
      const auto &known = Leagues();
      const auto it = std::find_if(known.begin(), known.end(),
                                   [&](const League &league) { return name == league.name; });
      if (it == known.end()) {
        error = "unknown league '" + raw + "'; known leagues:";
        for (const auto &league : known) {
          error += std::string(" ") + league.name;
        }
        return false;
      }
      AppendUnique(out, it->series_ticker);
    }
  }
  for (const auto &entry : series_tickers) {
    for (const auto &raw : SplitList(entry)) {
      AppendUnique(out, Transform(raw, ::toupper));
    }
  }
  return true;
}

}  // namespace kalshi
