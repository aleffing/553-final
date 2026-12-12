// The Lab 2 frontend's static/ files, copied unchanged (static workload).
// script.js is the lab's unfinished stub; it is served as-is for parity.
#include "http_util.h"
#include "welp.h"

static const char kIndexHtml[] = R"WELP(<!-- index.html -->

<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width, initial-scale=1.0">
  <title>Welps</title>
  <link rel="stylesheet" href="styles.css">
</head>
<body>
  <div class="header">
    <h1>Welp </h1>
  </div>
  <div class="container">
    <h2>Submit a Request</h2>
    <form id="request-form">
      <div class="form-group">
        <label for="restaurant-name" class="label">Restaurant Name</label>
        <input type="text" id="restaurant-name" class="input" required>
      </div>
      <div class="form-group">
        <label for="user-name" class="label">User Name</label>
        <input type="text" id="user-name" class="input" required>
      </div>
      <div class="form-group">
        <label for="request-type" class="label">Request Type</label>
        <select id="request-type" class="input" required>
          <option value="get-detail">Get Detail</option>
          <option value="get-review">Get Review</option>
          <!-- Add more options as needed -->
        </select>
      </div>
      <button type="submit" class="button">Submit Request</button>
    </form>
    <h2>Response</h2>
    <pre id="response"></pre>
  </div>
  <script src="script.js"></script>
</body>
</html>
)WELP";

static const char kStylesCss[] = R"WELP(/* styles.css */

body {
    font-family: Arial, sans-serif;
    margin: 0;
    padding: 0;
    background-color: #f2f2f2;
  }

  .header {
    background-color: #333;
    color: white;
    padding: 1em;
    text-align: center;
  }

  .container {
    max-width: 800px;
    margin: 0 auto;
    padding: 2em;
    background-color: white;
    border-radius: 5px;
    box-shadow: 0 2px 5px rgba(0, 0, 0, 0.1);
  }

  .form-group {
    margin-bottom: 1em
  )WELP";

static const char kScriptJs[] = R"WELP(// Fetch and display restaurant details
async function fetchRestaurantDetails() {
    const response = await fetch('/get-detail?restaurant_name=YourRestaurantName');
    const restaurant = await response.json();

    const restaurantDetailsDiv = document.getElementById('restaurant-details');
    // Build HTML content and update restaurantDetailsDiv
}

// Fetch and display reviews
async function fetchReviews() {
    const response = await fetch('/get-review?restaurant_name=YourRestaurantName');
    const reviews = await response.json();

    const reviewsDiv = document.getElementById('reviews');
    // Build HTML content and update reviewsDiv
}

// Make a reservation
async function makeReservation() {
    const reservationForm = document.getElementById('reservation-form');
    const userName = reservationForm.querySelector('#user-name').value;
    const restaurantName = reservationForm.querySelector('#restaurant-name').value;
    const year = reservationForm.querySelector('#year').value;
    const month = reservationForm.querySelector('#month').value;
    const day = reservationForm.querySelector('#day').value;

    const response = await fetch(`/make-reservation?user_name=${userName}&restaurant_name=${restaurantName}&year=${year}&month=${month}&day=${day}`, { method: 'POST' });
    const reservationResponse = await response.json();

    // Display reservation response message to the user
}

// Add event listeners
document.addEventListener('DOMContentLoaded', () => {
    fetchRestaurantDetails();
    fetchReviews();

    const reservationForm = document.getElementById('reservation-form');
    reservationForm.addEventListener('submit', (event) => {
        event.preventDefault();
        makeReservation();
    });
});
)WELP";

// Content types match what Go's http.FileServer sends for these files.
int serveIndex(httpd_req_t* req) {
  return sendBody(req, 200, "text/html; charset=utf-8", kIndexHtml, sizeof(kIndexHtml) - 1);
}
int serveCss(httpd_req_t* req) {
  return sendBody(req, 200, "text/css; charset=utf-8", kStylesCss, sizeof(kStylesCss) - 1);
}
int serveJs(httpd_req_t* req) {
  return sendBody(req, 200, "text/javascript; charset=utf-8", kScriptJs, sizeof(kScriptJs) - 1);
}
