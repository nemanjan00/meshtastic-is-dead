#include "httpd.h"
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <mbedtls/sha1.h>
#include <mbedtls/base64.h>

Httpd::~Httpd() { stop(); }

static bool writeAll(int fd, const char* p, size_t n) {
  while (n) {
    ssize_t w = write(fd, p, n);
    if (w <= 0) return false;
    p += (size_t)w; n -= (size_t)w;
  }
  return true;
}

bool Httpd::start(int port, std::string index) {
  signal(SIGPIPE, SIG_IGN);
  index_ = std::move(index);
  listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd_ < 0) { perror("socket"); return false; }
  int yes = 1;
  setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = INADDR_ANY;
  addr.sin_port = htons(port);
  if (bind(listen_fd_, (sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return false; }
  if (listen(listen_fd_, 16) < 0) { perror("listen"); return false; }
  run_ = true;
  accept_thread_ = std::thread([this] { acceptLoop(); });
  return true;
}

void Httpd::stop() {
  run_ = false;
  if (listen_fd_ >= 0) { shutdown(listen_fd_, SHUT_RDWR); close(listen_fd_); listen_fd_ = -1; }
  if (accept_thread_.joinable()) accept_thread_.join();
  std::lock_guard<std::mutex> lk(mu_);
  for (int fd : ws_clients_) close(fd);
  ws_clients_.clear();
}

void Httpd::setApi(const std::string& path, std::string body, std::string ctype) {
  std::lock_guard<std::mutex> lk(mu_);
  api_[path] = { std::move(body), std::move(ctype) };
}

void Httpd::acceptLoop() {
  while (run_) {
    int fd = accept(listen_fd_, nullptr, nullptr);
    if (fd < 0) { if (run_) continue; else break; }
    std::thread(&Httpd::handle, this, fd).detach();
  }
}

static std::string header(const std::string& req, const char* name) {
  // case-insensitive-ish header fetch from a raw request
  std::string key = name;
  size_t pos = 0;
  std::string low = req;
  for (char& c : low) c = (char)tolower((unsigned char)c);
  for (char& c : key) c = (char)tolower((unsigned char)c);
  pos = low.find("\n" + key + ":");
  if (pos == std::string::npos) {
    if (low.compare(0, key.size() + 1, key + ":") == 0) pos = 0; else return "";
  } else {
    pos += 1;
  }
  size_t colon = req.find(':', pos);
  if (colon == std::string::npos) return "";
  size_t end = req.find("\r\n", colon);
  std::string v = req.substr(colon + 1, end - colon - 1);
  size_t a = v.find_first_not_of(" \t");
  size_t b = v.find_last_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return v.substr(a, b - a + 1);
}

bool Httpd::wsHandshake(int fd, const std::string& req) {
  std::string key = header(req, "Sec-WebSocket-Key");
  if (key.empty()) return false;
  std::string magic = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  unsigned char sha[20];
  mbedtls_sha1((const unsigned char*)magic.data(), magic.size(), sha);
  unsigned char b64[64]; size_t blen = 0;
  mbedtls_base64_encode(b64, sizeof(b64), &blen, sha, 20);
  std::string resp =
      "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
      "Connection: Upgrade\r\nSec-WebSocket-Accept: " + std::string((char*)b64, blen) + "\r\n\r\n";
  if (!writeAll(fd, resp.data(), resp.size())) return false;
  int one = 1; setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  { std::lock_guard<std::mutex> lk(mu_); ws_clients_.push_back(fd); }
  return true;
}

void Httpd::addWsFrame(std::string& out, const std::string& p) {
  out.push_back((char)0x82);  // FIN + binary opcode
  size_t n = p.size();
  if (n < 126) {
    out.push_back((char)n);
  } else if (n < 65536) {
    out.push_back((char)126);
    out.push_back((char)((n >> 8) & 0xff));
    out.push_back((char)(n & 0xff));
  } else {
    out.push_back((char)127);
    for (int i = 7; i >= 0; i--) out.push_back((char)((n >> (8 * i)) & 0xff));
  }
  out.append(p);
}

void Httpd::broadcastWs(const std::string& binary) {
  std::string frame;
  addWsFrame(frame, binary);
  std::lock_guard<std::mutex> lk(mu_);
  for (auto it = ws_clients_.begin(); it != ws_clients_.end();) {
    if (!writeAll(*it, frame.data(), frame.size())) { close(*it); it = ws_clients_.erase(it); }
    else ++it;
  }
}

static void sendStatus(int fd, const char* status) {
  std::string r = std::string("HTTP/1.1 ") + status +
                  "\r\nContent-Length: 0\r\nAccess-Control-Allow-Origin: *\r\n"
                  "Connection: close\r\n\r\n";
  writeAll(fd, r.data(), r.size());
}

static void sendBody(int fd, const std::string& body, const std::string& ctype) {
  char hdr[256];
  int hl = snprintf(hdr, sizeof(hdr),
      "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
      "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n",
      ctype.c_str(), body.size());
  writeAll(fd, hdr, hl);
  if (!body.empty()) writeAll(fd, body.data(), body.size());
}

void Httpd::handle(int fd) {
  std::string req;
  char buf[4096];
  // read until headers complete (small requests; POST bodies here are tiny)
  for (int i = 0; i < 8; i++) {
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n <= 0) break;
    req.append(buf, (size_t)n);
    if (req.find("\r\n\r\n") != std::string::npos) {
      // if there's a body, make sure we have it all (Content-Length)
      std::string cl = header(req, "Content-Length");
      if (cl.empty()) break;
      size_t hend = req.find("\r\n\r\n") + 4;
      size_t want = (size_t)atoi(cl.c_str());
      if (req.size() - hend >= want) break;
    } else if (req.size() > 1 << 16) {
      break;
    }
  }
  if (req.empty()) { close(fd); return; }

  char method[8] = {}, target[512] = {};
  sscanf(req.c_str(), "%7s %511s", method, target);
  std::string path = target, query;
  size_t q = path.find('?');
  if (q != std::string::npos) { query = path.substr(q + 1); path = path.substr(0, q); }

  // WebSocket upgrade
  std::string up = header(req, "Upgrade");
  for (char& c : up) c = (char)tolower((unsigned char)c);
  if (path == "/ws" && up == "websocket") {
    if (!wsHandshake(fd, req)) close(fd);
    return;  // keep open on success (broadcastWs writes to it)
  }

  if (strcmp(method, "GET") == 0 && (path == "/" || path == "/index.html")) {
    sendBody(fd, index_, "text/html; charset=utf-8");
    close(fd); return;
  }

  if (strcmp(method, "GET") == 0) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = api_.find(path);
    if (it != api_.end()) { sendBody(fd, it->second.first, it->second.second); close(fd); return; }
  }

  if ((strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0) && post_) {
    size_t hend = req.find("\r\n\r\n");
    std::string body = (hend != std::string::npos) ? req.substr(hend + 4) : "";
    std::string out = post_(path, query, body);
    sendBody(fd, out, "application/octet-stream");
    close(fd); return;
  }

  sendStatus(fd, "404 Not Found");
  close(fd);
}
