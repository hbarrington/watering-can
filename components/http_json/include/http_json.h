#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "esp_http_server.h"

// Serializes `root` to compact JSON, sends it as the response body with
// Content-Type: application/json, and frees `root` -- callers must not
// touch `root` again after this call, success or failure.
esp_err_t http_json_send(httpd_req_t *req, cJSON *root);

// Reads the whole request body into `buf` (NUL-terminated on success).
// Returns ESP_ERR_INVALID_SIZE if the body is missing or too large for
// buf_len -- callers should treat that as a 400 to the client, not retry
// or silently truncate.
esp_err_t http_json_read_body(httpd_req_t *req, char *buf, size_t buf_len);
