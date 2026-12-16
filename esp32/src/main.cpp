// Welp-on-ESP32: single-node server for the wimpy-cluster experiments.
//
// Welp endpoints mirror the Lab 2 frontend (same URLs, parameters, JSON and
// error responses); see welp.h. Extra endpoints for the experiments:
//   /ping         tiny "ok" response, no work        -> pure network baseline
//   /cpu          ?iters=N (default 200)             -> CPU-bound workload
//   /stats        JSON: per-endpoint count + service time, CPU util, heap, RSSI, connections
//   /reset-stats  zero the counters before a run
//   /reboot       restart the board (the scripts use it when a board's free memory stays
//                 stuck below idle after an overload; see load-generation/lib.sh)
//
// Every response carries an "X-Node" header so you can check where a load
// balancer sent each request.
//
// Files: config.h (per-board settings), http_util (parsing/responses),
// stats (measurement), detail/review/reservation (Welp services),
// static_site (lab static files), frontend (F1 mode: forwards to backend boards).

#include <Arduino.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include "config.h"
#include "frontend.h"
#include "http_util.h"
#include "stats.h"
#include "welp.h"

// ---------------------------------------------------------------------------
// Benchmark-only handlers
// ---------------------------------------------------------------------------
static int pingHandler(httpd_req_t* req) {
  return sendBody(req, 200, "text/plain", "ok", 2);
}

// Deterministic CPU work: FNV-1a over a 256-byte buffer, `iters` times.
static uint8_t g_burn_buf[256];

static uint32_t burnCpu(uint32_t iters) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < iters; i++) {
    for (int j = 0; j < 256; j++) {
      h ^= (uint8_t)(g_burn_buf[j] ^ (uint8_t)i);
      h *= 16777619u;
    }
  }
  return h;
}

[[maybe_unused]] static int cpuHandler(httpd_req_t* req) {
  char q[64];
  int32_t v;
  uint32_t iters = 200;
  readQuery(req, q, sizeof(q));
  if (getInt(q, "iters", &v) && v > 0) iters = min<uint32_t>((uint32_t)v, kMaxCpuIters);
  uint32_t h = burnCpu(iters);

  char body[96];
  snprintf(body, sizeof(body), "{\"iters\":%lu,\"hash\":%lu}\n", (unsigned long)iters,
           (unsigned long)h);
  return sendJson(req, body);
}

// Software restart (reset reason "software"; boot_count goes up, Wi-Fi drops start at 0).
static int rebootHandler(httpd_req_t* req) {
  int rc = sendBody(req, 200, "text/plain", "rebooting", 9);
  delay(300);  // let the reply leave before the radio goes down
  ESP.restart();
  return rc;
}

// ---------------------------------------------------------------------------
// Routes. Every request goes through dispatch(), which times the handler
// (sendBody() adds the X-Node header). `stat` is the /stats name (nullptr = not timed).
// ---------------------------------------------------------------------------
#ifdef IS_FRONTEND
#define SERVICE(fn, node) nullptr, node  // forwarded to a backend board
#else
#define SERVICE(fn, node) fn, 0  // handled here
#endif

struct Route {
  const char* uri;
  int (*fn)(httpd_req_t*);
  int node;  // 0 = handled here
  const char* stat;
  int slot;  // filled in by startServer()
};

static Route g_routes[] = {
    {"/", serveIndex, 0, "root"},
    {"/index.html", serveIndex, 0, "root"},
    {"/styles.css", serveCss, 0, "static"},
    {"/script.js", serveJs, 0, "static"},
    {"/get-detail", SERVICE(getDetail, kDetailNode), "get_detail"},
    {"/post-detail", SERVICE(postDetail, kDetailNode), "post_detail"},
    {"/get-review", SERVICE(getReview, kReviewNode), "get_review"},
    {"/post-review", SERVICE(postReview, kReviewNode), "post_review"},
    {"/search-reviews", SERVICE(searchReviews, kReviewNode), "search_reviews"},
    {"/get-reservation", SERVICE(getReservation, kReservationNode), "get_reservation"},
    {"/make-reservation", SERVICE(makeReservation, kReservationNode), "make_reservation"},
    {"/most-popular", SERVICE(mostPopular, kReservationNode), "most_popular"},
    {"/ping", pingHandler, 0, "ping"},
    {"/cpu", SERVICE(cpuHandler, kAnyNode), "cpu"},
    {"/stats", statsHandler, 0, nullptr},
    {"/reset-stats", resetStatsHandler, 0, nullptr},
    {"/reboot", rebootHandler, 0, nullptr},
};
static const int kNumRoutes = sizeof(g_routes) / sizeof(g_routes[0]);

static esp_err_t dispatch(httpd_req_t* req) {
  const Route* r = (const Route*)req->user_ctx;
  int64_t t0 = esp_timer_get_time();
#ifdef IS_FRONTEND
  int status = r->node ? forward(req, r->node, r->slot, t0) : r->fn(req);
  if (status == 0) return ESP_OK;  // a worker replies and records it
#else
  int status = r->fn(req);
#endif
  statsRecord(r->slot, t0, status > 0 && status < 400);
  return status > 0 ? ESP_OK : ESP_FAIL;  // ESP_FAIL closes the socket after a send error
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
static httpd_handle_t startServer() {
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.server_port = kHttpPort;
  cfg.core_id = kHttpCore;
  cfg.stack_size = 8192;
  cfg.max_uri_handlers = kNumRoutes;
  cfg.max_open_sockets = kMaxOpenSockets;
  cfg.backlog_conn = 8;
  cfg.lru_purge_enable = true;  // evict the oldest idle connection when full
  cfg.recv_wait_timeout = 5;
  cfg.send_wait_timeout = 5;
  cfg.open_fn = statsOnOpen;
  cfg.close_fn = statsOnClose;

  httpd_handle_t server = nullptr;
  if (httpd_start(&server, &cfg) != ESP_OK) {
    Serial.printf("httpd_start failed with %d sockets, retrying with 7\n", kMaxOpenSockets);
    cfg.max_open_sockets = 7;
    if (httpd_start(&server, &cfg) != ESP_OK) {
      Serial.println("httpd_start failed");
      return nullptr;
    }
  }
  Serial.printf("HTTP server on port %u, core %d, max %d open sockets\n", kHttpPort, kHttpCore,
                (int)cfg.max_open_sockets);

  for (Route& r : g_routes) {
    r.slot = r.stat ? statsAdd(r.stat) : -1;
    httpd_uri_t u = {};
    u.uri = r.uri;
    u.method = HTTP_GET;
    u.handler = dispatch;
    u.user_ctx = &r;
    httpd_register_uri_handler(server, &u);
  }
  return server;
}

static void connectWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // modem sleep adds large latency jitter
  WiFi.setAutoReconnect(true);
#ifdef USE_STATIC_IP
  WiFi.config(kStaticIp, kGateway, kSubnet);
#endif
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.printf("Connecting to %s", WIFI_SSID);
  while (WiFi.status() != WL_CONNECTED) {
    if (millis() > kWifiDownMs) ESP.restart();  // never connected: start over
    delay(250);
    Serial.print('.');
  }
  esp_wifi_set_ps(WIFI_PS_NONE);
  Serial.printf("\nConnected. IP %s, RSSI %d dBm, channel %d\n", WiFi.localIP().toString().c_str(),
                WiFi.RSSI(), WiFi.channel());
}

void setup() {
  Serial.begin(115200);
  delay(1500);  // give USB CDC time to enumerate
  Serial.printf("\nWelp node %s booting\n", NODE_ID);

  for (int i = 0; i < 256; i++) g_burn_buf[i] = (uint8_t)(i * 31 + 7);

  statsInit();
  connectWifi();
#ifdef IS_FRONTEND
  const bool ready = frontendInit();
  Serial.println("F1 mode: this board is the frontend");
#else
  const bool ready = true;
#endif
  if (!ready || !startServer()) {
    Serial.println("Server failed to start; rebooting in 5 s");
    delay(5000);
    ESP.restart();
  }
  // Freeze watchdog: restarts the board if loop() hasn't run for 2 min (long, so overload can't trip it).
  const esp_task_wdt_config_t wdt = {.timeout_ms = 120000, .idle_core_mask = 1 << 0, .trigger_panic = true};
  esp_task_wdt_reconfigure(&wdt);
  esp_task_wdt_add(nullptr);
  Serial.println("Ready. Leave the board idle for ~5 s so CPU-util calibration settles.");
}

void loop() {
  // The HTTP server runs in its own task. This loop only recovers an unreachable board: retry
  // Wi-Fi every 10 s while it's down, and restart after kWifiDownMs down, or after kNoClientMs
  // without a new connection (the board may wrongly believe it is still connected).
  static uint32_t wifi_ok = millis(), last_try = 0, last_client = millis(), conns = 0;
  const uint32_t now = millis();
  esp_task_wdt_reset();
  if (conns != statsConnsTotal()) conns = statsConnsTotal(), last_client = now;
  if (WiFi.status() == WL_CONNECTED) wifi_ok = now;
  if (now - wifi_ok > kWifiDownMs || now - last_client > kNoClientMs) ESP.restart();
  if (now - wifi_ok > 10000 && now - last_try > 10000) {
    Serial.println("Wi-Fi down > 10 s, reconnecting");
    WiFi.reconnect();
    last_try = now;
  }
#ifdef IS_FRONTEND
  static uint32_t last_ping = 0;
  if (WiFi.status() == WL_CONNECTED && now - last_ping > kKeepAliveMs) {
    last_ping = now;
    frontendKeepAlive();
  }
#endif
  delay(1000);
}
