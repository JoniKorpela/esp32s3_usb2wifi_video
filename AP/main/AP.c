#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#ifndef VIDEO_WIFI_SSID
#define VIDEO_WIFI_SSID "VideoRelay"
#endif
#ifndef VIDEO_WIFI_PASSWORD
#define VIDEO_WIFI_PASSWORD "video1234"
#endif
#ifndef VIDEO_UDP_PORT
#define VIDEO_UDP_PORT 5000
#endif

#define VIDEO_CHUNK_SIZE 1200
#define VIDEO_HEADER_SIZE 8

static const char *TAG = "video_ap";

static void wifi_init_ap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));

    wifi_config_t wifi_config = {0};
    strlcpy((char *)wifi_config.ap.ssid, VIDEO_WIFI_SSID,
            sizeof(wifi_config.ap.ssid));
    strlcpy((char *)wifi_config.ap.password, VIDEO_WIFI_PASSWORD,
            sizeof(wifi_config.ap.password));
    wifi_config.ap.ssid_len = strlen(VIDEO_WIFI_SSID);
    wifi_config.ap.channel = 1;
    wifi_config.ap.max_connection = 1;
    wifi_config.ap.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Access point '%s' started; UDP port %d",
             VIDEO_WIFI_SSID, VIDEO_UDP_PORT);
}

static void receive_udp_video(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "UDP socket creation failed: errno=%d", errno);
        vTaskDelete(NULL);
        return;
    }

    struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(VIDEO_UDP_PORT),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(sock, (struct sockaddr *)&local, sizeof(local)) < 0) {
        ESP_LOGE(TAG, "UDP bind failed: errno=%d", errno);
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    uint8_t packet[VIDEO_HEADER_SIZE + VIDEO_CHUNK_SIZE];
    uint32_t expected_sequence = 0;
    uint64_t total_bytes = 0;
    for (;;) {
        int received = recvfrom(sock, packet, sizeof(packet), 0, NULL, NULL);
        if (received < VIDEO_HEADER_SIZE || packet[0] != 'V' || packet[1] != '1') {
            continue;
        }

        uint32_t sequence = (uint32_t)packet[2]
                          | ((uint32_t)packet[3] << 8)
                          | ((uint32_t)packet[4] << 16)
                          | ((uint32_t)packet[5] << 24);
        uint16_t payload_length = (uint16_t)packet[6]
                                | ((uint16_t)packet[7] << 8);
        if (payload_length == 0 || payload_length > VIDEO_CHUNK_SIZE
            || received != VIDEO_HEADER_SIZE + payload_length) {
            ESP_LOGW(TAG, "Malformed video datagram (%d bytes)", received);
            continue;
        }

        if (sequence != expected_sequence) {
            ESP_LOGW(TAG, "UDP loss/reorder: expected %lu, got %lu",
                     (unsigned long)expected_sequence, (unsigned long)sequence);
        }
        expected_sequence = sequence + 1;

        total_bytes += payload_length;
        if ((total_bytes & 0xFFFFF) < payload_length) {
            ESP_LOGI(TAG, "Received %llu video bytes",
                     (unsigned long long)total_bytes);
        }
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(err);
    }

    wifi_init_ap();
    xTaskCreate(receive_udp_video, "udp_video_rx", 4096, NULL, 5, NULL);
}
