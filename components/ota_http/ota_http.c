#include "ota_http.h"

#include <sys/param.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ota_http";

#define OTA_RECV_BUF_SIZE 1024

static void (*s_before_restart)(void) = NULL;

void ota_http_set_before_restart(void (*cb)(void))
{
    s_before_restart = cb;
}

const char *ota_http_running_partition_label(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running ? running->label : "unknown";
}

esp_err_t ota_http_post_handler(httpd_req_t *req)
{
    if (req->content_len <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing firmware body");
        return ESP_FAIL;
    }

    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (!update_partition) {
        ESP_LOGE(TAG, "No OTA update partition available -- was CONFIG_PARTITION_TABLE_TWO_OTA actually flashed?");
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    if ((size_t)req->content_len > update_partition->size) {
        ESP_LOGE(TAG, "OTA image (%d bytes) too large for partition %s (%u bytes)",
                 req->content_len, update_partition->label, (unsigned)update_partition->size);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Firmware image too large for OTA partition");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA starting: %d bytes -> partition %s", req->content_len, update_partition->label);

    esp_ota_handle_t ota_handle;
    esp_err_t err = esp_ota_begin(update_partition, req->content_len, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    // Static rather than on the stack: the httpd task's default stack is
    // only 4KB, and only one OTA can be in flight anyway (esp_http_server
    // runs handlers serially on a single task).
    static char buf[OTA_RECV_BUF_SIZE];
    int remaining = req->content_len;
    while (remaining > 0) {
        int recv_len = httpd_req_recv(req, buf, MIN(remaining, (int)sizeof(buf)));
        if (recv_len <= 0) {
            if (recv_len == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            ESP_LOGE(TAG, "OTA recv failed (%d), aborting", recv_len);
            esp_ota_abort(ota_handle);
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        err = esp_ota_write(ota_handle, buf, recv_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        remaining -= recv_len;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        // esp_ota_end() is what actually validates the image (size/SHA256/
        // magic byte) -- a failure here usually means a corrupt or
        // non-firmware body, not a transport error.
        ESP_LOGE(TAG, "esp_ota_end failed (bad image?): %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware image");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA complete, rebooting into %s", update_partition->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");

    // Give the response a moment to actually flush over the socket before
    // esp_restart() cuts everything off.
    vTaskDelay(pdMS_TO_TICKS(500));
    if (s_before_restart) {
        s_before_restart();
    }
    esp_restart();
    return ESP_OK; // unreachable
}
