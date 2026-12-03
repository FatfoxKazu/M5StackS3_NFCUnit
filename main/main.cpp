#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "driver/i2c_master.h"

#include <M5Unified.h>
#include <M5UnitUnified.h>
#include <M5UnitUnifiedNFC.h>

static const char* TAG = "CORE_S3_NDEF";

m5::unit::UnitUnified Units;
m5::unit::UnitNFC unit_nfc;

// 画面のステータス表示更新
static void update_screen_status(bool write_mode, const char* msg)
{
    M5.Display.fillRect(0, 36, 320, 204, TFT_BLACK);
    M5.Display.setCursor(0, 40);
    M5.Display.setTextColor(write_mode ? TFT_ORANGE : TFT_CYAN, TFT_BLACK);
    M5.Display.printf("MODE: %s (Touch to switch)\n\n", write_mode ? "WRITE NDEF" : "READ NDEF");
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

// NDEF URI(URL) レコードのTLVバイト列を生成 (4バイト境界にゼロパディング)
// prefix_code: 0x03="http://", 0x04="https://"
static std::vector<uint8_t> build_ndef_uri_tlv(uint8_t prefix_code, const char* url_body)
{
    uint8_t url_len = static_cast<uint8_t>(strlen(url_body));
    uint8_t payload_len = 1 + url_len;       // prefix_code(1) + url_body
    uint8_t record_len  = 4 + payload_len;   // Header(0xD1) + TypeLen(1) + PayloadLen(1) + Type('U') + Payload

    std::vector<uint8_t> buf;
    buf.reserve(record_len + 4);

    // 1. NDEF Message TLV
    buf.push_back(0x03);        // Tag: NDEF Message
    buf.push_back(record_len);  // Length (254バイト以下)

    // 2. NDEF Record Header
    buf.push_back(0xD1);        // MB=1, ME=1, CF=0, SR=1, IL=0, TNF=0x01 (Well-known)
    buf.push_back(0x01);        // Type Length = 1
    buf.push_back(payload_len); // Payload Length
    buf.push_back(0x55);        // Type = 'U' (URI)

    // 3. Payload
    buf.push_back(prefix_code);
    for (uint8_t i = 0; i < url_len; ++i) {
        buf.push_back(static_cast<uint8_t>(url_body[i]));
    }

    // 4. Terminator TLV
    buf.push_back(0xFE);

    // 4バイト(1ページ)単位に切り上げパディング
    while (buf.size() % 4 != 0) {
        buf.push_back(0x00);
    }
    return buf;
}

// NDEF テキストレコードのTLVバイト列を生成したい場合用（参考関数）
static std::vector<uint8_t> build_ndef_text_tlv(const char* text, const char* lang = "en")
{
    uint8_t lang_len = static_cast<uint8_t>(strlen(lang));
    uint8_t text_len = static_cast<uint8_t>(strlen(text));
    uint8_t payload_len = 1 + lang_len + text_len;
    uint8_t record_len  = 4 + payload_len;

    std::vector<uint8_t> buf;
    buf.push_back(0x03);
    buf.push_back(record_len);
    buf.push_back(0xD1);
    buf.push_back(0x01);
    buf.push_back(payload_len);
    buf.push_back(0x54); // Type = 'T' (Text)
    buf.push_back(lang_len & 0x3F); // UTF-8 + 言語コード長
    for (uint8_t i = 0; i < lang_len; ++i) buf.push_back(lang[i]);
    for (uint8_t i = 0; i < text_len; ++i) buf.push_back(text[i]);
    buf.push_back(0xFE);

    while (buf.size() % 4 != 0) {
        buf.push_back(0x00);
    }
    return buf;
}

// 1ページ(4バイト)書き込み (コマンド 0xA2)
static bool write_ultralight_page(uint8_t page, const uint8_t data[4])
{
    uint8_t tx[6] = {0xA2, page, data[0], data[1], data[2], data[3]};
    uint8_t rx[8] = {0};
    uint16_t rx_len = sizeof(rx);

    if (!unit_nfc.nfcaTransceive(rx, rx_len, tx, sizeof(tx), 50, 1)) {
        return false;
    }
    return (rx_len >= 1 && (rx[0] & 0x0F) == 0x0A);
}

// 任意バイト長(4の倍数)を start_page から連続書き込み
static bool write_ndef_pages(uint8_t start_page, const std::vector<uint8_t>& data)
{
    size_t total_pages = data.size() / 4;
    for (size_t i = 0; i < total_pages; ++i) {
        uint8_t target_page = static_cast<uint8_t>(start_page + i);
        if (!write_ultralight_page(target_page, &data[i * 4])) {
            ESP_LOGE(TAG, "Failed at page 0x%02X", target_page);
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return true;
}

// Page 0x04 から最大64バイト読み出して簡易NDEFデコード
static std::string read_and_decode_ndef(void)
{
    uint8_t raw[64] = {0};
    for (int i = 0; i < 4; ++i) {
        if (!unit_nfc.nfcaReadBlock(&raw[i * 16], 0x04 + (i * 4))) {
            return "Read Error";
        }
    }

    // TLV 0x03 (NDEF Message) の探索
    if (raw[0] != 0x03) {
        return "Not NDEF (No 0x03 TLV)";
    }
    uint8_t msg_len = raw[1];
    if (msg_len < 5 || msg_len > 58) {
        return "Invalid NDEF Length";
    }

    // Well-Known Short Record (0xD1) の解析
    if (raw[2] == 0xD1 && raw[3] == 0x01) {
        uint8_t payload_len = raw[4];
        uint8_t type_char   = raw[5];

        if (type_char == 'U' && payload_len >= 2) {
            uint8_t prefix = raw[6];
            std::string uri;
            if (prefix == 0x03) uri = "http://";
            else if (prefix == 0x04) uri = "https://";
            else uri = "[URI:";

            for (int i = 0; i < payload_len - 1; ++i) {
                uri += static_cast<char>(raw[7 + i]);
            }
            return "URL:\n" + uri;
        } else if (type_char == 'T' && payload_len >= 2) {
            uint8_t lang_len = raw[6] & 0x3F;
            std::string txt = "TEXT:\n";
            for (int i = lang_len; i < payload_len - 1; ++i) {
                txt += static_cast<char>(raw[7 + i]);
            }
            return txt;
        }
    }
    return "NDEF Data Detected";
}

extern "C" void app_main(void)
{
    auto cfg = M5.config();
    cfg.output_power = true;
    M5.begin(cfg);

    M5.Display.setTextSize(2);
    M5.Display.fillScreen(TFT_BLACK);
    M5.Display.setTextColor(TFT_GREEN, TFT_BLACK);
    M5.Display.setCursor(0, 10);
    M5.Display.println("CoreS3 NDEF R/W");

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

    auto nfc_cfg = unit_nfc.config();
    nfc_cfg.mode = m5::nfc::NFC::A;
    unit_nfc.config(nfc_cfg);

    if (!Units.add(unit_nfc, port_a_bus) || !Units.begin()) {
        ESP_LOGE(TAG, "UnitNFC begin() failed!");
        while (true) vTaskDelay(pdMS_TO_TICKS(1000));
    }

    bool write_mode = false;
    bool prev_pressed = false;
    update_screen_status(write_mode, "Ready. Tap NTAG...");

    while (true) {
        M5.update();
        Units.update();

        auto t = M5.Touch.getDetail();
        bool pressed = t.isPressed();
        if (pressed && !prev_pressed) {
            write_mode = !write_mode;
            update_screen_status(write_mode, "Ready. Tap NTAG...");
        }
        prev_pressed = pressed;

        m5::nfc::a::PICC picc{};
        if (poll_and_select_nfca(picc)) {
            std::string uid_str = picc.uidAsString();
            char display_buf[256] = {0};

            if (write_mode) {
                // 例: "https://docs.m5stack.com" をNDEF形式で書き込み
                // テキストを書き込む場合は build_ndef_text_tlv("Hello CoreS3!") に差し替え
                auto ndef_tlv = build_ndef_uri_tlv(0x04, "kounosu-wind.site");

                if (write_ndef_pages(0x04, ndef_tlv)) {
                    std::string verified = read_and_decode_ndef();
                    ESP_LOGI(TAG, "NDEF Write OK -> %s", verified.c_str());
                    snprintf(display_buf, sizeof(display_buf),
                             "UID: %s\nWRITE NDEF OK!\n%s",
                             uid_str.c_str(), verified.c_str());
                } else {
                    snprintf(display_buf, sizeof(display_buf),
                             "UID: %s\nWRITE NDEF FAILED!", uid_str.c_str());
                }
            } else {
                std::string decoded = read_and_decode_ndef();
                ESP_LOGI(TAG, "NDEF Read -> %s", decoded.c_str());
                snprintf(display_buf, sizeof(display_buf),
                         "UID: %s\n%s",
                         uid_str.c_str(), decoded.c_str());
            }

            unit_nfc.nfcaHlt();
            update_screen_status(write_mode, display_buf);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        vTaskDelay(pdMS_TO_TICKS(15));
    }
}