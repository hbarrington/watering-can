#include "mdns_setup.h"

#include "esp_log.h"
#include "mdns.h"
#include "sdkconfig.h"

static const char *TAG = "mdns_setup";

esp_err_t mdns_setup_start(esp_netif_t *netif)
{
    if (netif) {
        esp_err_t hn_err = esp_netif_set_hostname(netif, CONFIG_WC_MDNS_HOSTNAME);
        if (hn_err != ESP_OK) {
            // Not fatal -- DHCP already ran with whatever default hostname
            // the netif driver picked; this just means the configured name
            // won't take effect on this interface until the next DHCP
            // renewal (or a reboot).
            ESP_LOGW(TAG, "esp_netif_set_hostname failed: %s", esp_err_to_name(hn_err));
        }
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = mdns_hostname_set(CONFIG_WC_MDNS_HOSTNAME);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_hostname_set failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "mDNS responder up as \"%s.local\"", CONFIG_WC_MDNS_HOSTNAME);
    return ESP_OK;
}
