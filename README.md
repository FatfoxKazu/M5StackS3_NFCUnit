# M5Stack CoreS3 + NFC Universal Unit (ST25R3916) NDEF Read/Write

M5Stack CoreS3（ESP32-S3）と NFC Universal Unit（ST25R3916 / Port.A 接続）を使用し、画面タッチによるモード切替および NFC-A（NTAG / MIFARE Ultralight）タグへの NDEF データ読み書きを行う ESP-IDF プロジェクトです。

## 概要・主な機能

- **タッチ操作によるモード切替**
  - 画面タッチで `READ NDEF`（読み込みモード）と `WRITE NDEF`（書き込みモード）を切り替えられます。
- **I2C バス競合回避設計**
  - CoreS3 内部のタッチパネル（FT6336U）および電源管理 IC が使用する I2C バスと干渉しないよう、Port.A（`GPIO 2 = SDA`, `GPIO 1 = SCL`）を ESP-IDF 標準の新 I2C ドライバ（`driver/i2c_master.h`）で `I2C_NUM_0` 上に独立して初期化しています。
- **NFC-A (Type 2 Tag) NDEF 読み書き**
  - **書き込み（`WRITE NDEF`）**: NDEF URI レコード（デフォルト: `https://docs.m5stack.com`）の TLV バイト列を生成し、コマンド `0xA2` を用いてユーザー領域（Page `0x04` 以降）へ 4 バイト（1 ページ）単位で連続書き込み・ベリファイを行います。iPhone や Android スマートフォンをかざした際のバックグラウンド読み取り（URL 通知バナー表示）に対応しています。
  - **読み込み（`READ NDEF`）**: タグの UID を取得するとともに、Page `0x04` から読み出した NDEF メッセージ（URI レコード `'U'` / テキストレコード `'T'`）をデコードして画面およびシリアルログに表示します。

## ハードウェア構成

| 項目 | 仕様・接続先 |
| :--- | :--- |
| **マイコン本体** | M5Stack CoreS3 (ESP32-S3) |
| **NFC ユニット** | M5Stack NFC Universal Unit (ST25R3916, I2C アドレス: `0x50`) |
| **接続ポート** | CoreS3 **Port.A**（Grove ケーブル接続） |
| **ピン割り当て** | `SDA`: GPIO 2 / `SCL`: GPIO 1 (`I2C_NUM_0`) |
| **対応タグ（動作確認済）** | NTAG213 / 215 / 216, MIFARE Ultralight (NFC Forum Type 2 Tag) |

## 開発環境

- **フレームワーク**: ESP-IDF v5.5.5
- **IDE**: Visual Studio Code + ESP-IDF 拡張機能
- **主な依存コンポーネント**:
  - `M5Unified`
  - `M5UnitUnified`
  - `M5Unit-NFC`

## ビルド・書き込み手順

1. リポジトリをクローンし、VS Code の ESP-IDF 拡張機能でプロジェクトフォルダを開きます。
2. ターゲットデバイスに `esp32s3` を選択します。
3. 初回ビルド時に `idf_component.yml` に定義された依存コンポーネントが自動的にダウンロードされます。
4. ビルド（Build）・フラッシュ（Flash）・モニター（Monitor）を実行して CoreS3 に書き込みます。

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```
※ `COMx` は環境に合わせて適切なシリアルポート番号に置き換えてください。

## 使い方

1. **起動**: 電源投入後、画面上部に `MODE: READ NDEF`（水色）と `Ready. Tap NTAG...` が表示されます。
2. **NDEF 読み込み**: NFC-A タグをユニットにかざすと、タグの UID と書き込まれている URL またはテキストが表示されます。
3. **モード切替**: CoreS3 のタッチパネル画面の任意の場所をタップすると、`MODE: WRITE NDEF`（オレンジ色）に切り替わります。
4. **NDEF 書き込み**: `WRITE NDEF` 状態でタグをかざすと NDEF データが書き込まれ、直後に読み戻し検証が行われて `WRITE NDEF OK!` と表示されます。

### 書き込むデータの変更方法

`main/main.cpp` 内の `WRITE NDEF` 処理箇所を編集することで、任意の URL やテキストに変更できます。

```cpp
// URL を書き込む場合（0x04 = "https://", 0x03 = "http://"）
auto ndef_tlv = build_ndef_uri_tlv(0x04, "docs.m5stack.com");

// プレーンテキストを書き込む場合
// auto ndef_tlv = build_ndef_text_tlv("Hello CoreS3!");
```
