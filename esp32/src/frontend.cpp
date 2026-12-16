#include "frontend.h"

#ifdef IS_FRONTEND
#include <Arduino.h>
#include <errno.h>
#include <esp_timer.h>
#include <fcntl.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <lwip/sockets.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "http_util.h"
#include "stats.h"

// One worker task per backend connection. A worker forwards one request at a time, so up to
// kMaxUpstream requests are in flight while the HTTP server task keeps accepting new ones.
// Connections stay open between requests, like the lab's gRPC connections.
struct Job {
  httpd_req_t* req;  // async copy, owned by the worker
  int node, slot;
  int64_t start_us;
};
struct Conn {
  int fd = -1;
  int node = 0;  // board that fd is connected to
  bool busy = false;
  char buf[1536];
};
struct Backend {  // counters since /reset-stats
  uint32_t count, errors, connects, ping_fails, max_us;
  uint64_t total_us;
};
static const int kNumBackends = sizeof(kBackends) / sizeof(kBackends[0]);

static QueueHandle_t g_jobs;
static SemaphoreHandle_t g_mu;  // guards g_conns' node/busy, g_backends, g_next
static Conn g_conns[kMaxUpstream];
static Backend g_backends[kNumBackends];
static int g_next = 0;  // where the search for the least busy backend starts

static int backendIndex(int node) {
  for (int i = 0; i < kNumBackends; i++)
    if (kBackends[i] == node) return i;
  return 0;
}

// Opens a connection to a backend's HTTP port. -1 if it doesn't answer in time.
static int connectTo(int node) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  sockaddr_in a = {};
  a.sin_family = AF_INET;
  a.sin_port = htons(kHttpPort);
  a.sin_addr.s_addr = (uint32_t)IPAddress(192, 168, 137, 100 + node);

  // Non-blocking connect: lwIP's own connect timeout is far too long.
  int flags = fcntl(fd, F_GETFL, 0);
  fcntl(fd, F_SETFL, flags | O_NONBLOCK);
  bool ok = connect(fd, (sockaddr*)&a, sizeof(a)) == 0;
  if (!ok && errno == EINPROGRESS) {
    fd_set w;
    FD_ZERO(&w);
    FD_SET(fd, &w);
    timeval tv = {.tv_sec = kConnectTimeoutS, .tv_usec = 0};
    int err = 0;
    socklen_t len = sizeof(err);
    ok = select(fd + 1, nullptr, &w, nullptr, &tv) == 1 &&
         getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
  }
  if (!ok) {
    close(fd);
    return -1;
  }
  fcntl(fd, F_SETFL, flags);
  int one = 1;
  timeval tv = {.tv_sec = kBackendTimeoutS, .tv_usec = 0};
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  return fd;
}

static bool sendRequest(int fd, const char* buf, size_t len) {
  while (len > 0) {
    int n = send(fd, buf, len, 0);
    if (n <= 0) return false;
    buf += n;
    len -= (size_t)n;
  }
  return true;
}

// Picks the backend (for kAnyNode: fewest requests in flight, ties in turn) and an idle
// connection, preferably one already open to it. There is one connection per worker, so an idle
// one always exists.
static Conn* acquire(int* node) {
  xSemaphoreTake(g_mu, portMAX_DELAY);
  if (*node == kAnyNode) {
    int best = 0, best_busy = kMaxUpstream + 1;
    for (int k = 0; k < kNumBackends; k++) {
      int i = (g_next + k) % kNumBackends, busy = 0;
      for (const Conn& c : g_conns) busy += c.busy && c.node == kBackends[i];
      if (busy < best_busy) best = i, best_busy = busy;
    }
    g_next = (best + 1) % kNumBackends;
    *node = kBackends[best];
  }
  Conn *same = nullptr, *unused = nullptr, *other = nullptr;
  for (Conn& c : g_conns) {
    if (c.busy) continue;
    if (c.fd < 0) unused = &c;
    else if (c.node == *node) same = &c;
    else other = &c;
  }
  Conn* c = same ? same : unused ? unused : other;
  if (c == other && c->fd >= 0) {
    close(c->fd);
    c->fd = -1;
  }
  c->node = *node;
  c->busy = true;
  xSemaphoreGive(g_mu);
  return c;
}

static void release(Conn* c, int64_t t0, bool ok, int connects) {
  uint32_t dt = (uint32_t)(esp_timer_get_time() - t0);
  xSemaphoreTake(g_mu, portMAX_DELAY);
  Backend& b = g_backends[backendIndex(c->node)];
  b.count++;
  if (!ok) b.errors++;
  b.connects += connects;
  b.total_us += dt;
  if (dt > b.max_us) b.max_us = dt;
  c->busy = false;
  xSemaphoreGive(g_mu);
}

// Sends the request and reads the reply's first bytes, up to at least the end of the headers.
// Returns the number of bytes in c->buf (a terminated string), or -1.
static int exchange(Conn* c, const char* uri, int* connects) {
  for (;;) {
    const bool reused = c->fd >= 0;
    if (!reused) {
      c->fd = connectTo(c->node);
      if (c->fd < 0) return -1;
      ++*connects;
    }
    int n = snprintf(c->buf, sizeof(c->buf), "GET %s HTTP/1.1\r\nHost: node%d\r\n\r\n", uri, c->node);
    int got = 0;
    bool timed_out = false;
    if (sendRequest(c->fd, c->buf, (size_t)n)) {
      while (got < (int)sizeof(c->buf) - 1) {
        int r = recv(c->fd, c->buf + got, sizeof(c->buf) - 1 - got, 0);
        if (r <= 0) {
          timed_out = r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
          break;
        }
        got += r;
        c->buf[got] = '\0';
        if (strstr(c->buf, "\r\n\r\n")) return got;
      }
    }
    close(c->fd);
    c->fd = -1;
    // An old connection that the backend had closed (e.g. it restarted): try once on a new one.
    if (!reused || got > 0 || timed_out) return -1;
  }
}

// Passes the backend's reply on unchanged (status, headers incl. its X-Node, body).
// Returns the HTTP status, or -1 if the client's connection is no longer usable.
static int relay(Conn* c, httpd_req_t* req, int64_t t0) {
  int connects = 0;
  int got = exchange(c, req->uri, &connects);
  const char* cl = got > 0 ? strstr(c->buf, "Content-Length: ") : nullptr;
  if (!cl) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
    const int node = c->node;
    release(c, t0, false, connects);
    // Lab 2 answers 500 with the gRPC error text when a service can't be reached.
    char body[80], out[256];
    int n = snprintf(body, sizeof(body), "rpc error: code = Unavailable desc = no reply from node %d\n", node);
    n = snprintf(out, sizeof(out),
                 "HTTP/1.1 500 Internal Server Error\r\nContent-Type: text/plain; charset=utf-8\r\n"
                 "Content-Length: %d\r\nX-Node: %s\r\n\r\n%s", n, NODE_ID, body);
    return sendAll(req, out, (size_t)n) ? 500 : -1;
  }
  const int status = atoi(c->buf + 9);  // after "HTTP/1.1 "
  const int head = (int)(strstr(c->buf, "\r\n\r\n") + 4 - c->buf);
  int left = head + atoi(cl + 16) - got;  // bytes still to come from the backend

  bool client_ok = sendAll(req, c->buf, (size_t)got);
  while (left > 0 && client_ok) {
    int r = recv(c->fd, c->buf, min<int>(left, sizeof(c->buf)), 0);
    if (r <= 0) break;
    left -= r;
    client_ok = sendAll(req, c->buf, (size_t)r);
  }
  if (left != 0) {  // reply cut short: neither connection is at a request boundary any more
    close(c->fd);
    c->fd = -1;
  }
  const bool ok = left == 0;
  release(c, t0, ok, connects);
  return ok && client_ok ? status : -1;
}

static void workerTask(void*) {
  Job j;
  for (;;) {
    if (xQueueReceive(g_jobs, &j, portMAX_DELAY) != pdTRUE) continue;
    int64_t t0 = esp_timer_get_time();
    Conn* c = acquire(&j.node);
    int status = relay(c, j.req, t0);
    xSemaphoreTake(g_mu, portMAX_DELAY);  // several workers may finish the same endpoint at once
    statsRecord(j.slot, j.start_us, status > 0 && status < 400);
    xSemaphoreGive(g_mu);
    // After a failed send, make the server see the client's connection as closed.
    if (status < 0) shutdown(httpd_req_to_sockfd(j.req), SHUT_RDWR);
    httpd_req_async_handler_complete(j.req);  // gives the socket back to the server task
  }
}

int forward(httpd_req_t* req, int node, int slot, int64_t start_us) {
  Job j = {nullptr, node, slot, start_us};
  if (httpd_req_async_handler_begin(req, &j.req) != ESP_OK)
    return sendError(req, 500, "frontend out of memory");
  xQueueSend(g_jobs, &j, portMAX_DELAY);  // never blocks: one place per client connection
  return 0;
}

bool frontendInit() {
  g_mu = xSemaphoreCreateMutex();
  g_jobs = xQueueCreate(kMaxOpenSockets, sizeof(Job));
  if (!g_mu || !g_jobs) return false;
  // Same core and priority as the HTTP server, so core 1 still holds all the application work.
  for (int i = 0; i < kMaxUpstream; i++)
    if (xTaskCreatePinnedToCore(workerTask, "forward", 4096, nullptr, tskIDLE_PRIORITY + 5, nullptr,
                                kHttpCore) != pdPASS)
      return false;
  return true;
}

void frontendKeepAlive() {
  static const char kPing[] = "GET /ping HTTP/1.1\r\nHost: node\r\n\r\n";
  for (int i = 0; i < kNumBackends; i++) {
    // A new connection each time: it also resets the backend's own no-client timer (kNoClientMs).
    int fd = connectTo(kBackends[i]);
    char first;
    bool ok = fd >= 0 && sendRequest(fd, kPing, sizeof(kPing) - 1) && recv(fd, &first, 1, 0) == 1;
    // Closing with the rest unread resets the connection, so it leaves no TIME_WAIT entry behind.
    if (fd >= 0) close(fd);
    if (ok) continue;
    Serial.printf("Backend node %d did not answer /ping\n", kBackends[i]);
    xSemaphoreTake(g_mu, portMAX_DELAY);
    g_backends[i].ping_fails++;
    xSemaphoreGive(g_mu);
  }
}

int frontendStats(char* out, size_t len) {
  int n = snprintf(out, len, ",\"backends\":{");
  xSemaphoreTake(g_mu, portMAX_DELAY);
  for (int i = 0; i < kNumBackends; i++) {
    const Backend& b = g_backends[i];
    n += snprintf(out + n, len - n,
                  "%s\"%d\":{\"count\":%lu,\"errors\":%lu,\"mean_us\":%.1f,\"max_us\":%lu,"
                  "\"connects\":%lu,\"ping_fails\":%lu}",
                  i ? "," : "", kBackends[i], (unsigned long)b.count, (unsigned long)b.errors,
                  b.count ? (double)b.total_us / b.count : 0.0, (unsigned long)b.max_us,
                  (unsigned long)b.connects, (unsigned long)b.ping_fails);
  }
  xSemaphoreGive(g_mu);
  n += snprintf(out + n, len - n, "}");
  return n;
}

void frontendResetStats() {
  xSemaphoreTake(g_mu, portMAX_DELAY);
  memset(g_backends, 0, sizeof(g_backends));
  xSemaphoreGive(g_mu);
}
#endif
