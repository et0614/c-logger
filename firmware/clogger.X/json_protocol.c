#include "json_protocol.h"
#include "jsmn.h"
#include "usb_comm.h"   // USB_Comm_SendString
#include "version.h"    // FW_VERSION / PROTOCOL_VERSION
#include "main.h"       // getBatteryVoltage_mV / Clock_Set/Get / setLoggingActive
#include "eeprom_manager.h" // EM_settings / EM_calib
#include "measurement.h"    // Measurement_ClearData
#include "w25q64.h"         // W25_Count_Record (get_status)

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

// ============================================================
// 設定
// ============================================================
#define JP_MAX_CMD     256   // 1コマンドの最大文字数 (ラインバッファ)
#define JP_MAX_TOKENS  32    // jsmn トークン上限 (現状のコマンドには十分)
#define JP_REPLY_CAP   128   // 1応答の最大文字数

// ============================================================
// 受信ラインバッファ
// ============================================================
static char     s_line[JP_MAX_CMD];
static uint16_t s_pos = 0;

// ============================================================
// 応答送信
// ============================================================
static void send_line(const char *s)
{
    USB_Comm_SendString(s);
}

// 成功(追加フィールド無し): {"id":N,"ok":true}\n
static void reply_ok(int32_t id)
{
    char b[48];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true}\n", (long)id);
    send_line(b);
}

// 失敗: {"id":N,"ok":false,"error":"<code>"}\n
static void reply_error(int32_t id, const char *code)
{
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":false,\"error\":\"%s\"}\n",
             (long)id, code);
    send_line(b);
}

// ============================================================
// jsmn トークン操作ヘルパ
// ============================================================

// 文字列トークン t が C 文字列 s と一致するか
static bool tok_eq(const char *json, const jsmntok_t *t, const char *s)
{
    int len = t->end - t->start;
    return t->type == JSMN_STRING
        && (int)strlen(s) == len
        && strncmp(json + t->start, s, (size_t)len) == 0;
}

// 真偽値のトークンか (true、または 0 以外の数)。tok_eq は文字列トークンだけを比べるので true には使えない
static bool tok_true(const char *json, const jsmntok_t *t)
{
    int len = t->end - t->start;
    if (t->type != JSMN_PRIMITIVE || len <= 0) return false;
    if (json[t->start] == 't') return true;  // true
    if (json[t->start] == 'f' || json[t->start] == 'n') return false; // false / null
    return atol(json + t->start) != 0;
}

// プリミティブ/文字列トークンを整数として解釈する
static int32_t tok_int(const char *json, const jsmntok_t *t)
{
    char tmp[12];
    int len = t->end - t->start;
    if (len <= 0 || len >= (int)sizeof(tmp)) return 0;
    memcpy(tmp, json + t->start, (size_t)len);
    tmp[len] = '\0';
    return (int32_t)atol(tmp);
}

// オブジェクト obj_idx の直下から key に対応する「値トークン」の index を返す。
// 見つからなければ -1。ネストした値 (object/array) も正しくスキップする。
static int obj_get(const char *json, const jsmntok_t *t, int ntok,
                   int obj_idx, const char *key)
{
    if (obj_idx < 0 || t[obj_idx].type != JSMN_OBJECT) return -1;

    int end = t[obj_idx].end;
    int i = obj_idx + 1;
    while (i < ntok && t[i].start < end)
    {
        // t[i] はキー、t[i+1] はその値
        if (tok_eq(json, &t[i], key)) return i + 1;

        // キーをスキップ → 値とその子孫をスキップ
        i++;                       // 値トークンへ
        if (i >= ntok) break;
        int vend = t[i].end;
        i++;                       // 値の最初の子へ
        while (i < ntok && t[i].start < vend) i++;
    }
    return -1;
}

// ============================================================
// コマンドハンドラ
//   id      : リクエスト id (応答に必要)
//   json    : 受信した完全な JSON 文字列
//   t       : jsmn パース結果
//   ntok    : 有効トークン数
//   params  : "params" 値トークンの index (無ければ -1)
// ============================================================
typedef void (*jp_handler_fn)(int32_t id, const char *json,
                              const jsmntok_t *t, int ntok, int params);

// 疎通確認: 追加フィールド無しで ok を返すだけ
static void ph_ping(int32_t id, const char *json,
                    const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    reply_ok(id);
}

// 機体固有IDを返す (読み取り専用, AVRシリコンシリアル由来の8桁hex)。ユーザー変更不可。
static void ph_get_id(int32_t id, const char *json,
                      const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
             "{\"id\":%ld,\"ok\":true,\"device_id\":\"%08lX\"}\n",
             (long)id, (unsigned long)Device_GetID());
    send_line(b);
}

// ファームウェア情報を返す
static void ph_hello(int32_t id, const char *json,
                     const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
             "{\"id\":%ld,\"ok\":true,\"device\":\"C-Logger\",\"fw\":\"%s\",\"proto\":%d,\"build\":\"%s %s\"}\n",
             (long)id, FW_VERSION, (int)PROTOCOL_VERSION, FW_BUILD_DATE, FW_BUILD_TIME);
    send_line(b);
}

// 電池電圧 [mV] を返す
static void ph_get_battery(int32_t id, const char *json,
                           const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    uint16_t mv = getBatteryVoltage_mV();
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
             "{\"id\":%ld,\"ok\":true,\"vbat_mV\":%u}\n",
             (long)id, (unsigned)mv);
    send_line(b);
}

// params.n をそのまま返すエコー (params 抽出パスの疎通確認用)
static void ph_echo(int32_t id, const char *json,
                    const jsmntok_t *t, int ntok, int params)
{
    int32_t n = 0;
    if (params >= 0)
    {
        int nt = obj_get(json, t, ntok, params, "n");
        if (nt >= 0) n = tok_int(json, &t[nt]);
    }
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
             "{\"id\":%ld,\"ok\":true,\"n\":%ld}\n",
             (long)id, (long)n);
    send_line(b);
}

// ロギング(計測)開始。応答後、メインループがロギングモードへ移行し、
// STANDBYスリープ＋定期計測に入る。省電力のため以降USBは応答しなくなる
// (再びUSB通信するにはデバイスをリセットしてUSB通信モードに戻す)。
// params {"motion_raw":true} (省略可): 閾値を決めるための試験モード。動いていた割合の代わりに揺れの最大と平均を記録する。
static void ph_start_logging(int32_t id, const char *json,
                             const jsmntok_t *t, int ntok, int params)
{
    int k = (params >= 0) ? obj_get(json, t, ntok, params, "motion_raw") : -1;
    Measurement_SetMotionRaw(k >= 0 && tok_true(json, &t[k]));
    setLoggingActive(true);
    reply_ok(id);
    // この直後メインループがSTANDBYに入りUSBを処理しなくなるため、ackを確実に送出する。
    USB_Comm_Flush();
    // ack送出後にUSBを完全停止する。USB有効のままだとOSCHF(12MHz)が起き続けSTANDBYでも
    // ~2mA消費するため(実測)。以降USB送信不可。通信に戻すにはリセット。
    USB_Comm_Disable();
}

// 記録の再開 (追記): 保存データを消さずに続きから記録する。params.sec (省略時は前回の間隔) で記録する。
// 先に set_time で時計を合わせること (区切りの時刻に使う)。応答後は start_logging と同じく USB を止める。
// 前の区切りと同じ間隔で空きが短ければ、前の区切りにつなげて間を欠測で埋める (main.c の Logging_Resume)。
// 記録中に USB を挿した本体は、この命令が無くても USB を抜けば続きから記録する (FW 3.7.0〜)。
// エラー: time_not_set (時計が未設定) / memory_full (メモリが満杯) / segments_full (区切りの表が満杯。
// データを保存して start_logging で始め直す) / invalid_sec
static void ph_resume_logging(int32_t id, const char *json,
                              const jsmntok_t *t, int ntok, int params)
{
    uint16_t sec = EM_settings.interval;
    int st = (params >= 0) ? obj_get(json, t, ntok, params, "sec") : -1;
    if (st >= 0)
    {
        int32_t v = tok_int(json, &t[st]);
        if (v <= 0 || v > 65535) { reply_error(id, "invalid_sec"); return; }
        sec = (uint16_t)v;
    }
    int k = (params >= 0) ? obj_get(json, t, ntok, params, "motion_raw") : -1; // start_logging と同じ試験モード
    Measurement_SetMotionRaw(k >= 0 && tok_true(json, &t[k]));
    uint32_t count = W25_Count_Record();

    switch (Logging_Resume(sec))
    {
    case LOGGING_OK: break;
    case LOGGING_ERR_TIME:     reply_error(id, "time_not_set");  return;
    case LOGGING_ERR_FULL:     reply_error(id, "memory_full");   return;
    case LOGGING_ERR_SEGMENTS: reply_error(id, "segments_full"); return;
    case LOGGING_ERR_SEC:      reply_error(id, "invalid_sec");   return;
    default:                   reply_error(id, "write_failed");  return;
    }

    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"start\":%lu,\"interval\":%u}\n",
             (long)id, (unsigned long)count, (unsigned)sec);
    send_line(b);
    USB_Comm_Flush();   // start_logging と同じ: 応答を送り切ってから USB を止める
    USB_Comm_Disable();
}

// 記録の区切りの一覧: {"id":N,"ok":true,"segments":[[start_index,start_dt,interval,format],...]}
// format は記録の形式 (measurement.h の SEG_FORMAT_*。FW 3.7.0〜。それより前のファームウェアは3要素)
// 区切りが無い (FW 3.4.x 以前で記録したデータ) ときは、EEPROM の開始時刻と間隔を1件目として返す。
// 最大 256 件あるので、1行を少しずつ送る。
static void ph_get_segments(int32_t id, const char *json,
                            const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    char b[48];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"segments\":[", (long)id);
    send_line(b);

    uint16_t slot = 0, n = 0;
    Segment_t seg;
    while (Measurement_SegmentNext(&slot, &seg))
    {
        if (n == 0 && seg.start_index != 0)
        {
            // 1件目が 0 番から始まっていない (念のため): EEPROM の値で 0 番からの区切りを補う
            snprintf(b, sizeof(b), "[0,%lu,%u,0],",
                     (unsigned long)EM_settings.start_dt, (unsigned)EM_settings.interval);
            send_line(b);
        }
        snprintf(b, sizeof(b), "%s[%lu,%lu,%u,%u]", (n > 0) ? "," : "",
                 (unsigned long)seg.start_index, (unsigned long)seg.start_dt, (unsigned)seg.interval,
                 (unsigned)seg.format);
        send_line(b);
        n++;
    }
    if (n == 0)
    {
        snprintf(b, sizeof(b), "[0,%lu,%u,0]",
                 (unsigned long)EM_settings.start_dt, (unsigned)EM_settings.interval);
        send_line(b);
    }
    send_line("]}\n");
    USB_Comm_Flush();
}

// ロギング(計測)停止。USB通信モードに留まる。
static void ph_stop_logging(int32_t id, const char *json,
                            const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    setLoggingActive(false);
    reply_ok(id);
}

// 日時設定: params.epoch (UNIX秒) をソフトウェア時計に設定する。
static void ph_set_time(int32_t id, const char *json,
                        const jsmntok_t *t, int ntok, int params)
{
    int et = (params >= 0) ? obj_get(json, t, ntok, params, "epoch") : -1;
    if (et < 0) { reply_error(id, "missing_epoch"); return; }
    Clock_Set((uint32_t)tok_int(json, &t[et]));
    reply_ok(id);
}

// 時計の補正値 [ppm] を返す (正=水晶が速いので遅らせている)
static void ph_get_clock_calib(int32_t id, const char *json,
                               const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"ppm\":%d}\n", (long)id, (int)Clock_GetCalib());
    send_line(b);
}

// 時計の補正値設定: params.ppm (-127〜127) を RTC に設定し EEPROM 保存する。
static void ph_set_clock_calib(int32_t id, const char *json,
                               const jsmntok_t *t, int ntok, int params)
{
    int pt = (params >= 0) ? obj_get(json, t, ntok, params, "ppm") : -1;
    if (pt < 0) { reply_error(id, "missing_ppm"); return; }
    int32_t ppm = tok_int(json, &t[pt]);
    if (ppm < -127 || ppm > 127) { reply_error(id, "invalid_ppm"); return; }
    Clock_SetCalib((int8_t)ppm);
    EM_calib.clock_ppm = (int8_t)ppm;
    EM_saveCalibration();
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"ppm\":%d}\n", (long)id, (int)ppm);
    send_line(b);
}

// 記録間隔の設定: params.sec (1〜65535 秒) を EEPROM に保存する。
static void ph_set_interval(int32_t id, const char *json,
                            const jsmntok_t *t, int ntok, int params)
{
    int st = (params >= 0) ? obj_get(json, t, ntok, params, "sec") : -1;
    if (st < 0) { reply_error(id, "missing_sec"); return; }
    int32_t sec = tok_int(json, &t[st]);
    if (sec <= 0 || sec > 65535) { reply_error(id, "invalid_sec"); return; }
    EM_settings.interval = (uint16_t)sec;
    EM_saveSettings();
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"interval\":%ld}\n",
             (long)id, (long)sec);
    send_line(b);
}

// メモリ初期化: 保存済みデータを消去し件数を 0 にする。
// (使用済みセクタの物理消去。データ量が多いと応答まで時間がかかる場合あり)
static void ph_clear_memory(int32_t id, const char *json,
                            const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    setLoggingActive(false); // 消したデータの続きは記録しない (USB を抜いても記録を始めない)
    Measurement_ClearData();
    reply_ok(id);
}

// 試験用: ダミーのレコードを保存データの末尾に書き足す (大量のデータでの読み出し・消去の試験用)。
//   params: { "count": 書き足す件数, "seed": 値をずらす数 (省略時 0) }
//   i 件目 (書き足す前の件数を 0 件目とする通し番号) の値:
//     temperature = (i + seed) % 5000、humidity = (i * 7 + seed) % 10001、co2 = 400 + (i + seed) % 2000
//   応答: {"id":N,"ok":true,"start":書き足す前の件数,"count":書いた件数}
// 1件ずつ書くので1万件で十数秒かかる。待ちの間も USB のポーリングは続く (W25_SetBusyHook)。
static void ph_debug_fill(int32_t id, const char *json,
                          const jsmntok_t *t, int ntok, int params)
{
    int ct = (params >= 0) ? obj_get(json, t, ntok, params, "count") : -1;
    int st = (params >= 0) ? obj_get(json, t, ntok, params, "seed") : -1;
    if (ct < 0) { reply_error(id, "missing_count"); return; }
    int32_t count = tok_int(json, &t[ct]);
    uint32_t seed = (st >= 0) ? (uint32_t)tok_int(json, &t[st]) : 0;
    uint32_t start = W25_Count_Record();
    if (count <= 0 || (uint32_t)count > MAX_RECORD_COUNT - start) { reply_error(id, "invalid_count"); return; }

    for (uint32_t i = start; i < start + (uint32_t)count; i++)
    {
        SensorData_t rec;
        rec.temperature = (int16_t)((i + seed) % 5000);
        rec.humidity    = (uint16_t)((i * 7 + seed) % 10001);
        rec.co2_ppm     = (uint16_t)(400 + (i + seed) % 2000);
        if (!W25_WriteRecord(i, &rec)) { reply_error(id, "write_failed"); return; }
    }
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"start\":%lu,\"count\":%ld}\n",
             (long)id, (unsigned long)start, (long)count);
    send_line(b);
}

// 工場出荷リセット (保守用): CO2センサ(STCC4)を工場出荷状態に戻す。
// 一般ユーザーは使わない。ロガーのFlashデータ/設定は消さず、センサ内部のみ初期化する。
// 約100msブロックしてからセンサの応答可否で ok/error を返す。
static void ph_factory_reset(int32_t id, const char *json,
                             const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    setLoggingActive(false);
    if (Measurement_FactoryReset()) reply_ok(id);
    else                            reply_error(id, "factory_reset_failed");
}

// 状態取得 (検証用): logging / interval / 保存件数 / 現在時刻 / 計測開始日時 を返す。
static void ph_get_status(int32_t id, const char *json,
                          const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    char b[192];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"logging\":%s,\"resume\":%s,\"interval\":%u,"
        "\"count\":%lu,\"capacity\":%lu,\"epoch\":%lu,\"start_dt\":%lu,\"segments\":%u}\n",
        (long)id,
        getLoggingActive() ? "true" : "false",
        Logging_WillResume() ? "true" : "false",
        (unsigned)EM_settings.interval,
        (unsigned long)W25_Count_Record(),
        (unsigned long)MAX_RECORD_COUNT,
        (unsigned long)Clock_Get(),
        (unsigned long)EM_settings.start_dt,
        (unsigned)Measurement_SegmentCount());
    send_line(b);
}

// 不具合の調査用の記録を返す (main.h の Diag_t)。電源を入れ直すまで残る。
//   rst      : 今回の起動のリセット要因 (RSTCTRL.RSTFR)
//   usb_err  : USB スタックが最後に止まったときのエラーコード (無ければ 0)
//   usb_errs : USB スタックが止まって作り直した回数
//   wdt      : ウォッチドッグでリセットした回数
static void ph_get_diag(int32_t id, const char *json,
                        const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    //   chk      : 抜けの確認をした回数。det はそのうち detach して UDTC を読んだ回数 (FW 3.7.1〜)
    //   udtc_mV  : USB 接続の検出ピンの電圧 [mV] (FW 3.7.1〜。接続中は約 3300)
    //   bus_rst / sus / res : USB のバスリセット / Suspend / Resume の回数
    //   cls      : ホストからのクラス要求 (ポートを開く・閉じるときに来る) の回数
    const Diag_t *d = Diag_Get();
    char b[192];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"rst\":%u,\"usb_err\":%d,\"usb_errs\":%u,\"wdt\":%u,"
        "\"chk\":%u,\"bus_rst\":%u,\"sus\":%u,\"res\":%u,\"cls\":%u,\"det\":%u,\"udtc_mV\":%u}\n",
        (long)id, (unsigned)d->rstfr, (int)d->usb_err, (unsigned)d->usb_errs, (unsigned)d->wdt_resets,
        (unsigned)d->checks, (unsigned)d->bus_resets, (unsigned)d->suspends, (unsigned)d->resumes,
        (unsigned)d->class_reqs, (unsigned)d->detaches, (unsigned)getUdtcVoltage_mV());
    send_line(b);
}

// ライブ計測 (Flash保存なし): STCC4 single-shot で co2/温湿度を1回取得して返す。
// USB接続のままセンサ確認/外気校正(FRC)確認に使う。内部で約500msブロックする。
static void ph_measure(int32_t id, const char *json,
                       const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    SensorData_t rec;
    if (!Measurement_LiveSample(&rec)) { reply_error(id, "measure_failed"); return; }
    int16_t tc = rec.temperature;                 // ℃*100
    int th = tc / 100, tl = tc % 100; if (tl < 0) tl = -tl;
    char co2s[8]; // CO2なし版は null
    if (rec.co2_ppm == CO2_NONE) snprintf(co2s, sizeof(co2s), "null");
    else                         snprintf(co2s, sizeof(co2s), "%u", (unsigned)rec.co2_ppm);
    // 加速度計 (基板3.2): 前回の measure から動きを検出したか。加速度計が無ければ null
    int8_t mv = Measurement_MotionNow();
    const char *moving = (mv < 0) ? "null" : (mv ? "true" : "false");
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"co2_ppm\":%s,\"temp_C\":%d.%02d,\"hum_pct\":%u.%02u,\"moving\":%s}\n",
        (long)id, co2s, th, tl,
        (unsigned)(rec.humidity / 100), (unsigned)(rec.humidity % 100), moving);
    send_line(b);
}

// 試験用: 加速度計の今の値 (mg) と動きの検出。params {"ths":N} (1..127, 16mg 単位) で閾値を一時的に変える。
// 応答: {"id":N,"ok":true,"x":mg,"y":mg,"z":mg,"moved":bool,"ths":N}
// params {"raw":1} で試験モード (揺れの最大と平均) にして数え始め、{"raw":0} で前回からの値を読む:
// 応答: {"id":N,"ok":true,"n":サンプル数,"peak_mg":最大,"mean_mg":平均}
static void ph_accel(int32_t id, const char *json,
                     const jsmntok_t *t, int ntok, int params)
{
    int r = (params >= 0) ? obj_get(json, t, ntok, params, "raw") : -1;
    if (r >= 0)
    {
        Measurement_EnsureSensor();
        uint16_t n, mean4; uint8_t peak;
        if (!Measurement_AccelRawDebug(tok_int(json, &t[r]) != 0, &n, &peak, &mean4)) { reply_error(id, "no_accel"); return; }
        char b[JP_REPLY_CAP];
        snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"n\":%u,\"peak_mg\":%u,\"mean_mg\":%u}\n",
                 (long)id, (unsigned)n, (unsigned)peak * 16u, (unsigned)mean4 * 4u);
        send_line(b);
        return;
    }
    int k = (params >= 0) ? obj_get(json, t, ntok, params, "ths") : -1;
    int16_t ths = (k >= 0) ? (int16_t)tok_int(json, &t[k]) : 0;
    Measurement_EnsureSensor();
    int8_t xyz[3], moved; uint8_t ths_now;
    if (!Measurement_AccelDebug(ths, xyz, &moved, &ths_now)) { reply_error(id, "no_accel"); return; }
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"x\":%d,\"y\":%d,\"z\":%d,\"moved\":%s,\"ths\":%u}\n",
        (long)id, xyz[0] * 16, xyz[1] * 16, xyz[2] * 16, moved > 0 ? "true" : "false", (unsigned)ths_now);
    send_line(b);
}

// セルフテスト: フラッシュ(JEDEC ID + write/read/verify) / センサ(I2C ACK) / ライブ計測 を一括診断。
// センサは CO2あり版なら STCC4、CO2なし版なら SHT4x。"co2" で版を返す。"accel" は加速度計 (基板3.2) の有無。
static void ph_selftest(int32_t id, const char *json,
                        const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;

    uint8_t fid[3] = { 0, 0, 0 };
    bool flash_id = W25_ReadJEDECID(fid);
    bool flash_rw = W25_SelfTest();
    Measurement_EnsureSensor(); // CO2あり/なしの判定を済ませる
    bool has_co2   = Measurement_HasCO2();
    bool sensor_ok = Measurement_SensorConnected();

    SensorData_t rec;
    bool meas_ok = Measurement_LiveSample(&rec);
    int th = 0, tl = 0; unsigned hh = 0, hl = 0, co2 = 0;
    if (meas_ok)
    {
        int16_t tc = rec.temperature;
        th = tc / 100; tl = tc % 100; if (tl < 0) tl = -tl;
        hh = rec.humidity / 100; hl = rec.humidity % 100; co2 = rec.co2_ppm;
    }
    bool all_ok = flash_id && flash_rw && sensor_ok && meas_ok;
    char co2s[8]; // CO2なし版は null
    if (!has_co2) snprintf(co2s, sizeof(co2s), "null");
    else          snprintf(co2s, sizeof(co2s), "%u", co2);

    char b[256];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":%s,"
        "\"flash\":{\"ok\":%s,\"rw\":%s,\"jedec\":\"%02X%02X%02X\"},"
        "\"co2\":%s,\"accel\":%s,\"sensor_i2c\":%s,"
        "\"sensor\":{\"ok\":%s,\"co2_ppm\":%s,\"temp_C\":%d.%02d,\"hum_pct\":%u.%02u}}\n",
        (long)id, all_ok ? "true" : "false",
        flash_id ? "true" : "false", flash_rw ? "true" : "false",
        fid[0], fid[1], fid[2],
        has_co2 ? "true" : "false", Measurement_HasMotion() ? "true" : "false",
        sensor_ok ? "true" : "false",
        meas_ok ? "true" : "false", co2s, th, tl, hh, hl);
    send_line(b);
}

// ============================================================
// 温度・湿度・CO2 の補正係数 (補正後 = a × 生値 + b)
//   記録・measure・dump はすべて生値。補正は PC ツールが読み出し時に適用する。
//   係数は JSON では小数で送受信し、機器内は固定小数点 (eeprom_manager.h) で持つ。
//   a: 0.8〜1.2 (小数5桁まで)、b: 小数2桁まで (温度 ±5℃、湿度 ±15%RH、CO2 ±2000ppm)
// ============================================================

// 小数の文字列トークンを scale 倍の整数にする (例: "1.0123", scale=100000 → 101230)。
// 指数表記は受け付けない。桁が多すぎる・数字でない場合は false。
static bool tok_fixed(const char *json, const jsmntok_t *t, int32_t scale, int32_t *out)
{
    if (t->type != JSMN_PRIMITIVE) return false;
    const char *p = json + t->start, *end = json + t->end;
    bool neg = false;
    if (p < end && (*p == '-' || *p == '+')) { neg = (*p == '-'); p++; }
    int32_t ip = 0, fp = 0, fs = 1;  // 整数部、小数部、小数部の桁の重み
    bool digit = false;
    for (; p < end && *p >= '0' && *p <= '9'; p++)
    {
        if (ip > 100000) return false;
        ip = ip * 10 + (*p - '0');
        digit = true;
    }
    if (p < end && *p == '.')
    {
        for (p++; p < end && *p >= '0' && *p <= '9'; p++)
        {
            if (fs < scale) { fp = fp * 10 + (*p - '0'); fs *= 10; } // scale より細かい桁は切り捨て
            digit = true;
        }
    }
    if (p != end || !digit) return false;
    int32_t v = ip * scale + fp * (scale / fs);
    *out = neg ? -v : v;
    return true;
}

// scale 倍の整数を小数の文字列にする (例: 101230, scale=100000 → "1.01230")
static void fmt_fixed(char *buf, size_t n, int32_t v, int32_t scale)
{
    int digits = 0;
    for (int32_t s = scale; s > 1; s /= 10) digits++;
    int32_t a = v < 0 ? -v : v;
    snprintf(buf, n, "%s%ld.%0*ld", v < 0 ? "-" : "", (long)(a / scale), digits, (long)(a % scale));
}

// 補正係数を {"a":..,"b":..} にして buf の末尾に足す
static void append_corr(char *buf, size_t n, const char *key, const LinearCorr *c)
{
    char a[16], b[16];
    fmt_fixed(a, sizeof(a), c->a, EM_CORR_A_SCALE);
    fmt_fixed(b, sizeof(b), c->b, EM_CORR_B_SCALE);
    size_t len = strlen(buf);
    snprintf(buf + len, n - len, ",\"%s\":{\"a\":%s,\"b\":%s}", key, a, b);
}

// 補正係数を返す: {"id":N,"ok":true,"temp":{"a":1.00000,"b":0.00},"hum":{..},"co2":{..}}
static void reply_correction(int32_t id)
{
    char b[192];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true", (long)id);
    append_corr(b, sizeof(b), "temp", &EM_calib.temp);
    append_corr(b, sizeof(b), "hum", &EM_calib.hum);
    append_corr(b, sizeof(b), "co2", &EM_calib.co2);
    strncat(b, "}\n", sizeof(b) - strlen(b) - 1);
    send_line(b);
}

static void ph_get_correction(int32_t id, const char *json,
                              const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;
    reply_correction(id);
}

// params の key ({"a":..,"b":..}) を読む。key が無ければ c はそのまま。
// @return false: 値が不正 (形式・範囲)
static bool parse_corr(const char *json, const jsmntok_t *t, int ntok, int params,
                       const char *key, int32_t b_limit, LinearCorr *c)
{
    int o = obj_get(json, t, ntok, params, key);
    if (o < 0) return true;
    int at = obj_get(json, t, ntok, o, "a");
    int bt = obj_get(json, t, ntok, o, "b");
    if (at < 0 || bt < 0) return false;
    LinearCorr v;
    if (!tok_fixed(json, &t[at], EM_CORR_A_SCALE, &v.a)) return false;
    if (!tok_fixed(json, &t[bt], EM_CORR_B_SCALE, &v.b)) return false;
    if (v.a < EM_CORR_A_SCALE * 8 / 10 || v.a > EM_CORR_A_SCALE * 12 / 10) return false;
    if (v.b < -b_limit || v.b > b_limit) return false;
    *c = v;
    return true;
}

// 補正係数の設定: params {"temp":{"a":1.0,"b":-0.3},"hum":{..},"co2":{..}} (指定したものだけ変える)
// EEPROM に保存し、設定後の全係数を返す。
static void ph_set_correction(int32_t id, const char *json,
                              const jsmntok_t *t, int ntok, int params)
{
    if (params < 0) { reply_error(id, "missing_params"); return; }
    Calibration c = EM_calib;
    if (!parse_corr(json, t, ntok, params, "temp", 5 * EM_CORR_B_SCALE, &c.temp) ||
        !parse_corr(json, t, ntok, params, "hum", 15 * EM_CORR_B_SCALE, &c.hum) ||
        !parse_corr(json, t, ntok, params, "co2", 2000 * EM_CORR_B_SCALE, &c.co2))
    {
        reply_error(id, "invalid_correction");
        return;
    }
    EM_calib = c;
    EM_saveCalibration();
    reply_correction(id);
}

// CO2 の強制校正 (FRC): params.ppm (基準の CO2 濃度) にセンサの出力を合わせる。センサ内部に保存される。
// STCC4 の手順どおり、直前に安定した環境で 30 回以上計測 (measure) してから呼ぶ。
// 応答の correction はセンサが適用した補正量 [ppm]。
static void ph_co2_frc(int32_t id, const char *json,
                       const jsmntok_t *t, int ntok, int params)
{
    int pt = (params >= 0) ? obj_get(json, t, ntok, params, "ppm") : -1;
    if (pt < 0) { reply_error(id, "missing_ppm"); return; }
    int32_t ppm = tok_int(json, &t[pt]);
    if (ppm < 300 || ppm > 5000) { reply_error(id, "invalid_ppm"); return; }
    int16_t corr;
    switch (Measurement_ForcedRecalibration((uint16_t)ppm, &corr))
    {
    case FRC_NO_CO2:      reply_error(id, "no_co2_sensor"); return;
    case FRC_NOT_READY:   reply_error(id, "need_30_measurements"); return;
    case FRC_FAILED:      reply_error(id, "frc_failed"); return;
    default: break;
    }
    char b[JP_REPLY_CAP];
    snprintf(b, sizeof(b), "{\"id\":%ld,\"ok\":true,\"ppm\":%ld,\"correction\":%d}\n",
             (long)id, (long)ppm, (int)corr);
    send_line(b);
}

// 1回の送出にまとめるレコード数 (6B*40=240B。CDC送信バッファ512B以内)。
// 1レコードずつ送ると転送回数が増えて遅いので、まとめて USB_Comm_SendBytes に渡す。
#define DUMP_BATCH_RECS  40

// レコード [start, start+count) を生バイナリでバッチ送出する (dump / dump_range 共通)。
static void dump_records_binary(uint32_t start, uint32_t count)
{
    uint8_t buf[DUMP_BATCH_RECS * sizeof(SensorData_t)];
    uint16_t fill = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        SensorData_t rec;
        if (!W25_ReadRecord(start + i, &rec)) break; // 読み出し失敗で打ち切り
        memcpy(&buf[fill], &rec, sizeof(rec));
        fill += sizeof(rec);
        if (fill >= sizeof(buf))
        {
            USB_Comm_SendBytes(buf, fill);
            fill = 0;
        }
    }
    if (fill > 0) USB_Comm_SendBytes(buf, fill); // 端数を送出
}

// データ読み出し (dump): フレーミングはJSON行、レコード本体は生バイナリで送る。
//   ヘッダ(JSON行): {"id":N,"ok":true,"dump":"begin","count":M,"rec_size":6,"start_dt":S,"interval":IV}
//   本体          : M個の SensorData_t を連続したバイナリで送出 (little-endian:
//                   int16 temp(℃*100), uint16 hum(%*100), uint16 co2(ppm))
//   フッタ(JSON行): {"id":N,"dump":"end"}
// 受信側はヘッダの count*rec_size バイトを「行ではなく固定長で」読むので、バイナリ中に
// '\n'/'{' が出ても誤認しない。時刻は start_dt + i*interval で復元する。件数はFlashから取得。
static void ph_dump(int32_t id, const char *json,
                    const jsmntok_t *t, int ntok, int params)
{
    (void)json; (void)t; (void)ntok; (void)params;

    uint32_t count = W25_Count_Record();
    char b[JP_REPLY_CAP];

    // ヘッダ (JSON 1行)
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"dump\":\"begin\",\"count\":%lu,\"rec_size\":%u,"
        "\"start_dt\":%lu,\"interval\":%u}\n",
        (long)id, (unsigned long)count, (unsigned)sizeof(SensorData_t),
        (unsigned long)EM_settings.start_dt, (unsigned)EM_settings.interval);
    send_line(b);

    // レコード本体 (生バイナリ, まとめ送り)
    dump_records_binary(0, count);

    // フッタ (JSON 1行)
    snprintf(b, sizeof(b), "{\"id\":%ld,\"dump\":\"end\"}\n", (long)id);
    send_line(b);
    USB_Comm_Flush(); // フッタを確実に押し出す
}

// 範囲指定データ読み出し (dump_range): dump を「部分範囲」に限定したもの。
//   params: { "start": 先頭レコードindex, "count": 読み出す件数 }
// 用途: dump が途中で止まる問題の切り分け。PC側から小さなチャンク(例:64件)を
//       インターバルを空けて複数回要求することで、(a)分割すれば全件取れるか
//       (=連続転送/電源が原因) (b)特定の絶対indexで必ず止まるか(=フラッシュ/データが原因)
//       (c)停止点より後(例 start=400)を直接読めるか、を判定する。
//   ヘッダ(JSON行): {"id":N,"ok":true,"dump":"begin","start":S,"count":C,"total":T,
//                    "rec_size":6,"start_dt":..,"interval":..}
//     start=実際に読み出す先頭index, count=このレスポンスで送る件数(範囲クランプ後),
//     total=フラッシュ上の有効レコード総数。
//   本体          : C 個の SensorData_t を生バイナリで送出。
//   フッタ(JSON行): {"id":N,"dump":"end"}
static void ph_dump_range(int32_t id, const char *json,
                          const jsmntok_t *t, int ntok, int params)
{
    int32_t start = 0, want = 0;
    if (params >= 0)
    {
        int st = obj_get(json, t, ntok, params, "start");
        int ct = obj_get(json, t, ntok, params, "count");
        if (st >= 0) start = tok_int(json, &t[st]);
        if (ct >= 0) want  = tok_int(json, &t[ct]);
    }
    if (start < 0) start = 0;
    if (want  < 0) want  = 0;

    uint32_t total = W25_Count_Record();

    // 範囲を [0, total] にクランプ
    uint32_t s = (uint32_t)start;
    uint32_t c;
    if (s >= total)            c = 0;            // 範囲外: 0件
    else if ((uint32_t)want > (total - s)) c = total - s;
    else                       c = (uint32_t)want;

    char b[160];
    snprintf(b, sizeof(b),
        "{\"id\":%ld,\"ok\":true,\"dump\":\"begin\",\"start\":%lu,\"count\":%lu,"
        "\"total\":%lu,\"rec_size\":%u,\"start_dt\":%lu,\"interval\":%u}\n",
        (long)id, (unsigned long)s, (unsigned long)c, (unsigned long)total,
        (unsigned)sizeof(SensorData_t),
        (unsigned long)EM_settings.start_dt, (unsigned)EM_settings.interval);
    send_line(b);

    dump_records_binary(s, c); // まとめ送り

    snprintf(b, sizeof(b), "{\"id\":%ld,\"dump\":\"end\"}\n", (long)id);
    send_line(b);
    USB_Comm_Flush();
}

// コマンドテーブル (NULL 終端)
typedef struct {
    const char    *name;
    jp_handler_fn  handler;
} jp_command_t;

static const jp_command_t s_commands[] = {
    { "ping",          ph_ping          },
    { "hello",         ph_hello         },
    { "get_id",        ph_get_id        },
    { "get_battery",   ph_get_battery   },
    { "echo",          ph_echo          },
    { "start_logging", ph_start_logging },
    { "resume_logging", ph_resume_logging },
    { "get_segments",  ph_get_segments  },
    { "stop_logging",  ph_stop_logging  },
    { "set_time",      ph_set_time      },
    { "set_interval",  ph_set_interval  },
    { "get_clock_calib", ph_get_clock_calib },
    { "set_clock_calib", ph_set_clock_calib },
    { "get_correction", ph_get_correction },
    { "set_correction", ph_set_correction },
    { "co2_frc",       ph_co2_frc       },
    { "clear_memory",  ph_clear_memory  },
    { "factory_reset", ph_factory_reset },
    { "get_status",    ph_get_status    },
    { "get_diag",      ph_get_diag      },
    { "debug_fill",    ph_debug_fill    },
    { "measure",      ph_measure       },
    { "selftest",      ph_selftest      },
    { "accel",         ph_accel         },
    { "dump",          ph_dump          },
    { "dump_range",    ph_dump_range    },
    { NULL,            NULL             }
};

// ============================================================
// ディスパッチ
// ============================================================
void JP_ProcessLine(const char *line)
{
    // JSON コマンドのみ受理 ('{' 始まり以外は無視)
    if (line[0] != '{') return;

    jsmn_parser parser;
    jsmn_init(&parser);
    jsmntok_t toks[JP_MAX_TOKENS];
    int n = jsmn_parse(&parser, line, strlen(line), toks, JP_MAX_TOKENS);

    if (n < 1 || toks[0].type != JSMN_OBJECT)
    {
        reply_error(0, "parse_error");
        return;
    }

    // id を抽出 (無ければ 0)
    int32_t id = 0;
    int id_tok = obj_get(line, toks, n, 0, "id");
    if (id_tok >= 0) id = tok_int(line, &toks[id_tok]);

    // command を抽出
    int cmd_tok = obj_get(line, toks, n, 0, "command");
    if (cmd_tok < 0 || toks[cmd_tok].type != JSMN_STRING)
    {
        reply_error(id, "missing_command");
        return;
    }

    // params (任意)。あればオブジェクトであること。
    int params_tok = obj_get(line, toks, n, 0, "params");
    if (params_tok >= 0 && toks[params_tok].type != JSMN_OBJECT)
    {
        reply_error(id, "invalid_params");
        return;
    }

    // テーブル検索してディスパッチ
    for (const jp_command_t *c = s_commands; c->name != NULL; c++)
    {
        if (tok_eq(line, &toks[cmd_tok], c->name))
        {
            c->handler(id, line, toks, n, params_tok);
            return;
        }
    }

    reply_error(id, "unknown_command");
}

// ============================================================
// ラインバッファ
// ============================================================
void JP_Reset(void)
{
    s_pos = 0;
}

void JP_AppendChar(char c)
{
    if (c == '\r' || c == '\n')
    {
        if (s_pos > 0)
        {
            s_line[s_pos] = '\0';
            JP_ProcessLine(s_line);
            s_pos = 0;
        }
    }
    else if (s_pos < JP_MAX_CMD - 1)
    {
        s_line[s_pos++] = c;
    }
    else
    {
        // オーバーフロー: 壊れた行を捨ててリセット (次の行から再同期)
        s_pos = 0;
    }
}
