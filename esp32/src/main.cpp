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
// static_site (lab static files).

#include <Arduino.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <esp_timer.h>
#include <esp_wifi.h>

#include "config.h"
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

static int cpuHandler(httpd_req_t* req) {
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
struct Route {
  const char* uri;
  int (*fn)(httpd_req_t*);
  const char* stat;
  int slot;  // filled in by startServer()
};

static Route g_routes[] = {
    {"/", serveIndex, "root"},
    {"/index.html", serveIndex, "root"},
    {"/styles.css", serveCss, "static"},
    {"/script.js", serveJs, "static"},
    {"/get-detail", getDetail, "get_detail"},
    {"/post-detail", postDetail, "post_detail"},
    {"/get-review", getReview, "get_review"},
    {"/post-review", postReview, "post_review"},
    {"/search-reviews", searchReviews, "search_reviews"},
    {"/get-reservation", getReservation, "get_reservation"},
    {"/make-reservation", makeReservation, "make_reservation"},
    {"/most-popular", mostPopular, "most_popular"},
    {"/ping", pingHandler, "ping"},
    {"/cpu", cpuHandler, "cpu"},
    {"/stats", statsHandler, nullptr},
    {"/reset-stats", resetStatsHandler, nullptr},
    {"/reboot", rebootHandler, nullptr},
};
static const int kNumRoutes = sizeof(g_routes) / sizeof(g_routes[0]);

static esp_err_t dispatch(httpd_req_t* req) {
  const Route* r = (const Route*)req->user_ctx;
  int64_t t0 = esp_timer_get_time();
  int status = r->fn(req);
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
  if (!startServer()) {
    Serial.println("Server failed to start; rebooting in 5 s");
    delay(5000);
    ESP.restart();
  }
  Serial.println("Ready. Leave the board idle for ~5 s so CPU-util calibration settles.");
}

void loop() {
  // The HTTP server runs in its own task. This loop only backs up Wi-Fi
  // auto-reconnect, which can give up after some disconnect reasons.
  static uint32_t down_since = 0;
  if (WiFi.status() == WL_CONNECTED) {
    down_since = 0;
  } else if (down_since == 0) {
    down_since = millis();
  } else if (millis() - down_since > 10000) {
    Serial.println("Wi-Fi down > 10 s, reconnecting");
    WiFi.reconnect();
    down_since = millis();
  }
  delay(1000);
}
