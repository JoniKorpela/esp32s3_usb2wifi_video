#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <arpa/inet.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

// Set these to match your Wi-Fi network and receiving PC.
#ifndef VIDEO_WIFI_SSID
#define VIDEO_WIFI_SSID "joni"
#endif
#ifndef VIDEO_WIFI_PASSWORD
#define VIDEO_WIFI_PASSWORD "12344321"
#endif
#ifndef VIDEO_WIFI_COUNTRY_CODE
#define VIDEO_WIFI_COUNTRY_CODE "FI"
#endif
#ifndef VIDEO_DESTINATION_IP
#define VIDEO_DESTINATION_IP "10.113.173.45"
#endif
#ifndef VIDEO_UDP_PORT
#define VIDEO_UDP_PORT 5000
#endif

// Seven 188-byte MPEG-TS packets fit in one unfragmented IPv4 UDP payload.
#define VIDEO_CHUNK_SIZE (7 * 188)
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1
#define WIFI_RETRY_LIMIT 20

#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG) && CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#define STA_USB_JTAG_CONSOLE 1
#else
#define STA_USB_JTAG_CONSOLE 0
#endif

static const char *TAG = "video_sta";
static EventGroupHandle_t s_wifi_events;
static int s_retry_count;

// USB CDC takes over the native USB connection used by USB-Serial/JTAG. Keep
// the last USB startup stage in NVS so a panic/reboot is visible on the next
// boot, before TinyUSB takes over the console connection again.
static void usb_diag_set_stage(uint8_t stage)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("video_diag", NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_u8(handle, "usb_stage", stage);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not save USB diagnostic stage %u: %s",
                 stage, esp_err_to_name(err));
    }
}

static void usb_diag_report_previous_stage(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("video_diag", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not read USB diagnostic stage: %s",
                 esp_err_to_name(err));
        return;
    }

    uint8_t stage = 0;
    err = nvs_get_u8(handle, "usb_stage", &stage);
    if (err == ESP_OK && stage != 0) {
        const char *description = stage == 1 ? "installing TinyUSB driver" :
                                  stage == 2 ? "initializing CDC ACM" :
                                  stage == 3 ? "running USB-to-UDP stream" :
                                               "unknown USB stage";
        ESP_LOGE(TAG, "Previous boot reset during USB stage %u (%s)",
                 stage, description);
    } else if (err != ESP_ERR_NVS_NOT_FOUND && err != ESP_OK) {
        ESP_LOGW(TAG, "Could not read USB diagnostic stage: %s",
                 esp_err_to_name(err));
    }

    esp_err_t clear_err = nvs_erase_key(handle, "usb_stage");
    if (clear_err == ESP_OK) {
        clear_err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (clear_err != ESP_OK && clear_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "Could not clear USB diagnostic stage: %s",
                 esp_err_to_name(clear_err));
    }
}

static const char *wifi_disconnect_reason_name(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return "target AP not found";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
        return "no AP with compatible security";
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        return "AP security below configured threshold";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return "AP signal below configured threshold";
    case WIFI_REASON_AUTH_FAIL:
        return "AP rejected authentication";
    case WIFI_REASON_AUTH_EXPIRE:
        return "authentication timed out";
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "WPA handshake timed out";
    default:
        return "other/disconnected by AP";
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                              int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Wi-Fi started; connecting to '%s'", VIDEO_WIFI_SSID);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *disconnect = event_data;
        if (s_retry_count++ < WIFI_RETRY_LIMIT) {
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        }
        ESP_LOGW(TAG, "Disconnected: reason=%u (%s), SSID='%.*s'; reconnecting",
                 disconnect->reason,
                 wifi_disconnect_reason_name(disconnect->reason),
                 disconnect->ssid_len, (const char *)disconnect->ssid);
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = event_data;
        ESP_LOGI(TAG, "Connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_count = 0;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    ESP_LOGI(TAG, "Initializing Wi-Fi station");
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_config));
    ESP_ERROR_CHECK(esp_wifi_set_country_code(VIDEO_WIFI_COUNTRY_CODE, true));
    ESP_LOGI(TAG, "Wi-Fi country set to %s", VIDEO_WIFI_COUNTRY_CODE);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               wifi_event_handler, NULL));

    wifi_config_t wifi_config = {0};
    strlcpy((char *)wifi_config.sta.ssid, VIDEO_WIFI_SSID,
            sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, VIDEO_WIFI_PASSWORD,
            sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(s_wifi_events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Wi-Fi driver started; waiting for AP connection");

    EventBits_t bits = xEventGroupWaitBits(s_wifi_events,
                                            WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                            pdFALSE, pdFALSE, portMAX_DELAY);
    if (bits & WIFI_FAIL_BIT) {
        ESP_LOGE(TAG, "Could not connect to AP; restarting connection attempts");
        s_retry_count = 0;
        esp_wifi_connect();
        xEventGroupClearBits(s_wifi_events, WIFI_FAIL_BIT);
        xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE,
                            portMAX_DELAY);
    }
}

#if !STA_USB_JTAG_CONSOLE
static void init_usb_input(void)
{
    const tinyusb_config_t tusb_config = TINYUSB_DEFAULT_CONFIG();
    usb_diag_set_stage(1);
    ESP_ERROR_CHECK(tinyusb_driver_install(&tusb_config));

    const tinyusb_config_cdcacm_t cdc_config = {
        .cdc_port = TINYUSB_CDC_ACM_0,
    };
    usb_diag_set_stage(2);
    ESP_ERROR_CHECK(tinyusb_cdcacm_init(&cdc_config));
    usb_diag_set_stage(3);
    ESP_LOGI(TAG, "USB CDC ready; waiting for MPEG-TS bytes");
}

static void stream_usb_to_udp(void)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "UDP socket creation failed: errno=%d", errno);
        return;
    }

    struct sockaddr_in destination = {
        .sin_family = AF_INET,
        .sin_port = htons(VIDEO_UDP_PORT),
    };
    destination.sin_addr.s_addr = inet_addr(VIDEO_DESTINATION_IP);

    uint8_t cdc_buffer[4096];
    uint8_t packet[VIDEO_CHUNK_SIZE];
    size_t packet_length = 0;
    int64_t last_data_us = esp_timer_get_time();
    uint64_t total_sent = 0;
    for (;;) {
        size_t bytes_read = 0;
        esp_err_t read_err = tinyusb_cdcacm_read(TINYUSB_CDC_ACM_0,
                                                 cdc_buffer, sizeof(cdc_buffer),
                                                 &bytes_read);
        if (read_err != ESP_OK) {
            ESP_LOGE(TAG, "USB CDC read failed: %s", esp_err_to_name(read_err));
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (bytes_read == 0) {
            // Flush complete MPEG-TS packets left at end-of-file, while keeping
            // each UDP datagram aligned to the 188-byte TS packet size.
            if (packet_length > 0 && esp_timer_get_time() - last_data_us >= 20000) {
                size_t aligned_length = packet_length - (packet_length % 188);
                if (aligned_length > 0) {
                    int sent = sendto(sock, packet, aligned_length, 0,
                                      (struct sockaddr *)&destination, sizeof(destination));
                    if (sent < 0) {
                        ESP_LOGW(TAG, "UDP send failed: errno=%d", errno);
                    } else {
                        total_sent += sent;
                    }
                    packet_length -= aligned_length;
                    memmove(packet, packet + aligned_length, packet_length);
                }
            }
            vTaskDelay(1);
            continue;
        }

        last_data_us = esp_timer_get_time();
        size_t offset = 0;
        while (offset < bytes_read) {
            size_t space = VIDEO_CHUNK_SIZE - packet_length;
            size_t remaining = bytes_read - offset;
            size_t count = remaining < space ? remaining : space;
            memcpy(packet + packet_length, cdc_buffer + offset, count);
            packet_length += count;
            offset += count;

            if (packet_length == VIDEO_CHUNK_SIZE) {
                int sent = sendto(sock, packet, packet_length, 0,
                                  (struct sockaddr *)&destination, sizeof(destination));
                if (sent < 0) {
                    ESP_LOGW(TAG, "UDP send failed: errno=%d", errno);
                } else {
                    total_sent += sent;
                    if ((total_sent & 0xFFFFF) < VIDEO_CHUNK_SIZE) {
                        ESP_LOGI(TAG, "Sent %llu video bytes",
                                 (unsigned long long)total_sent);
                    }
                }
                packet_length = 0;
            }
        }
    }
}
#endif // !STA_USB_JTAG_CONSOLE

void app_main(void)
{
    ESP_LOGI(TAG, "STA application started");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    } else {
        ESP_ERROR_CHECK(err);
    }
    ESP_LOGI(TAG, "NVS initialized");
    usb_diag_report_previous_stage();

    wifi_init_sta();
#if STA_USB_JTAG_CONSOLE
    ESP_LOGI(TAG, "Wi-Fi debug build: USB-Serial/JTAG console enabled; video CDC paused");
#else
    init_usb_input();
    stream_usb_to_udp();
#endif
}
