/* 
 * File:   main.h
 * Author: e.togashi
 *
 * Created on 2025/12/13, 10:13
 */

#ifndef MAIN_H
#define	MAIN_H

#ifdef	__cplusplus
extern "C" {
#endif
    
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "w25q64.h" //内蔵フラッシュ

uint16_t getBatteryVoltage_mV(void);

// USB 接続の検出ピン (UDTC) の電圧 [mV]。本当に接続されていれば約 3.3V (ADC の上限)、
// D+ のプルアップの回り込みなら約 1.6V。get_diag でも返す。
uint16_t getUdtcVoltage_mV(void);

// ms ミリ秒待つ。USB 通信中は、待つ間も USB のポーリングを続ける
// (止めると、その間に来たバスリセットの処理が遅れてホストから切断に見える)。
// 記録中・待機中 (USB を止めている) はただ待つ。センサの計測待ちなど 10ms 以上の待ちに使う。
void Wait_ms(uint16_t ms);

bool isLowBattery(void);

// 機体固有ID (AVRシリコンシリアル由来, 読み取り専用)
uint32_t Device_GetID(void);
    
void showError(short int errNum);

void oneSecHandler(void);

void rstButtonHandler(void);
void udtcHandler(void);

// 時計の補正 [ppm] (正=水晶が速い)。RTC に設定する (保存はしない)
void Clock_SetCalib(int8_t ppm);
int8_t Clock_GetCalib(void);

void executeSecondlyTask(void);

// ロギング(計測)モードの開始/停止と状態取得 (USBコマンドから制御)
void setLoggingActive(bool on);
bool getLoggingActive(void);
// 記録の開始。append=false: データを消して先頭から、true: データを残して続きから
void startLogging(bool append);

// 続きから記録する (resume_logging と、USB を抜いた後の自動の再開)。戻り値は LOGGING_*
#define LOGGING_OK            0
#define LOGGING_ERR_TIME      1   // 時計が未設定
#define LOGGING_ERR_FULL      2   // メモリが満杯
#define LOGGING_ERR_SEGMENTS  3   // 区切りの表が満杯
#define LOGGING_ERR_WRITE     4   // 区切りの書き込みに失敗
#define LOGGING_ERR_SEC       5   // 記録間隔が 0
int8_t Logging_Resume(uint16_t sec);
// USB を抜いたら続きから記録するか (記録中に USB を挿したとき true のまま残る)
bool Logging_WillResume(void);

// 時計が合わせてあるとみなす下限 (2023-11-15)。リセット直後の時計は 0 から進むので、これより前なら未設定
#define CLOCK_VALID_MIN  1700000000UL

// ソフトウェア時計 (UNIX epoch秒) の設定/取得
void     Clock_Set(uint32_t epoch);
uint32_t Clock_Get(void);

// 不具合の調査用の記録 (get_diag コマンドで返す)。起動ごとに 0 から数える (RAM はリセットで消される)。
typedef struct {
    uint16_t magic;       // 有効な記録である印
    uint8_t  rstfr;       // 今回の起動のリセット要因 (RSTCTRL.RSTFR。ブートローダが消していれば 0)
    int8_t   usb_err;     // USB スタックが最後に止まったときのエラーコード (RETURN_CODE_t。無ければ 0)
    uint8_t  usb_errs;    // USB スタックが止まって作り直した回数
    uint8_t  wdt_resets;  // 今回の起動がウォッチドッグのリセットなら 1
    uint8_t  checks;      // 抜けの確認をした回数 (このうち detach したのは detaches 回)
    uint8_t  detaches;    // 抜けの確認で detach して UDTC を読んだ回数
    uint16_t bus_resets;  // USB のバスリセットの回数
    uint16_t suspends;    // USB の Suspend の回数
    uint16_t resumes;     // USB の Resume の回数
    uint16_t class_reqs;  // ホストからのクラス要求 (ポートを開く・閉じるときに来る) の回数
} Diag_t;
Diag_t *Diag_Get(void);

#ifdef	__cplusplus
}
#endif

#endif	/* MAIN_H */

