#include <cstdio>
#include <cstring>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "driver/i2c_master.h"

#include <M5Unified.h>
#include <M5UnitUnified.h>
#include <M5UnitUnifiedNFC.h>

static const char* TAG = "CORE_S3_NFC";

m5::unit::UnitUnified Units;
m5::unit::UnitNFC unit_nfc;

// 書き込むサンプルデータ（16バイト = NTAG/Ultralightの4ページ分: Page 4〜7）
static const uint8_t WRITE_PAYLOAD[16] = {
    'M', '5', 'C', 'o',
    'r', 'e', 'S', '3',
    '_', 'N', 'F', 'C',
    '_', 'O', 'K', '!'
};

// 画面のステータス表示更新
static void update_screen_status(bool write_mode, const char* msg)
{
    M5.Display.fillRect(0, 36, 320, 204, TFT_BLACK);
    M5.Display.setCursor(0, 40);
    M5.Display.setTextColor(write_mode ? TFT_ORANGE : TFT_CYAN, TFT_BLACK);
    M5.Display.printf("MODE: %s (Touch to switch)\n\n", write_mode ? "WRITE" : "READ");
    M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
    M5.Display.println(msg);
}

// NFC-A タグのポーリング・選択処理（カスケードレベル 1〜3）
static bool poll_and_select_nfca(m5::nfc::a::PICC& picc)
{
    uint16_t atqa = 0;
    if (!unit_nfc.nfcaRequest(atqa) && !unit_nfc.nfcaWakeup(atqa)) {
        return false;
    }

    bool completed = false;
    for (uint8_t lv = 1; lv <= 3; ++lv) {
        if (!unit_nfc.nfcaSelectWithAnticollision(completed, picc, lv)) {
            return false;
        }
        if (completed) {
            return true;
        }
    }
    return false;
}

// MIFARE Ultralight / NTAG21x 用 1ページ(4バイト)書き込み (コマンド 0xA2)
static bool write_ultralight_page(uint8_t page, const uint8_t data[4])
{
    uint8_t tx[6] = {0xA2, page, data[0], data[1], data[2], data[3]};
    uint8_t rx[8] = {0};
    uint16_t rx_len = sizeof(rx);

    // 4ビットのACK(0x0A)を受信する
    if (!unit_nfc.nfcaTransceive(rx, rx_len, tx, sizeof(tx), 50, 1)) {
        ESP_LOGE(TAG, "Page 0x%02X transceive failed", page);
        return false;
    }
    if (rx_len >= 1 && (rx[0] & 0x0F) == 0x0A) {
        return true;
    }
    ESP_LOGE(TAG, "Page 0x%02X NACK: rx_len=%u, rx[0]=0x%02X", page, rx_len, rx[0]);
    return false;
}

// MIFARE Ultralight / NTAG21x 用 4ページ(16バイト)連続書き込み
static bool write_ultralight_16bytes(uint8_t start_page, const uint8_t data[16])
{
    for (uint8_t i = 0; i < 4; ++i) {
        if (!write_ultralight_page(start_page + i, &data[i * 4])) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5)); // EEPROM書き込み完了待ち
    }
    return true;
}

extern "C" void app_main(void)
{
    auto cfg = M5.config();
    cfg.output_power = true; // Port.A 5V出力有効化
    M5.begin(cfg);

    M5.Display.setTextSize(2);
    M5.Display.fillScreen(TFT_BLACK);
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setCursor(0, 10);
    M5.Display.println("CoreS3 ST25R3916 NFC");

    // Port.A (G2=SDA, G1=SCL, I2C_NUM_0) バス生成
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = I2C_NUM_0;
    bus_cfg.sda_io_num = GPIO_NUM_2;
    bus_cfg.scl_io_num = GPIO_NUM_1;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;

    i2c_master_bus_handle_t port_a_bus = nullptr;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &port_a_bus));

    vTaskDelay(pdMS_TO_TICKS(100));

    // 初期モードを NFC-A に設定して UnitNFC を開始
    auto nfc_cfg = unit_nfc.config();
    nfc_cfg.mode = m5::nfc::NFC::A;
    unit_nfc.config(nfc_cfg);

    if (!Units.add(unit_nfc, port_a_bus) || !Units.begin()) {
        ESP_LOGE(TAG, "UnitNFC begin() failed!");
        M5.Display.setTextColor(TFT_RED, TFT_BLACK);
        M5.Display.println("UnitNFC Init Error!");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    ESP_LOGI(TAG, "Touch & UnitNFC initialized successfully!");

    bool write_mode = false;
    bool prev_pressed = false;
    update_screen_status(write_mode, "Ready. Tap NFC-A tag...");

    while (true) {
        M5.update();
        Units.update();

        // 画面タッチで READ / WRITE モード切替
        auto t = M5.Touch.getDetail();
        bool pressed = t.isPressed();
        if (pressed && !prev_pressed) {
            write_mode = !write_mode;
            ESP_LOGI(TAG, "Touch (%d, %d) -> Mode: %s", t.x, t.y, write_mode ? "WRITE" : "READ");
            update_screen_status(write_mode, "Ready. Tap NFC-A tag...");
        }
        prev_pressed = pressed;

        // NFC-A タグのポーリングと選択
        m5::nfc::a::PICC picc{};
        if (poll_and_select_nfca(picc)) {
            std::string uid_str  = picc.uidAsString();
            std::string type_str = picc.typeAsString();
            ESP_LOGI(TAG, "Tag Detected! Type: %s | UID: %s (SAK: 0x%02X)",
                     type_str.c_str(), uid_str.c_str(), picc.sak);

            constexpr uint8_t TARGET_BLOCK = 0x04;
            bool is_ultralight_or_ntag = (picc.sak == 0x00);
            bool auth_ok = true;

            if (picc.sak == 0x08 || picc.sak == 0x18) {
                auth_ok = unit_nfc.mifareClassicAuthenticateA(picc, TARGET_BLOCK);
                if (!auth_ok) {
                    ESP_LOGE(TAG, "MIFARE Classic Auth A failed!");
                }
            }

            char display_buf[256] = {0};

            if (!auth_ok) {
                snprintf(display_buf, sizeof(display_buf),
                         "Type: %s\nUID: %s\n\nMIFARE Auth Failed!",
                         type_str.c_str(), uid_str.c_str());
            } else if (write_mode) {
                // --- 書き込み処理 (16バイト) ---
                bool write_ok = is_ultralight_or_ntag
                                    ? write_ultralight_16bytes(TARGET_BLOCK, WRITE_PAYLOAD)
                                    : unit_nfc.nfcaWriteBlock(TARGET_BLOCK, WRITE_PAYLOAD);

                if (write_ok) {
                    uint8_t verify_buf[16] = {0};
                    unit_nfc.nfcaReadBlock(verify_buf, TARGET_BLOCK);
                    ESP_LOGI(TAG, "Write & Verify OK: %.16s", verify_buf);
                    snprintf(display_buf, sizeof(display_buf),
                             "Type: %s\nUID: %s\n\nWRITE OK!\nData: %.16s",
                             type_str.c_str(), uid_str.c_str(), (const char*)verify_buf);
                } else {
                    ESP_LOGE(TAG, "Write failed at 0x%02X!", TARGET_BLOCK);
                    snprintf(display_buf, sizeof(display_buf),
                             "Type: %s\nUID: %s\n\nWRITE FAILED!",
                             type_str.c_str(), uid_str.c_str());
                }
            } else {
                // --- 読み込み処理 (16バイト) ---
                uint8_t read_buf[16] = {0};
                if (unit_nfc.nfcaReadBlock(read_buf, TARGET_BLOCK)) {
                    char safe_str[17] = {0};
                    for (int i = 0; i < 16; ++i) {
                        safe_str[i] = (read_buf[i] >= 0x20 && read_buf[i] <= 0x7E) ? (char)read_buf[i] : '.';
                    }
                    ESP_LOGI(TAG, "Read Block 0x%02X: %s", TARGET_BLOCK, safe_str);
                    snprintf(display_buf, sizeof(display_buf),
                             "Type: %s\nUID: %s\n\nREAD OK!\nData: %s",
                             type_str.c_str(), uid_str.c_str(), safe_str);
                } else {
                    ESP_LOGE(TAG, "nfcaReadBlock(0x%02X) failed!", TARGET_BLOCK);
                    snprintf(display_buf, sizeof(display_buf),
                             "Type: %s\nUID: %s\n\nREAD FAILED!",
                             type_str.c_str(), uid_str.c_str());
                }
            }

            unit_nfc.nfcaHlt();
            update_screen_status(write_mode, display_buf);
            vTaskDelay(pdMS_TO_TICKS(800));
        }

        vTaskDelay(pdMS_TO_TICKS(15));
    }
}