#pragma once

#include <curl/curl.h>

#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace utils {

struct HttpResponse {
  long status = 0;             // 0 when no HTTP response was received
  std::string body;
  std::map<std::string, std::string> headers;
  std::string error;           // transport error (curl), empty on success
};

// Wraps a single reusable curl easy handle. Requests are serialized with a
// mutex because a curl easy handle must not be used by two threads at once
// (the HTTP server handles requests on a thread pool).
class HttpClient {
 public:
  HttpClient();
  ~HttpClient();

  HttpClient(const HttpClient &) = delete;
  HttpClient &operator=(const HttpClient &) = delete;

  HttpResponse Get(const std::string &url, const std::map<std::string, std::string> &headers = {});
  HttpResponse Post(const std::string &url,
                    const std::string &body,
                    const std::map<std::string, std::string> &headers = {});

 private:
  CURL *curl_;
  std::mutex mutex_;
  HttpResponse Execute(const std::string &url,
                       const std::string &method,
                       const std::string &body,
                       const std::map<std::string, std::string> &headers);
};

}  // namespace utils
