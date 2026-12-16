// Per-board configuration and size limits. Edit NODE_ID (and the static IP)
// for each ESP before flashing.
#pragma once
#include <IPAddress.h>

#include "secrets.h"  // WIFI_SSID / WIFI_PASS (gitignored; copy secrets.example.h)
#define NODE_NUM 1  // change per ESP: 1, 2, 3, ... (sets NODE_ID and the IP)

// F1 experiment: Lab 2's layout, one frontend board and three backend boards. Uncomment to turn
// it on; it only changes the board whose NODE_NUM is F1_FRONTEND_NODE. The backends run the normal
// firmware, so they need no reflash.
// #define F1_MODE
#define F1_FRONTEND_NODE 1
#if defined(F1_MODE) && NODE_NUM == F1_FRONTEND_NODE
#define IS_FRONTEND
#endif

#define STR_(x) #x
#define STR(x) STR_(x)
#define NODE_ID STR(NODE_NUM)  // "1", "2", ... used in X-Node and /stats

// Static IP: node N -> 192.168.137.(100 + N). Windows' hotspot can't reserve
// addresses, so this keeps each board's IP (and its port forward) fixed.
#define USE_STATIC_IP
#ifdef USE_STATIC_IP
static const IPAddress kStaticIp(192, 168, 137, 100 + NODE_NUM);
static const IPAddress kGateway(192, 168, 137, 1);
static const IPAddress kSubnet(255, 255, 255, 0);
#endif

static const uint16_t kHttpPort = 80;
static const int kHttpCore = 1;  // Wi-Fi/lwIP run mostly on core 0
#ifdef IS_FRONTEND
// lwIP has 16 sockets: 3 for the HTTP server itself, 6 clients, 6 to backends, 1 for keep-alive.
static const int kMaxOpenSockets = 6;
static const int kMaxUpstream = 6;  // requests in flight to backends (2 per board for /cpu)
#else
static const int kMaxOpenSockets = 10;  // falls back to 7 if lwIP has fewer sockets
#endif
static const uint32_t kMaxCpuIters = 20000;
static const uint32_t kWifiDownMs = 60000;           // restart after this long without Wi-Fi
static const uint32_t kNoClientMs = 30 * 60 * 1000;  // ... or without any new client connection

// F1: which board runs each Lab 2 service. /cpu goes to the least busy of kBackends.
static const int kDetailNode = 2;
static const int kReviewNode = 3;
static const int kReservationNode = 4;
static const int kBackends[] = {kDetailNode, kReviewNode, kReservationNode};
static const int kAnyNode = -1;
static const int kConnectTimeoutS = 2;
static const int kBackendTimeoutS = 5;       // same as the HTTP server's own timeouts
static const uint32_t kKeepAliveMs = 20000;  // the hotspot drops boards idle for ~2 min

// In-memory tables (internal SRAM; PSRAM deliberately unused). The Lab 2
// sample data has 50 restaurants, 96 reviews and 50 reservations.
static const int kMaxDetails = 128;
static const int kMaxReviews = 128;
static const int kMaxReservations = 128;
static const int kMaxRestaurants = 64;  // popularity counters for /most-popular
