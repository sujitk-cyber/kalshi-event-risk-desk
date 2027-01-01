#include "kalshi/kalshi_client.h"

#include "kalshi/kalshi_signer.h"
#include "utils/base64.h"

#include <chrono>
#include <initializer_list>
#include <iomanip>
#include <sstream>
#include <thread>
#include <utility>

#include <spdlog/spdlog.h>

namespace kalshi {

namespace {
std::string NowMs() {
  using namespace std::chrono;
  const auto now = time_point_cast<milliseconds>(system_clock::now());
  return std::to_string(now.time_since_epoch().count());
}

// Percent-encodes a query-string value (RFC 3986 unreserved set kept as-is).
std::string UrlEncode(const std::string &value) {
  std::ostringstream out;
  out << std::hex << std::uppercase << std::setfill('0');
  for (const unsigned char c : value) {
    const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                            c == '-' || c == '_' || c == '.' || c == '~';
    if (unreserved) {
      out << c;
    } else {
      out << '%' << std::setw(2) << static_cast<int>(c);
    }
  }
  return out.str();
}

// "<base>?limit=N&k=v..." with empty values omitted and values URL-encoded.
std::string BuildQueryPath(const std::string &base, int limit,
                           std::initializer_list<std::pair<const char *, std::string>> params) {
  std::ostringstream path;
  path << base << "?limit=" << limit;
  for (const auto &[name, value] : params) {
    if (!value.empty()) {
      path << '&' << name << '=' << UrlEncode(value);
    }
  }
  return path.str();
}

std::string StringField(const nlohmann::json &obj, const char *key) {
  const auto it = obj.find(key);
  return (it != obj.end() && it->is_string()) ? it->get<std::string>() : "";
}

// Kalshi uses (at least) two error shapes:
//   {"msg": "Parameter validation failed ..."}
//   {"error": {"code": "bad_request", "message": "bad request", "details": "invalid status filter"}}
std::string ExtractErrorMessage(const nlohmann::json &body) {
  if (!body.is_object()) {
    return "";
  }
  std::string msg = StringField(body, "msg");
  if (!msg.empty()) {
    return msg;
  }
  const auto it = body.find("error");
  if (it == body.end()) {
    return "";
  }
  if (it->is_string()) {
    return it->get<std::string>();
  }
  if (!it->is_object()) {
    return "";
  }
  const std::string code = StringField(*it, "code");
  std::string detail = StringField(*it, "details");
  if (detail.empty()) {
    detail = StringField(*it, "message");
  }
  if (code.empty()) {
    return detail;
  }
  return detail.empty() ? code : code + ": " + detail;
}

ApiResult ToResult(const utils::HttpResponse &response) {
  ApiResult result;
  result.http_status = response.status;

  if (!response.error.empty() || response.status == 0) {
    result.error = "request to Kalshi failed: " + (response.error.empty() ? std::string("no response") : response.error);
    return result;
  }

  nlohmann::json body = nlohmann::json::parse(response.body, nullptr, /*allow_exceptions=*/false);
  const bool is_json = !body.is_discarded();

  if (response.status < 200 || response.status >= 300) {
    std::string message = is_json ? ExtractErrorMessage(body) : "";
    if (message.empty()) {
      message = response.body.substr(0, 300);
    }
    result.error = "Kalshi HTTP " + std::to_string(response.status) + (message.empty() ? "" : ": " + message);
    if (is_json) {
      result.body = std::move(body);
    }
    return result;
  }

  if (!is_json || !body.is_object()) {
    result.error = "Kalshi returned an unexpected non-JSON-object response (HTTP " +
                   std::to_string(response.status) + ")";
    return result;
  }

  result.ok = true;
  result.body = std::move(body);
  return result;
}

bool IsRetryable(long status) {
  return status == 429 || status == 502 || status == 503 || status == 504;
}

}  // namespace

KalshiClient::KalshiClient(KalshiClientConfig config, std::shared_ptr<utils::HttpClient> http)
    : config_(std::move(config)), http_(std::move(http)) {}

ApiResult KalshiClient::GetMarkets(const MarketQuery &query) {
  return Fetch(BuildQueryPath("/markets", query.limit,
                              {{"cursor", query.cursor},
                               {"series_ticker", query.series_ticker},
                               {"status", query.status},
                               {"mve_filter", query.mve_filter}}));
}

ApiResult KalshiClient::GetMarket(const std::string &ticker) {
  return Fetch("/markets/" + UrlEncode(ticker));
}

ApiResult KalshiClient::GetEvents(const EventQuery &query) {
  return Fetch(BuildQueryPath("/events", query.limit,
                              {{"cursor", query.cursor},
                               {"series_ticker", query.series_ticker},
                               {"status", query.status}}));
}

ApiResult KalshiClient::GetPortfolio() {
  const std::string path = "/portfolio";
  const std::string body = "";
  return Fetch(path, BuildAuthHeaders("GET", path, body));
}

std::string KalshiClient::BuildUrl(const std::string &path) const {
  return config_.base_url + path;
}

// GET with a small retry budget for rate limiting (429) and transient gateway
// errors; Kalshi's public tier rate-limits bursts such as paginated refreshes.
ApiResult KalshiClient::Fetch(const std::string &path, const std::map<std::string, std::string> &headers) {
  constexpr int kMaxAttempts = 4;
  const std::string url = BuildUrl(path);

  utils::HttpResponse response;
  for (int attempt = 1;; ++attempt) {
    response = http_->Get(url, headers);
    if (!IsRetryable(response.status) || attempt == kMaxAttempts) {
      break;
    }
    const std::chrono::milliseconds delay(500 << (attempt - 1));  // 500ms, 1s, 2s
    spdlog::warn("Kalshi GET {} returned HTTP {}; retrying in {} ms (attempt {}/{})", path, response.status,
                 delay.count(), attempt + 1, kMaxAttempts);
    std::this_thread::sleep_for(delay);
  }

  ApiResult result = ToResult(response);
  if (!result.ok) {
    spdlog::error("Kalshi GET {} failed: {}", path, result.error);
  }
  return result;
}

std::map<std::string, std::string> KalshiClient::BuildAuthHeaders(const std::string &method,
                                                                   const std::string &path,
                                                                   const std::string &body) const {
  std::map<std::string, std::string> headers;
  if (config_.api_key.empty() || config_.private_key_path.empty()) {
    spdlog::warn("Kalshi auth missing; returning empty headers");
    return headers;
  }

  const std::string timestamp = NowMs();
  const std::string payload = timestamp + method + path + body;

  std::string signature_b64;
  try {
    KalshiSigner signer(config_.private_key_path);
    const std::string raw_signature = signer.SignPssSha256(payload);
    signature_b64 = utils::Base64Encode(raw_signature);
  } catch (const std::exception &ex) {
    spdlog::error("Failed to sign request: {}", ex.what());
    return headers;
  }

  headers["KALSHI-ACCESS-KEY"] = config_.api_key;
  headers["KALSHI-ACCESS-SIGNATURE"] = signature_b64;
  headers["KALSHI-ACCESS-TIMESTAMP"] = timestamp;

  return headers;
}

}  // namespace kalshi
