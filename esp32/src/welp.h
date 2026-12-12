// Welp endpoints, mirroring the Lab 2 frontend (cse453-au25/services/frontend.go).
// All are GET with query parameters; each returns the HTTP status it sent.
#pragma once
#include <esp_http_server.h>

// detail.cpp
int getDetail(httpd_req_t* req);   // ?restaurant_name=
int postDetail(httpd_req_t* req);  // ?restaurant_name=&location=&style=&capacity=

// review.cpp
int getReview(httpd_req_t* req);      // ?restaurant_name=&user_name=
int postReview(httpd_req_t* req);     // ?restaurant_name=&user_name=&review=&rating=
int searchReviews(httpd_req_t* req);  // ?restaurant_name=

// reservation.cpp
int getReservation(httpd_req_t* req);   // ?restaurant_name=&user_name=
int makeReservation(httpd_req_t* req);  // ?restaurant_name=&user_name=&year=&month=&day=
int mostPopular(httpd_req_t* req);      // ?topk=

// static_site.cpp: the lab's static/ files
int serveIndex(httpd_req_t* req);
int serveCss(httpd_req_t* req);
int serveJs(httpd_req_t* req);
