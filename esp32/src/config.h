// Per-board configuration and size limits. Edit NODE_ID (and the static IP)
// for each ESP before flashing.
#pragma once
#include <IPAddress.h>

#include "secrets.h"  // WIFI_SSID / WIFI_PASS (gitignored; copy secrets.example.h)
#define NODE_NUM 1  // change per ESP: 1, 2, 3, ... (sets NODE_ID and the IP)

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
static const int kHttpCore = 1;         // Wi-Fi/lwIP run mostly on core 0
static const int kMaxOpenSockets = 10;  // falls back to 7 if lwIP has fewer sockets
static const uint32_t kMaxCpuIters = 20000;

// In-memory tables (internal SRAM; PSRAM deliberately unused). The Lab 2
// sample data has 50 restaurants, 96 reviews and 50 reservations.
static const int kMaxDetails = 128;
static const int kMaxReviews = 128;
static const int kMaxReservations = 128;
static const int kMaxRestaurants = 64;  // popularity counters for /most-popular
