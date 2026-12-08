/* * File: w25q64.h
 * Author: e.togashi
 *
 * Created on December 11, 2025
 *
 * Summary:
 * Winbond W25Q128 (128M-bit / 16MB) Flashメモリ制御ドライバ
 * (旧基板の W25Q64 から変更。コマンド体系は同じなのでファイル名は w25q64 のまま)
 * SPI通信を用いてセンサデータの保存・読み出しを行う
 * 満杯停止方式 (古いデータは上書きしない) で管理する
 *
 * アドレッシング: W25Q128 は容量 16MB (24bit でちょうど全域) なので 3バイトアドレスのみ。
 * (W25Q256/512 のような 4バイトアドレスモードは非搭載。standard 3-byte address
 *  コマンド 0x03/0x02/0x20 を使用する。)
 */

#ifndef W25Q64_H
#define	W25Q64_H

#ifdef	__cplusplus
extern "C" {
#endif


#include <stdint.h>
#include <stdbool.h>

// ==========================================
// 定数定義 (内部設定)
// ==========================================
#define RECORD_SIZE      sizeof(SensorData_t) // 6バイト
#define RECS_PER_PAGE    (PAGE_SIZE / RECORD_SIZE) // 1ページのレコード数 (256/6 = 42 余り 4)
#define DATA_START_ADDR  4096 // データ領域の開始位置 (最初の4KBは管理領域として飛ばす)
#define PAGE_SIZE        256  // Flashのページサイズ
#define FLASH_TOTAL_SIZE 0x1000000 // 16MB (W25Q128 の総容量 (Byte))
// 先頭の4KBセクタ: 記録の区切りの表 (measurement.c。記録を再開するたびに1件足す)
#define SEGMENT_TABLE_ADDR 0
// 末尾の4KBセクタ: セルフテストの書き込み試験に使う (FW 3.5.0 で先頭から移した。先頭は区切りの表に使う)
#define SELFTEST_ADDR    (FLASH_TOTAL_SIZE - 4096)
#define DATA_AREA_SIZE   (FLASH_TOTAL_SIZE - DATA_START_ADDR - 4096) // データ領域 = 総容量 - 先頭と末尾の4KB
#define MAX_RECORD_COUNT ((DATA_AREA_SIZE / PAGE_SIZE) * RECS_PER_PAGE) // 保存可能な最大レコード数 (≒ 2.75M)

// データ構造体の定義 (6 bytes, packed)
//
// タイムスタンプは保持しない。計測開始日時(start_dt)と計測間隔(interval)は
// EEPROM(EM_settings)に別途記録し、各レコードの時刻は
//   時刻 = start_dt + (レコードindex) * interval
// で復元する。
//
// 空き(未書き込み)レコードの判定: 消去後のflashは全bit=1(0xFF)。humidity の実値は
// 0..10000(=0x2710 = 100.00%) なので 0xFFFF(=655.35%) は物理的にあり得ない。
// よって humidity == 0xFFFF を「空きレコード」の指標として使う (W25_Count_Record)。
typedef struct __attribute__((packed)) {
    int16_t  temperature;   // 温度     (単位: ℃ * 100)
    uint16_t humidity;      // 相対湿度 (単位: % * 100)  ※空き判定に使用 (0xFFFF=空き)
    uint16_t co2_ppm;       // CO2濃度  (単位: ppm)。CO2_INVALID なら欠測(計測失敗)レコード
} SensorData_t;

// 欠測(計測失敗)マーカー: co2_ppm がこの値のレコードは無効。実在しないppm値を使う。
// 計測失敗時もこの値で1レコード書き込むことで「時刻 = start_dt + index*interval」の
// index と時刻の対応をズラさない (1区間=1レコードを保つ)。humidity は 0xFFFF(空き判定値)
// 以外(=0)にして件数にカウントされるようにする。
#define CO2_INVALID  0xFFFFu
// CO2なし版(STCC4 非実装)のレコードの co2_ppm。温湿度は有効。
#define CO2_NONE     0xFFFEu
// 加速度計 (SC7A20H, 基板3.2) を載せた CO2なし版の co2_ppm: MOTION_FLAG | 動いていた割合
// (その記録間隔のうち動きを検出した秒の割合。0..MOTION_FULL = 0.00..100.00%)。
// CO2 の ppm は MOTION_FLAG 未満に収める (STCC4 の上限は 32000ppm) ので見分けられる。
#define MOTION_FLAG  0x8000u
#define MOTION_FULL  10000u
#define CO2_MAX      0x7FFFu
// 閾値を決めるための試験モード (start_logging の "motion_raw":true): MOTION_RAW_FLAG | 最大 << 7 | 平均。
// 最大: 記録間隔のうち、高域通過フィルタ後の加速度 (各サンプルの3軸の絶対値の最大) の最大 [16mg]、0..127。
// 平均: 同じ値の平均 [4mg]、0..125。0xFFFE/0xFFFF (CO2_NONE/CO2_INVALID) と重ならないよう 125 で止める。
#define MOTION_RAW_FLAG     0xC000u
#define MOTION_RAW_PEAK_MAX 127u
#define MOTION_RAW_MEAN_MAX 125u
// 形式 SEG_FORMAT_MOTION2 の区切り (measurement.h) の co2_ppm: 割合 << 8 | 強さ。
// 割合: 記録間隔のうち動きを検出した秒の割合 (0..MOTION2_FRAC_FULL = 0..100%、0.5% 刻み)。
// 強さ: 高域通過フィルタ後の加速度 (各サンプルの3軸の絶対値の最大) の平均を対数で表した値。
//   平均 [mg] = MOTION2_MG_BASE × 2^(強さ / MOTION2_STEPS)。0..255 = 4mg〜約1000mg (1段 約2.2%)。
// 割合は 200 以下なので上位8ビットが 0xFF になることはなく、CO2_NONE / CO2_INVALID と重ならない。
#define MOTION2_FRAC_FULL  200u
#define MOTION2_MG_BASE    4.0f
#define MOTION2_STEPS      32.0f

/**
 * @brief レコード番号をもとにアドレスを出力する
 * @param index レコード番号
 * @return アドレス
 */
uint32_t W25_GetAddressFromRecordIndex(uint32_t index);

/**
 * @brief 指定した物理アドレスの4KBセクタを消去する
 * @param address 物理アドレス (4096の倍数)
 */
void W25_SectorErase(uint32_t address);

/**
 * @brief 指定した物理アドレスの64KBブロックを消去する (typ 150ms、最大 2秒)
 * @param address 物理アドレス (65536の倍数)
 */
void W25_BlockErase(uint32_t address);

/**
 * @brief 書き込み・消去の完了待ちの間に繰り返し呼ぶ関数を登録する (NULL で解除)。
 *        USB のポーリングを続けるのに使う。
 */
void W25_SetBusyHook(void (*hook)(void));

/**
 * @brief チップ全体を消去する (Chip Erase, 0xC7)。
 *        BUSY ビットが 0 になるまで blocking で待つため、typ 約 20 秒〜最大 100 秒戻らない。
 *        通常運用では呼ばない (erase_flash コマンドからのみ呼ばれる)。
 */
void W25_ChipErase(void);

/**
 * @brief 指定したアドレスから任意のバイト数を読み出す (生データ読み出し)
 * @param address 物理アドレス
 * @param buffer  読み出し先バッファ
 * @param len     読み出しバイト数
 * @return true:成功, false:タイムアウト等のエラー
 */
bool W25_ReadData(uint32_t address, uint8_t *buffer, uint16_t len);

/**
 * @brief 消去済みの領域に任意のバイト列を書き込む (Page Program)。1ページ (256バイト) をまたがないこと。
 * @return true:成功, false:範囲外・タイムアウト
 */
bool W25_WriteData(uint32_t address, uint8_t *data, uint16_t len);

/**
 * @brief レコード番号(index)を指定してデータを書き込む。
 * 内部で必要に応じてセクタ消去も実行する。
 * @param recordIndex 0から始まる通し番号
 * @param data        書き込むデータ構造体へのポインタ
 * @return true:成功, false:タイムアウト等のエラー
 */
bool W25_WriteRecord(uint32_t recordIndex, SensorData_t *data);

/**
 * @brief レコード番号(index)を指定してデータを読み出す。
 * @param recordIndex 0から始まる通し番号
 * @param data        読み出しデータを格納する構造体へのポインタ
 * @return true:成功, false:タイムアウト等のエラー
 */
bool W25_ReadRecord(uint32_t recordIndex, SensorData_t *data);

/**
 * @brief Flashの1ページ(256バイト)分を直接読み出す
 * @param pageIndex ページ番号 (注意：レコード番号ではない)
 * @param buffer    読み出し先バッファ (最低256バイト必要)
 * @return true:成功, false:タイムアウト等のエラー
 */
bool W25_ReadOnePage(uint32_t pageIndex, uint8_t *buffer);


/**
 * @brief JEDEC ID (0x9F) を読み出す。id[0]=メーカ, id[1]=メモリタイプ, id[2]=容量。
 *        Winbond は id[0]==0xEF。SPI疎通とチップ存在の確認用(非破壊)。
 * @return true:応答あり(0x00/0xFF以外), false:未接続/異常
 */
bool W25_ReadJEDECID(uint8_t id[3]);

/**
 * @brief フラッシュの write/read/verify セルフテスト。末尾の4KB (SELFTEST_ADDR, データ領域外)を
 *        スクラッチに使うので保存データと区切りの表は消さない。消去→パターン書込→読出→照合。
 * @return true:一致(書込/読出/消去OK), false:不一致/失敗
 */
bool W25_SelfTest(void);

/**
 * @brief Power-down モードにする (待機電流を下げる)。以降は W25_ReleasePowerDown() まで命令を受け付けない。
 */
void W25_PowerDown(void);

/**
 * @brief Power-down から復帰する。Power-down 中でなくても送ってよい。
 *        MCU をリセットしてもフラッシュは Power-down のままなので、起動時に必ず呼ぶ。
 */
void W25_ReleasePowerDown(void);

/**
 * @brief 保存済み(有効)レコードの件数を返す。
 *        書き込みは index 0 から連番の満杯停止方式なので、有効レコードは flash 先頭から
 *        連続して並ぶ。「最初に空き(humidity==0xFFFF)になる index」を二分探索で求め、
 *        それを件数として返す (= 次に書き込むべき index)。
 * @return 有効レコード数 (0 〜 MAX_RECORD_COUNT)
 */
uint32_t W25_Count_Record(void);

#ifdef	__cplusplus
}
#endif

#endif	/* W25Q64_H */

