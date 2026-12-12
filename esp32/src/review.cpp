// Review service: one review per (restaurant, user) pair (services/review.go).
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "http_util.h"
#include "welp.h"

struct Review {
  char restaurant[64];
  char user[48];
  char text[128];
  int32_t rating;
};
static Review g_reviews[kMaxReviews];
static int g_count = 0;  // entries are never deleted, so [0, g_count) are in use

static Review* findReview(const char* restaurant, const char* user, bool create) {
  for (int i = 0; i < g_count; i++)
    if (strcmp(g_reviews[i].restaurant, restaurant) == 0 && strcmp(g_reviews[i].user, user) == 0)
      return &g_reviews[i];
  if (!create || g_count == kMaxReviews) return nullptr;
  Review* r = &g_reviews[g_count++];
  strlcpy(r->restaurant, restaurant, sizeof(r->restaurant));
  strlcpy(r->user, user, sizeof(r->user));
  return r;
}

// Writes one review as a JSON object (GetReviewResponse) into out.
static int reviewJson(const Review& r, char* out, size_t len) {
  char eu[2 * sizeof(r.user)], er[2 * sizeof(r.restaurant)], et[2 * sizeof(r.text)];
  jsonEscape(r.user, eu, sizeof(eu));
  jsonEscape(r.restaurant, er, sizeof(er));
  jsonEscape(r.text, et, sizeof(et));
  return snprintf(out, len,
                  "{\"user_name\":\"%s\",\"restaurant_name\":\"%s\",\"review\":\"%s\",\"rating\":%ld}",
                  eu, er, et, (long)r.rating);
}

int postReview(httpd_req_t* req) {
  char q[kQueryMax], restaurant[64], user[48], text[128];
  int32_t rating;
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", restaurant, sizeof(restaurant)) ||
      !getParam(q, "user_name", user, sizeof(user)) ||
      !getParam(q, "review", text, sizeof(text)) || !getInt(q, "rating", &rating))
    return sendMalformed(req);

  Review* r = findReview(restaurant, user, true);
  if (!r) return sendError(req, 500, "table full");
  strlcpy(r->text, text, sizeof(r->text));
  r->rating = rating;
  return sendJson(req, "{\"status\":true}\n");
}

int getReview(httpd_req_t* req) {
  char q[kQueryMax], restaurant[64], user[48];
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", restaurant, sizeof(restaurant)) ||
      !getParam(q, "user_name", user, sizeof(user)))
    return sendMalformed(req);

  Review* r = findReview(restaurant, user, false);
  if (!r) return sendNotFound(req);

  char body[768];
  int n = reviewJson(*r, body, sizeof(body) - 2);
  strcpy(body + n, "\n");
  return sendJson(req, body);
}

// Returns {"reviews_map":{"<user>":{review},...}}, or {} if there are none.
int searchReviews(httpd_req_t* req) {
  char q[kQueryMax], restaurant[64];
  readQuery(req, q, sizeof(q));
  if (!getParam(q, "restaurant_name", restaurant, sizeof(restaurant))) return sendMalformed(req);

  static char body[2048];  // static: httpd is single-threaded, keeps the stack small
  char item[768], eu[2 * sizeof(Review::user)];
  int n = 0, found = 0;
  for (int i = 0; i < g_count; i++) {
    const Review& r = g_reviews[i];
    if (strcmp(r.restaurant, restaurant) != 0) continue;
    jsonEscape(r.user, eu, sizeof(eu));
    reviewJson(r, item, sizeof(item));
    int need = snprintf(nullptr, 0, "%s\"%s\":%s", found ? "," : "", eu, item);
    if (n + need + 8 > (int)sizeof(body)) break;  // out of room: return what fits
    if (!found) n += snprintf(body, sizeof(body), "{\"reviews_map\":{");
    n += snprintf(body + n, sizeof(body) - n, "%s\"%s\":%s", found ? "," : "", eu, item);
    found++;
  }
  if (!found) return sendJson(req, "{}\n");
  snprintf(body + n, sizeof(body) - n, "}}\n");
  return sendJson(req, body);
}
