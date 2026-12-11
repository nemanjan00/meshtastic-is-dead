// HTTP + WebSocket server for the hackmesh-linux dashboard. Serves GET / (the
// hackmesh/web dashboard), upgrades GET /ws to a binary WebSocket that streams
// hackmesh.Envelope messages, answers registered GET /api/* with static bodies,
// and hands POST bodies (/api/tx, tools) to a callback. Dep-free except mbedtls
// (SHA1+base64 for the WS handshake), which hm already links.
#pragma once
#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <atomic>
#include <functional>

class Httpd {
public:
  ~Httpd();
  bool start(int port, std::string index);
  void stop();

  // Register a static GET response (e.g. "/api/config" -> protobuf bytes).
  void setApi(const std::string& path, std::string body,
              std::string ctype = "application/octet-stream");
  // Handle a POST: (path, query, body) -> response body. Set by main (TX etc.).
  using PostFn = std::function<std::string(const std::string&, const std::string&, const std::string&)>;
  void onPost(PostFn fn) { post_ = std::move(fn); }

  // Push a binary WebSocket message (a serialized Envelope) to every /ws client.
  void broadcastWs(const std::string& binary);

private:
  void acceptLoop();
  void handle(int fd);
  bool wsHandshake(int fd, const std::string& req);
  void addWsFrame(std::string& out, const std::string& payload);

  int listen_fd_ = -1;
  std::string index_;
  std::thread accept_thread_;
  std::atomic<bool> run_{false};
  std::mutex mu_;
  std::vector<int> ws_clients_;
  std::map<std::string, std::pair<std::string, std::string>> api_;  // path -> (body, ctype)
  PostFn post_;
};
