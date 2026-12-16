// F1 mode: this board is the Lab 2 frontend and forwards requests to backend boards
// (config.h: F1_MODE). Only compiled in on the frontend board.
#pragma once
#include "config.h"

#ifdef IS_FRONTEND
#include <esp_http_server.h>
#include <stddef.h>
#include <stdint.h>

// Starts the forwarding workers. Call before the HTTP server starts.
bool frontendInit();
// Hands the request to a worker and returns 0 at once; the worker sends the reply and records
// `slot`'s time (since start_us, so it includes the backend). `node` is a backend board, or
// kAnyNode for the least busy one. If it can't be handed over, sends a 500 and returns that.
int forward(httpd_req_t* req, int node, int slot, int64_t start_us);
// Contacts every backend once, from loop(), so the hotspot doesn't disconnect idle boards.
void frontendKeepAlive();

// For /stats: appends ,"backends":{...}; returns the length like snprintf.
int frontendStats(char* out, size_t len);
void frontendResetStats();
#endif
