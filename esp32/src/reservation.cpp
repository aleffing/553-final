// Reservation service: one reservation per (restaurant, user) pair, plus a
// per-restaurant popularity counter for /most-popular (services/reservation.go).
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "http_util.h"
#include "welp.h"

struct Reservation {
  char restaurant[64];
  char user[48];
  int32_t year, month, day;
};
struct Popularity {
  char restaurant[64];
  int32_t count;
};
// Entries are never deleted, so [0, count) of each table are in use.
static Reservation g_resv[kMaxReservations];
static int g_resv_count = 0;
static Popularity g_pop[kMaxRestaurants];
static int g_pop_count = 0;

static Reservation* findReservation(const char* restaurant, const char* user, bool create) {
  for (int i = 0; i < g_resv_count; i++)
    if (strcmp(g_resv[i].restaurant, restaurant) == 0 && strcmp(g_resv[i].user, user) == 0)
      return &g_resv[i];
  if (!create || g_resv_count == kMaxReservations) return nullptr;
  Reservation* r = &g_resv[g_resv_count++];
  strlcpy(r->restaurant, restaurant, sizeof(r->restaurant));
  strlcpy(r->user, user, sizeof(r->user));
  return r;
}

static Popularity* findPopularity(const char* restaurant) {
  for (int i = 0; i < g_pop_count; i++)
    if (strcmp(g_pop[i].restaurant, restaurant) == 0) return &g_pop[i];
  if (g_pop_count == kMaxRestaurants) return nullptr;
  Popularity* p = &g_pop[g_pop_count++];
  strlcpy(p->restaurant, restaurant, sizeof(p->restaurant));
  p->count = 0;
  return p;
}

int makeReservation(httpd_req_t* req) {
  char q[kQueryMax], restaurant[64], user[48];
  int32_t year, month, day;
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", restaurant, sizeof(restaurant)) ||
      !getParam(q, "user_name", user, sizeof(user)) || !getInt(q, "year", &year) ||
      !getInt(q, "month", &month) || !getInt(q, "day", &day))
    return sendMalformed(req);

  Popularity* p = findPopularity(restaurant);
  Reservation* r = findReservation(restaurant, user, true);
  if (!p || !r) return sendError(req, 500, "table full");
  p->count++;  // every reservation counts, as in the lab
  r->year = year;
  r->month = month;
  r->day = day;
  return sendJson(req, "{\"status\":true}\n");
}

int getReservation(httpd_req_t* req) {
  char q[kQueryMax], restaurant[64], user[48];
  readQuery(req, q, sizeof(q));
  // Both are required, as in the lab. Note: the lab workloads send only
  // user_name, so they get 400 here exactly as they do on Lab 2.
  if (!getParam(q, "restaurant_name", restaurant, sizeof(restaurant)) ||
      !getParam(q, "user_name", user, sizeof(user)))
    return sendMalformed(req);

  Reservation* r = findReservation(restaurant, user, false);
  if (!r) return sendNotFound(req);

  char eu[2 * sizeof(r->user)], er[2 * sizeof(r->restaurant)], body[384];
  jsonEscape(r->user, eu, sizeof(eu));
  jsonEscape(r->restaurant, er, sizeof(er));
  snprintf(body, sizeof(body),
           "{\"user_name\":\"%s\",\"restaurant_name\":\"%s\","
           "\"time\":{\"year\":%ld,\"month\":%ld,\"day\":%ld}}\n",
           eu, er, (long)r->year, (long)r->month, (long)r->day);
  return sendJson(req, body);
}

// Returns {"topK_restaurants":[...]} by reservation count (ties keep insertion
// order), or {} if there are none.
int mostPopular(httpd_req_t* req) {
  char q[kQueryMax];
  int32_t topk;
  readQuery(req, q, sizeof(q));
  if (!getInt(q, "topk", &topk)) return sendMalformed(req);

  // Stable insertion sort of indices by count, descending.
  int idx[kMaxRestaurants];
  for (int i = 0; i < g_pop_count; i++) {
    int j = i;
    while (j > 0 && g_pop[idx[j - 1]].count < g_pop[i].count) {
      idx[j] = idx[j - 1];
      j--;
    }
    idx[j] = i;
  }

  int k = topk < g_pop_count ? topk : g_pop_count;
  if (k <= 0) return sendJson(req, "{}\n");

  static char body[2048];  // static: httpd is single-threaded, keeps the stack small
  char er[2 * sizeof(Popularity::restaurant)];
  int n = snprintf(body, sizeof(body), "{\"topK_restaurants\":[");
  for (int i = 0; i < k; i++) {
    jsonEscape(g_pop[idx[i]].restaurant, er, sizeof(er));
    if (n + (int)strlen(er) + 8 > (int)sizeof(body)) break;  // out of room: return what fits
    n += snprintf(body + n, sizeof(body) - n, "%s\"%s\"", i ? "," : "", er);
  }
  snprintf(body + n, sizeof(body) - n, "]}\n");
  return sendJson(req, body);
}
