// Measurement: per-endpoint service time, CPU utilization, heap, RSSI and
// connection counts, reported by /stats. Overhead is ~1-2 us per request.
#pragma once
#include <esp_http_server.h>
#include <stdint.h>

// Registers the idle hooks and starts the CPU-utilization monitor task.
void statsInit();
// Returns the counter slot for an endpoint name (routes sharing a name share a slot).
int statsAdd(const char* name);
void statsRecord(int slot, int64_t start_us, bool ok);

int statsHandler(httpd_req_t* req);       // GET /stats
int resetStatsHandler(httpd_req_t* req);  // GET /reset-stats

// Socket hooks for httpd_config_t: count connections and set TCP_NODELAY.
esp_err_t statsOnOpen(httpd_handle_t hd, int sockfd);
void statsOnClose(httpd_handle_t hd, int sockfd);
uint32_t statsConnsTotal();  // changes whenever a client connects
