#include "stats.h"

#include <Arduino.h>
#include <WiFi.h>
#include <esp_freertos_hooks.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <lwip/sockets.h>
#include <unistd.h>

#include "config.h"
#include "http_util.h"

struct EpStats {
  uint32_t count;
  uint32_t errors;
  uint64_t total_us;  // sum of service times
  uint32_t max_us;
};

// Only the HTTP server task touches these (esp_http_server is single-threaded),
// so they need no lock.
static const int kMaxSlots = 16;
static const char* g_names[kMaxSlots];
static EpStats g_ep[kMaxSlots];
static int g_slots = 0;
static uint32_t g_conns_open = 0;
static uint32_t g_conns_total = 0;
static int64_t g_stats_since_us = 0;

// CPU utilization estimate: each core's idle hook increments a counter while the
// core is idle. The highest rate seen in a 1 s window is taken as "100 % idle".
// Let the board sit idle for a few seconds after boot so the baseline is right.
static volatile uint32_t g_idle_count[2] = {0, 0};
static volatile float g_cpu_util[2] = {0, 0};
static uint32_t g_idle_max_rate[2] = {1, 1};

static bool idleHookCore0() {
  g_idle_count[0]++;
  return false;
}
static bool idleHookCore1() {
  g_idle_count[1]++;
  return false;
}

static void monitorTask(void*) {
  uint32_t last[2] = {g_idle_count[0], g_idle_count[1]};
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    for (int c = 0; c < 2; c++) {
      uint32_t now = g_idle_count[c];
      uint32_t rate = now - last[c];
      last[c] = now;
      if (rate > g_idle_max_rate[c]) g_idle_max_rate[c] = rate;
      g_cpu_util[c] = 1.0f - (float)rate / (float)g_idle_max_rate[c];
    }
  }
}

void statsInit() {
  esp_register_freertos_idle_hook_for_cpu(idleHookCore0, 0);
  esp_register_freertos_idle_hook_for_cpu(idleHookCore1, 1);
  xTaskCreatePinnedToCore(monitorTask, "monitor", 3072, nullptr, 1, nullptr, 0);
  g_stats_since_us = esp_timer_get_time();
}

int statsAdd(const char* name) {
  for (int i = 0; i < g_slots; i++)
    if (strcmp(g_names[i], name) == 0) return i;
  if (g_slots == kMaxSlots) return -1;
  g_names[g_slots] = name;
  return g_slots++;
}

void statsRecord(int slot, int64_t start_us, bool ok) {
  if (slot < 0) return;
  uint32_t dt = (uint32_t)(esp_timer_get_time() - start_us);
  EpStats& s = g_ep[slot];
  s.count++;
  if (!ok) s.errors++;
  s.total_us += dt;
  if (dt > s.max_us) s.max_us = dt;
}

int statsHandler(httpd_req_t* req) {
  static char body[3072];  // static: httpd is single-threaded, keeps the stack small
  int n = 0;
  float window_s = (esp_timer_get_time() - g_stats_since_us) / 1e6f;

  n += snprintf(body + n, sizeof(body) - n,
                "{\"node\":\"%s\",\"uptime_s\":%.1f,\"window_s\":%.1f,"
                "\"cpu_util\":[%.3f,%.3f],\"idle_max_rate\":[%lu,%lu],"
                "\"heap_free\":%lu,\"heap_min_free\":%lu,\"heap_largest_block\":%lu,"
                "\"rssi_dbm\":%d,\"conns_open\":%lu,\"conns_total\":%lu,\"endpoints\":{",
                NODE_ID, esp_timer_get_time() / 1e6, window_s, g_cpu_util[0], g_cpu_util[1],
                (unsigned long)g_idle_max_rate[0], (unsigned long)g_idle_max_rate[1],
                (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                (unsigned long)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                (unsigned long)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL), WiFi.RSSI(),
                (unsigned long)g_conns_open, (unsigned long)g_conns_total);

  for (int i = 0; i < g_slots; i++) {
    const EpStats& s = g_ep[i];
    double mean_us = s.count ? (double)s.total_us / s.count : 0.0;
    n += snprintf(body + n, sizeof(body) - n,
                  "%s\"%s\":{\"count\":%lu,\"errors\":%lu,\"mean_service_us\":%.1f,"
                  "\"max_service_us\":%lu}",
                  i ? "," : "", g_names[i], (unsigned long)s.count, (unsigned long)s.errors,
                  mean_us, (unsigned long)s.max_us);
  }
  snprintf(body + n, sizeof(body) - n, "}}\n");
  return sendJson(req, body);
}

int resetStatsHandler(httpd_req_t* req) {
  memset(g_ep, 0, sizeof(g_ep));
  g_conns_total = g_conns_open;
  g_stats_since_us = esp_timer_get_time();
  return sendJson(req, "{\"status\":true}\n");
}

esp_err_t statsOnOpen(httpd_handle_t, int sockfd) {
  // esp_http_server writes headers and body in separate send() calls. With
  // Nagle's algorithm on, the body can wait for the client's delayed ACK,
  // adding tens of milliseconds. Disable Nagle on every connection.
  int one = 1;
  setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  g_conns_open++;
  g_conns_total++;
  return ESP_OK;
}

void statsOnClose(httpd_handle_t, int sockfd) {
  if (g_conns_open) g_conns_open--;
  close(sockfd);  // required when a custom close_fn is set
}
