#include "measurement.h"
#include "stcc4.h"
#include "w25q64.h"
#include "i2c_master.h"
#include "crc.h"
#include "main.h"    // Wait_ms
#include "mcc_generated_files/timer/delay.h"
#include <avr/wdt.h> // wdt_reset
#include <math.h>    // logf (揺れの強さの対数)

// STCC4 single-shot 計測の完了待ち時間 [ms] (datasheet: 約500ms)
#define STCC4_SINGLE_SHOT_MS  500

// 次に書き込むレコード index (= 有効レコード数)
uint32_t rec_latest = 0;

// single-shot をトリガ済みか (= 読み出し待ち)
static bool s_pending = false;

// STCC4を初期化済みか (USB通信モードでの live計測/セルフテスト用)。
static bool s_sensor_inited = false;

// 記録中か (= フラッシュを書き込みの合間に Power-down にするか)。Measurement_SetFlashSleep で切り替える。
static bool s_flash_sleep = false;

// CO2センサ(STCC4)を実装しているか。初期化時に I2C の応答で判定する。
// CO2なし版は STCC4 を実装せず、R7・R8(0Ω)で温湿度センサ(SHT40)をホストのI2Cに直結する。
static bool s_has_co2 = true;

// 初期化してから成功した CO2 の single-shot 計測の回数 (FRC の前提条件の確認用。上限で止める)
static uint8_t s_co2_shots = 0;

// STCC4 を sleep にしているか (次のトリガの前に起こす)
static bool s_sensor_sleeping = false;

// <editor-fold defaultstate="collapsed" desc="SHT4x (CO2なし版で直接読む温湿度センサ)">

#define SHT4X_ADDRESS     0x44  // SHT40-AD1B
#define SHT4X_CMD_MEASURE 0xFD  // 高精度で1回計測
#define SHT4X_MEASURE_MS  10    // 計測完了までの待ち時間 (datasheet max 8.3ms)

static bool SHT4X_isConnected(void)
{
    return I2C_IsConnected(SHT4X_ADDRESS);
}

static bool SHT4X_trigger(void)
{
    const uint8_t cmd = SHT4X_CMD_MEASURE;
    return I2C_Write(SHT4X_ADDRESS, &cmd, 1);
}

// 計測結果(温度・湿度 各2バイト+CRC)を読む。湿度は 0..100% にクランプする。
static bool SHT4X_read(float *temperature, float *humidity)
{
    uint8_t buf[6];
    if (!I2C_Read(SHT4X_ADDRESS, buf, sizeof(buf))) return false;
    if (CRC_calc8(&buf[0], 2) != buf[2] || CRC_calc8(&buf[3], 2) != buf[5]) return false;

    uint16_t rawT = ((uint16_t)buf[0] << 8) | buf[1];
    uint16_t rawH = ((uint16_t)buf[3] << 8) | buf[4];
    *temperature = -45.0f + 175.0f * (float)rawT / 65535.0f;
    float h = -6.0f + 125.0f * (float)rawH / 65535.0f;
    if (h < 0.0f) h = 0.0f;
    if (h > 100.0f) h = 100.0f;
    *humidity = h;
    return true;
}

// </editor-fold>

// <editor-fold defaultstate="collapsed" desc="SC7A20H (基板3.2 の加速度計。動いているか置いてあるかだけを見る)">

// I2C アドレスは SDO で決まる (未接続/High = 0x19、Low = 0x18)。基板3.2 は未接続。
#define SC7A_ADDR_SDO_HI  0x19
#define SC7A_ADDR_SDO_LO  0x18
#define SC7A_WHO_AM_I     0x0F
#define SC7A_ID           0x11
#define SC7A_CTRL_REG1    0x20
#define SC7A_CTRL_REG2    0x21
#define SC7A_CTRL_REG3    0x22
#define SC7A_CTRL_REG4    0x23
#define SC7A_CTRL_REG5    0x24
#define SC7A_AOI1_CFG     0x30   // 続けて 0x31 AOI1_SRC、0x32 AOI1_THS、0x33 AOI1_DURATION
#define SC7A_AOI1_THS     0x32
#define SC7A_AOI1_DUR     0x33
#define SC7A_OUT_X_L      0x28   // 続けて OUT_X_H, OUT_Y_L, OUT_Y_H, OUT_Z_L, OUT_Z_H
#define SC7A_AUTO_INC     0x80   // サブアドレスの最上位ビット: 連続読み書きでアドレスを進める

// 設定 (士蘭微電子 SC7A20H 说明书 版本0.7 の 12 章)
#define SC7A_REG1_RUN     0x2F   // ODR 12.5Hz、低消費電力モード (LPen)、XYZ 有効
#define SC7A_REG1_OFF     0x00   // 電源断 (0.5uA)
#define SC7A_REG2_HPF     0x11   // AOI1 に高域通過フィルタ (HPIS1)、遮断 0.32Hz@12.5Hz (HPCF=01)。重力 (向き) を除き、動きだけを見る
#define SC7A_REG3_INT1    0x40   // AOI1 を INT1 ピンにも出す (基板3.2 は PD1 へ。今は使わず I2C で読む)
#define SC7A_REG4_2G      0x00   // ±2g
#define SC7A_REG5_LATCH   0x08   // AOI1 の検出を読むまで保持 (LIR_INT1)
#define SC7A_CFG_OR_HIGH  0x2A   // X・Y・Z のどれかが閾値を超えたら (OR、各軸の高イベント)
#define SC7A_SRC_IA       0x40   // AOI1_SRC: 検出あり

// 揺れの大きさを測るための FIFO の設定 (FW 3.7.0〜 は常に使う。揺れの強さの記録と、試験モード)
#define SC7A_FIFO_CTRL    0x2E
#define SC7A_FIFO_SRC     0x2F
#define SC7A_REG2_HPF_FDS 0x19   // SC7A_REG2_HPF + FDS: 高域通過フィルタを通したデータを出力レジスタと FIFO にも出す
#define SC7A_REG5_FIFO    0x48   // SC7A_REG5_LATCH + FIFO_EN
#define SC7A_FIFO_STREAM  0x80   // Stream モード (満杯なら古いものから捨てる)
#define SC7A_FIFO_FSS     0x1F   // FIFO_SRC: 溜まっている組数
#define SC7A_FIFO_EMPTY   0x20
#define SC7A_FIFO_DATA    0x69   // 読むと FIFO から X・Y・Z の順に取り出せる (続けて読めば次の組へ進む)
#define SC7A_REG3_FIFO8   0x01   // CTRL_REG3 の FIFO_MODE: FIFO_DATA を1組3バイト (各軸の上位8ビット) にする
#define SC7A_FIFO_MAX     32     // FIFO に溜められる組数

/// 動きと見なす加速度の変化の閾値 (1 = 16mg @±2g)。AOI1 は閾値を「超えた」ときに検出する。
/// カバンに入れて持ち歩いた試験 (2026-12-07〜08、1秒ごと) で、超えた秒の割合は
/// 静止 0〜0.7%、電車 11〜19%、歩行 99〜100% (閾値 64mg では静止でも 3〜5%)。
#define MOTION_THS        8      // 128mg

static uint8_t  s_accel_addr = 0;  // 0 = 加速度計なし
static uint16_t s_motion_n   = 0;  // 今の記録間隔で見た秒数
static uint16_t s_motion_hit = 0;  // そのうち動きを検出した秒数

// 高域通過フィルタ後の加速度 (各サンプルの3軸の絶対値の最大) の最大と合計。記録間隔ごとに数え直す。
// 通常は平均を「揺れの強さ」として記録し、試験モード (s_motion_raw) では最大と平均を記録する
static bool     s_motion_raw = false;
static bool     s_last_ok = true;   // 直前の保存で計測できたか (Measurement_LastOk)
static uint8_t  s_raw_peak   = 0;  // 最大 [16mg]
static uint32_t s_raw_sum    = 0;  // 合計 [16mg]
static uint16_t s_raw_n      = 0;  // サンプル数

static bool sc7aWrite(uint8_t reg, uint8_t val)
{
    const uint8_t b[2] = { reg, val };
    return I2C_Write(s_accel_addr, b, sizeof(b));
}

static bool sc7aRead(uint8_t reg, uint8_t *buf, uint8_t n)
{
    uint8_t sub = (n > 1) ? (uint8_t)(reg | SC7A_AUTO_INC) : reg;
    return I2C_WriteRead(s_accel_addr, &sub, 1, buf, n);
}

// FIFO に溜まったサンプルを全部読み、最大と合計に足す (毎秒)。
// 組数を FIFO_SRC で調べ、FIFO_DATA (0x69) を組数×3 バイト、1回の I2C 通信でまとめて読む
// (1組ずつ OUT_X_L..OUT_Z_H を読むと、毎秒12回あまりの通信で CPU が約20ms 起きたままになり、
// 平均電流が約50uA 増えた)。FIFO_MODE=1 で1組は3バイト (各軸の上位8ビット = 低消費電力モードの値)。
// FIFO_DATA は自動で次へ進むので、サブアドレスの連続読みのビット (SC7A_AUTO_INC) は付けない。
static void accelDrainFifo(void)
{
    static uint8_t buf[SC7A_FIFO_MAX * 3];
    uint8_t src;
    for (uint8_t guard = 0; guard < 2; guard++) // 読む間に溜まった分のため、もう1回まで
    {
        if (!sc7aRead(SC7A_FIFO_SRC, &src, 1) || (src & SC7A_FIFO_EMPTY)) return;
        uint8_t k = src & SC7A_FIFO_FSS;
        if (k == 0) k = SC7A_FIFO_MAX; // 空でなく FSS が 0 なら満杯 (32組)
        const uint8_t sub = SC7A_FIFO_DATA;
        if (!I2C_WriteRead(s_accel_addr, &sub, 1, buf, (size_t)k * 3)) return;
        for (uint8_t i = 0; i < k; i++)
        {
            uint8_t m = 0;
            for (uint8_t a = 0; a < 3; a++)
            {
                int8_t v = (int8_t)buf[i * 3 + a];
                uint8_t u = (v < 0) ? (uint8_t)(-(int16_t)v) : (uint8_t)v;
                if (u > m) m = u;
            }
            if (m > s_raw_peak) s_raw_peak = m;
            s_raw_sum += m;
            if (s_raw_n < 0xFFFF) s_raw_n++;
        }
    }
}

// 加速度計を探し、見つかれば動きの検出を始める。無ければ s_accel_addr = 0。
static void accelInit(void)
{
    static const uint8_t addrs[2] = { SC7A_ADDR_SDO_HI, SC7A_ADDR_SDO_LO };
    s_accel_addr = 0;
    s_motion_n = s_motion_hit = 0;
    for (uint8_t i = 0; i < sizeof(addrs); i++)
    {
        if (!I2C_IsConnected(addrs[i])) continue;
        s_accel_addr = addrs[i];
        uint8_t id = 0;
        if (sc7aRead(SC7A_WHO_AM_I, &id, 1) && id == SC7A_ID) break;
        s_accel_addr = 0;
    }
    if (s_accel_addr == 0) return;

    // 高域通過フィルタ後のデータを FIFO に溜め、揺れの強さを測る。動きの検出 (AOI1) も同じフィルタを通す
    bool ok = sc7aWrite(SC7A_CTRL_REG1, SC7A_REG1_OFF)
           && sc7aWrite(SC7A_FIFO_CTRL, 0)  // Bypass にして FIFO を空にする
           && sc7aWrite(SC7A_CTRL_REG2, SC7A_REG2_HPF_FDS)
           && sc7aWrite(SC7A_CTRL_REG3, SC7A_REG3_INT1 | SC7A_REG3_FIFO8)
           && sc7aWrite(SC7A_CTRL_REG4, SC7A_REG4_2G)
           && sc7aWrite(SC7A_CTRL_REG5, SC7A_REG5_FIFO)
           && sc7aWrite(SC7A_FIFO_CTRL, SC7A_FIFO_STREAM)
           && sc7aWrite(SC7A_AOI1_THS, MOTION_THS)
           && sc7aWrite(SC7A_AOI1_DUR, 0)
           && sc7aWrite(SC7A_AOI1_CFG, SC7A_CFG_OR_HIGH)
           && sc7aWrite(SC7A_CTRL_REG1, SC7A_REG1_RUN);
    if (!ok) { s_accel_addr = 0; return; }
    Wait_ms(200); // 高域通過フィルタが落ち着くのを待ち、起動直後の検出を読み捨てる (USB 通信中はポーリングを続ける)
    uint8_t b[2];
    (void)sc7aRead(SC7A_AOI1_CFG, b, sizeof(b));
    accelDrainFifo(); // 起動直後のサンプルも捨てる
    s_raw_peak = 0; s_raw_sum = 0; s_raw_n = 0;
}

// 前回読んでから動きを検出したか。-1: 読めなかった
static int8_t accelMoved(void)
{
    // AOI1_CFG と AOI1_SRC を続けて読む。読むと検出の保持が解ける
    // (说明书は「配置寄存器を読むと解ける」とも読めるので、両方読んでおく)
    uint8_t b[2];
    if (!sc7aRead(SC7A_AOI1_CFG, b, sizeof(b))) return -1;
    return (b[1] & SC7A_SRC_IA) ? 1 : 0;
}

// 加速度計を電源断にする (待機に入る前)。判定前でも呼べるよう、両方のアドレスに送る (無ければ応答が無いだけ)
static void accelPowerDown(void)
{
    static const uint8_t addrs[2] = { SC7A_ADDR_SDO_HI, SC7A_ADDR_SDO_LO };
    for (uint8_t i = 0; i < sizeof(addrs); i++)
    {
        const uint8_t b[2] = { SC7A_CTRL_REG1, SC7A_REG1_OFF };
        (void)I2C_Write(addrs[i], b, sizeof(b));
    }
}

bool Measurement_HasMotion(void)
{
    return s_accel_addr != 0;
}

void Measurement_SetMotionRaw(bool on)
{
    s_motion_raw = on;
}

bool Measurement_GetMotionRaw(void)
{
    return s_motion_raw;
}

void Measurement_MotionPoll(void)
{
    if (s_accel_addr == 0) return;
    accelDrainFifo();
    int8_t m = accelMoved();
    if (m < 0 || s_motion_n == 0xFFFF) return;
    s_motion_n++;
    if (m) s_motion_hit++;
}

void Measurement_MotionReset(void)
{
    s_motion_n = s_motion_hit = 0;
    s_raw_peak = 0; s_raw_sum = 0; s_raw_n = 0;
}

// 試験用 (USB 接続中の確認): start なら試験モードにして加速度計を設定し直す。
// FIFO を読み、前回からの サンプル数・最大 [16mg]・平均 [4mg] を返して数え直す。
bool Measurement_AccelRawDebug(bool start, uint16_t *n, uint8_t *peak, uint16_t *mean4)
{
    if (start) { s_motion_raw = true; accelInit(); }
    if (s_accel_addr == 0 || !s_motion_raw) return false;
    accelDrainFifo();
    *n = s_raw_n;
    *peak = s_raw_peak;
    *mean4 = s_raw_n ? (uint16_t)((s_raw_sum * 4 + s_raw_n / 2) / s_raw_n) : 0;
    s_raw_peak = 0; s_raw_sum = 0; s_raw_n = 0;
    return true;
}

int8_t Measurement_MotionNow(void)
{
    if (s_accel_addr == 0) return -1;
    return accelMoved();
}

// 試験用: 今の加速度 (低消費電力モードは 8bit、±2g で 16mg/LSB) と、前回読んでから動きを検出したか。
// ths が 1..127 なら AOI1 の閾値をその値に変える (RAM のみ。次の初期化で MOTION_THS に戻る)。
bool Measurement_AccelDebug(int16_t ths, int8_t xyz[3], int8_t *moved, uint8_t *ths_now)
{
    static uint8_t s_ths = MOTION_THS;
    if (s_accel_addr == 0) return false;
    if (ths >= 1 && ths <= 127)
    {
        if (!sc7aWrite(SC7A_AOI1_THS, (uint8_t)ths)) return false;
        s_ths = (uint8_t)ths;
    }
    uint8_t b[6];
    if (!sc7aRead(SC7A_OUT_X_L, b, sizeof(b))) return false;
    xyz[0] = (int8_t)b[1]; xyz[1] = (int8_t)b[3]; xyz[2] = (int8_t)b[5];
    *moved = accelMoved();
    *ths_now = s_ths;
    return true;
}

uint8_t Measurement_RecordFormat(void)
{
    return (!s_has_co2 && s_accel_addr != 0 && !s_motion_raw) ? SEG_FORMAT_MOTION2 : SEG_FORMAT_LEGACY;
}

// 揺れの強さ (平均 [mg]) を対数の 0..255 にする (w25q64.h の MOTION2_*)
static uint8_t motionIntensityCode(float mg)
{
    if (mg <= MOTION2_MG_BASE) return 0;
    float c = logf(mg / MOTION2_MG_BASE) * (MOTION2_STEPS / 0.69314718f) + 0.5f;
    return (c >= 255.0f) ? 255 : (uint8_t)c;
}

// 記録の co2_ppm 欄に入れる値 (CO2なし版)。加速度計があれば 動いていた割合 << 8 | 揺れの強さ
// (SEG_FORMAT_MOTION2)、無ければ CO2_NONE。呼ぶと次の記録間隔のために数え直す。
// 試験モードでは MOTION_RAW_FLAG | 最大 [16mg] << 7 | 平均 [4mg] (w25q64.h)。
static uint16_t motionField(void)
{
    uint16_t v = CO2_NONE;
    if (s_accel_addr != 0 && s_motion_raw)
    {
        if (s_raw_n > 0)
        {
            uint8_t  pk = (s_raw_peak > MOTION_RAW_PEAK_MAX) ? MOTION_RAW_PEAK_MAX : s_raw_peak;
            uint32_t mn = (s_raw_sum * 4 + s_raw_n / 2) / s_raw_n;
            if (mn > MOTION_RAW_MEAN_MAX) mn = MOTION_RAW_MEAN_MAX;
            v = (uint16_t)(MOTION_RAW_FLAG | ((uint16_t)pk << 7) | (uint16_t)mn);
        }
    }
    else if (s_accel_addr != 0 && s_motion_n > 0)
    {
        uint16_t frac = (uint16_t)(((uint32_t)s_motion_hit * MOTION2_FRAC_FULL + s_motion_n / 2) / s_motion_n);
        uint8_t code = s_raw_n ? motionIntensityCode((float)s_raw_sum * 16.0f / (float)s_raw_n) : 0;
        v = (uint16_t)((frac << 8) | code);
    }
    Measurement_MotionReset();
    return v;
}

// </editor-fold>

// 計測トリガ/読み出しを、CO2あり版(STCC4)とCO2なし版(SHT4x直結)で振り分ける。
// CO2なし版の co2 は CO2_NONE を返す。
static bool sensorRead(uint16_t *co2, float *temperature, float *humidity);

static bool sensorTrigger(void)
{
    if (!s_has_co2) return SHT4X_trigger();
    if (s_sensor_sleeping)
    {
        STCC4_exitSleep(); // 5ms 待って idle に戻る
        s_sensor_sleeping = false;
    }
    return STCC4_measureSingleShot();
}

void Measurement_SensorSleep(void)
{
    // 計測の合間は STCC4 を sleep にする (idle 55uA → sleep 1uA。datasheet 3.4.6 の推奨手順)。
    // 補償値や自動校正 (ASC) の状態は sleep 中も保たれる。次のトリガで自動的に起こす。
    if (!s_has_co2 || s_sensor_sleeping) return;
    if (STCC4_enterSleep()) s_sensor_sleeping = true;
}

void Measurement_SensorPowerDown(void)
{
    // 待機に入る前に呼ぶ。STCC4 は電源投入後 idle (55uA) で待つので、CO2あり/なしの判定前でも
    // sleep 命令を送っておく (CO2なし版は応答が無いだけ)。
    (void)STCC4_enterSleep();
    s_sensor_sleeping = true;
    accelPowerDown(); // 加速度計 (基板3.2) も止める (記録中の 12.5Hz 動作のままだと数uA 流れる)
    s_sensor_inited = false; // 次に使うときは起こして初期化し直す
}

// トリガ済みの計測結果を読み捨てる
static void discardPending(void)
{
    if (!s_pending) return;
    s_pending = false;
    uint16_t co2;
    float t, h;
    (void)sensorRead(&co2, &t, &h);
}

void Measurement_WarmupShot(void)
{
    discardPending();
    Measurement_Trigger();
}

static bool sensorRead(uint16_t *co2, float *temperature, float *humidity)
{
    if (s_has_co2)
    {
        if (!STCC4_readMeasurement(co2, temperature, humidity)) return false;
        if (*co2 > CO2_MAX) *co2 = CO2_MAX; // 加速度計の記録 (MOTION_FLAG 以上) と見分けるため
        return true;
    }
    *co2 = CO2_NONE;
    return SHT4X_read(temperature, humidity);
}

// STCC4 をソフトリセットし、応答の有無で CO2あり/なし を判定する。
static void initSensor(void)
{
    // sleep 中の STCC4 はソフトリセットにも応答しないので、先に起こす
    // (起こさないと、前回の記録で sleep にしたままのセンサを「CO2なし」と誤判定する)
    STCC4_exitSleep();
    s_sensor_sleeping = false;
    // STCC4 ソフトリセット (general call) で既知の状態にする
    STCC4_initialize();
    DELAY_milliseconds(10);
    s_has_co2 = STCC4_isConnected();
    s_co2_shots = 0;
    // 加速度計 (基板3.2) があれば動きの検出を始める。基板3.1 には無い (応答が無いので s_accel_addr = 0)
    accelInit();
    s_sensor_inited = true; // 初期化済みとして記録
}

void Measurement_SetFlashSleep(bool on)
{
    s_flash_sleep = on;
    if (on) W25_PowerDown();
    else    W25_ReleasePowerDown();
}

// 1レコードを書き込む。記録中は書き込みの間だけフラッシュを起こし、終わったら Power-down に戻す
// (W25_WriteRecord は書き込み完了を待ってから戻るので、直後の Power-down は受け付けられる)。
static bool writeRecord(uint32_t index, SensorData_t *rec)
{
    if (s_flash_sleep) W25_ReleasePowerDown();
    bool ok = W25_WriteRecord(index, rec);
    if (s_flash_sleep) W25_PowerDown();
    return ok;
}

void Measurement_Initialize(void)
{
    initSensor();

    s_pending = false; // 読み出し待ちをクリア (セッション開始時の整合)

    // Flash に保存済みのレコード数を復元 → 次の書き込み位置
    rec_latest = W25_Count_Record();
}

void Measurement_EnsureSensor(void)
{
    // まだ初期化していなければソフトリセットで idle にする。2回目以降は何もしない
    // (毎回ソフトリセットすると bypass位相で CO2 が 390ppm を返すため避ける)。
    if (!s_sensor_inited) initSensor();
}

bool Measurement_SensorConnected(void)
{
    return s_has_co2 ? STCC4_isConnected() : SHT4X_isConnected();
}

bool Measurement_HasCO2(void)
{
    return s_has_co2;
}

bool Measurement_LiveSample(SensorData_t *out)
{
    Measurement_EnsureSensor();
    return Measurement_Sample(out); // single-shot → 500ms待ち → 読み出し (Flash保存なし)
}

bool Measurement_StartConditioning(void)
{
    // CMD 送信のみ (即 return)。以降 約22秒はセンサが他コマンドを受け付けないため、
    // 呼び出し側が MEASUREMENT_CONDITIONING_SEC 秒待ってから計測を始めること。
    // Measurement_Initialize() (ソフトリセット=idle) の直後に呼ぶ前提。
    if (!s_has_co2) return false; // CO2なし版は不要
    return STCC4_performConditioning();
}

bool Measurement_FactoryReset(void)
{
    // まず general-call ソフトリセットで既知の idle 状態に戻す (sleep中や計測中でも確実に
    // コマンドを受け付けさせるため)。STCC4_initialize() 内で 10ms 待機する。
    STCC4_initialize();
    // 工場出荷リセット (CMD送信→90ms→応答0x0000を確認)。センサ内部の校正値等を初期化する。
    return STCC4_performFactoryReset();
}

FrcResult Measurement_ForcedRecalibration(uint16_t ppm, int16_t *correction)
{
    Measurement_EnsureSensor();
    if (!s_has_co2) return FRC_NO_CO2;
    // single shot の後、センサは idle のまま (sleep にしない) なので、そのまま FRC を送れる
    if (s_co2_shots < FRC_MIN_SAMPLES) return FRC_NOT_READY;
    if (!STCC4_performForcedRecalibration(ppm, correction)) return FRC_FAILED;
    if ((uint16_t)*correction == 0xFFFF) return FRC_FAILED; // センサが失敗を返した
    s_co2_shots = 0; // 次の FRC にはまた 30 回の計測が要る
    return FRC_OK;
}

bool Measurement_Sample(SensorData_t *out)
{
    uint16_t co2;
    float    temp_c;   // 温度 [℃]
    float    humi_pct; // 相対湿度 [%RH]

    // single-shot 計測をトリガ → 完了待ち → 結果読み出し
    if (!sensorTrigger()) return false;
    // USB 通信中 (measure・selftest) は、待つ間も USB のポーリングを続ける
    if (s_has_co2) Wait_ms(STCC4_SINGLE_SHOT_MS);
    else           Wait_ms(SHT4X_MEASURE_MS);
    if (!sensorRead(&co2, &temp_c, &humi_pct)) return false;
    if (s_has_co2 && s_co2_shots < 255) s_co2_shots++;

    // float → 固定小数点へ変換 (四捨五入)
    //  温度: ℃ * 100  (int16, 例 23.45℃ → 2345)
    out->temperature = (int16_t)(temp_c * 100.0f + (temp_c >= 0.0f ? 0.5f : -0.5f));
    //  湿度: % * 100   (uint16, 0..10000)。STCC4_readMeasurement 側で 0..100% に
    //        クランプ済みなので 0xFFFF(=空きレコード判定値) には決してならない。
    out->humidity    = (uint16_t)(humi_pct * 100.0f + 0.5f);
    //  CO2: ppm をそのまま
    out->co2_ppm     = co2;

    return true;
}

bool Measurement_Record(void)
{
    // 満杯停止: これ以上は古いデータを上書きしない
    if (rec_latest >= MAX_RECORD_COUNT) return false;

    SensorData_t rec;
    if (!Measurement_Sample(&rec)) return false;
    if (!writeRecord(rec_latest, &rec)) return false;

    rec_latest++;
    return true;
}

// ====== 非ブロッキング計測 ======

bool Measurement_Trigger(void)
{
    if (!sensorTrigger()) return false; // I2Cコマンドのみ。即return
    s_pending = true;
    return true;
}

bool Measurement_IsPending(void)
{
    return s_pending;
}

void Measurement_ClearData(void)
{
    // 既存データの件数を調べ、使用済みの領域だけを消去する。
    //  ・末尾から先頭へ消す。件数は「先頭から連続した有効レコード」を二分探索で数えるので
    //    (W25_Count_Record)、先頭から消すと、途中で電源が落ちた後に少し記録したとき、消し残した
    //    古いデータを有効と数えてしまう。末尾から消せば、残るのは常に先頭から連続したデータになる。
    //  ・64KB ブロックがまるごと使用済みならブロック消去 (typ 150ms)、端数は 4KB セクタ消去 (typ 45ms)。
    //    満杯 (約4000セクタ) でもセクタ消去だけの約3分が約40秒になる。
    uint32_t n = W25_Count_Record();
    if (n > 0)
    {
        const int32_t first = DATA_START_ADDR / 4096;                              // データ領域の先頭セクタ
        int32_t s = (int32_t)(W25_GetAddressFromRecordIndex(n - 1) / 4096);        // 使用済みの末尾セクタ
        while (s >= first)
        {
            wdt_reset(); // USB通信モードのウォッチドッグを払う
            if ((s & 0x0F) == 0x0F && s - 15 >= first)
            {
                W25_BlockErase((uint32_t)(s - 15) << 12); // ブロックの末尾セクタに居て、ブロック全体がデータ領域
                s -= 16;
            }
            else
            {
                W25_SectorErase((uint32_t)s << 12);
                s -= 1;
            }
        }
    }
    // 区切りの表はデータの後に消す (途中で電源が落ちて表だけ残っても、次の記録開始で書き足す区切りが後に来るので、
    // そちらが使われる)
    W25_SectorErase(SEGMENT_TABLE_ADDR);
    rec_latest = 0;
}

// <editor-fold defaultstate="collapsed" desc="記録の区切り">

// 区切り1件のフラッシュ上の形 (16バイト。ページの境界をまたがない)
#define SEG_SLOT_SIZE  16
#define SEG_MAGIC      0x5E67u

typedef struct __attribute__((packed)) {
    uint32_t start_index;
    uint32_t start_dt;
    uint16_t interval;
    uint16_t magic;      // SEG_MAGIC
    uint8_t  reserved[3];
    uint8_t  crc;        // 先頭15バイトの CRC-8
} SegmentSlot;

typedef enum { SLOT_EMPTY, SLOT_VALID, SLOT_BROKEN } SlotState;

static SlotState readSlot(uint16_t slot, SegmentSlot *s)
{
    if (s_flash_sleep) W25_ReleasePowerDown();
    W25_ReadData(SEGMENT_TABLE_ADDR + (uint32_t)slot * SEG_SLOT_SIZE, (uint8_t *)s, sizeof(*s));
    if (s_flash_sleep) W25_PowerDown();

    const uint8_t *p = (const uint8_t *)s;
    bool empty = true;
    for (uint8_t i = 0; i < sizeof(*s); i++) if (p[i] != 0xFF) { empty = false; break; }
    if (empty) return SLOT_EMPTY;
    if (s->magic != SEG_MAGIC || s->crc != CRC_calc8((uint8_t *)s, sizeof(*s) - 1)) return SLOT_BROKEN;
    return SLOT_VALID;
}

bool Measurement_SegmentNext(uint16_t *slot, Segment_t *out)
{
    // 書き足しは常に空きの先頭へ行うので、最初の空きで表は終わる
    while (*slot < SEGMENT_MAX)
    {
        SegmentSlot s;
        SlotState st = readSlot((*slot)++, &s);
        if (st == SLOT_EMPTY) { *slot = SEGMENT_MAX; return false; }
        if (st == SLOT_VALID)
        {
            out->start_index = s.start_index;
            out->start_dt = s.start_dt;
            out->interval = s.interval;
            out->format = s.reserved[0];
            return true;
        }
    }
    return false;
}

bool Measurement_LastSegment(Segment_t *out)
{
    uint16_t slot = 0;
    Segment_t seg;
    bool found = false;
    while (Measurement_SegmentNext(&slot, &seg)) { *out = seg; found = true; }
    return found;
}

uint16_t Measurement_SegmentCount(void)
{
    uint16_t slot = 0, n = 0;
    Segment_t seg;
    while (Measurement_SegmentNext(&slot, &seg)) n++;
    return n;
}

// 最初の空きの番号 (満杯なら SEGMENT_MAX)
static uint16_t firstEmptySlot(void)
{
    for (uint16_t i = 0; i < SEGMENT_MAX; i++)
    {
        SegmentSlot s;
        if (readSlot(i, &s) == SLOT_EMPTY) return i;
    }
    return SEGMENT_MAX;
}

uint16_t Measurement_SegmentFree(void)
{
    return SEGMENT_MAX - firstEmptySlot();
}

bool Measurement_AddSegment(uint32_t start_index, uint32_t start_dt, uint16_t interval, uint8_t format)
{
    uint16_t slot = firstEmptySlot();
    if (slot >= SEGMENT_MAX) return false;

    SegmentSlot s = {
        .start_index = start_index,
        .start_dt = start_dt,
        .interval = interval,
        .magic = SEG_MAGIC,
        .reserved = { format, 0, 0 },  // [0] = 記録の形式 (FW 3.6.0 以前は 0)
    };
    s.crc = CRC_calc8((uint8_t *)&s, sizeof(s) - 1);

    if (s_flash_sleep) W25_ReleasePowerDown();
    bool ok = W25_WriteData(SEGMENT_TABLE_ADDR + (uint32_t)slot * SEG_SLOT_SIZE, (uint8_t *)&s, sizeof(s));
    if (s_flash_sleep) W25_PowerDown();
    return ok;
}

// </editor-fold>

bool Measurement_ReadStore(void)
{
    if (!s_pending) return false;
    s_pending = false; // 読み出しは1回だけ

    if (rec_latest >= MAX_RECORD_COUNT) return false; // 満杯停止

    SensorData_t rec;
    uint16_t co2;
    float    temp_c, humi_pct;
    if (sensorRead(&co2, &temp_c, &humi_pct))
    {
        rec.temperature = (int16_t)(temp_c * 100.0f + (temp_c >= 0.0f ? 0.5f : -0.5f));
        rec.humidity    = (uint16_t)(humi_pct * 100.0f + 0.5f);
        rec.co2_ppm     = co2;
        s_last_ok = true;
    }
    else
    {
        // 計測失敗: 欠測レコードを書いて index を進める(時刻とindexの対応を保つ)。
        rec.temperature = 0;
        rec.humidity    = 0;          // 0xFFFF(空き)以外 → 件数にカウントされる
        rec.co2_ppm     = CO2_INVALID; // 欠測マーカー
        s_last_ok = false;
    }

    if (!writeRecord(rec_latest, &rec)) return false;
    rec_latest++;
    return true;
}

// ====== CO2 5秒平均計測 ======
// 区間末尾の CO2_AVG_WINDOW_SEC 秒だけ連続 single-shot し、その平均を1レコードとして保存する。
// 温湿度は平均化せず、窓内の最後の有効サンプル値を使う。

static uint32_t s_co2_sum   = 0;   // 窓内 CO2 の合計
static uint16_t s_co2_cnt   = 0;   // 窓内 有効サンプル数
static int16_t  s_last_temp = 0;   // 窓内 最後の有効サンプルの温度 (×100)
static uint16_t s_last_hum  = 0;   // 窓内 最後の有効サンプルの湿度 (×100)

// 直前にトリガした single-shot の結果を読み、有効なら CO2 を積算し温湿度を保持する。
// 内部ヘルパ。pending でなければ何もしない。
static void avgReadPending(void)
{
    if (!s_pending) return;
    s_pending = false;

    uint16_t co2;
    float    temp_c, humi_pct;
    if (sensorRead(&co2, &temp_c, &humi_pct))
    {
        if (s_has_co2) s_co2_sum += co2;
        s_co2_cnt++;
        s_last_temp = (int16_t)(temp_c * 100.0f + (temp_c >= 0.0f ? 0.5f : -0.5f));
        s_last_hum  = (uint16_t)(humi_pct * 100.0f + 0.5f);
    }
    // 読み出し失敗は「そのサンプルを捨てる」だけ。窓内に1つでも有効値があれば平均は成立する。
}

void Measurement_AvgBegin(void)
{
    discardPending();      // 暖機中の計測結果が残っていれば読み捨てる (窓の平均に入れない)
    s_co2_sum = 0;
    s_co2_cnt = 0;
    Measurement_Trigger(); // 最初の single-shot をトリガ (s_pending=true)
}

void Measurement_AvgSample(void)
{
    avgReadPending();       // 前tickのトリガ結果を読んで積算
    Measurement_Trigger();  // 次の single-shot をトリガ
}

bool Measurement_AvgStore(void)
{
    if (rec_latest >= MAX_RECORD_COUNT) return false; // 満杯停止

    avgReadPending(); // 窓末尾のトリガ結果を読んで積算

    SensorData_t rec;
    if (s_co2_cnt > 0)
    {
        rec.temperature = s_last_temp;                                   // 温湿度は平均化せず最後の有効値
        rec.humidity    = s_last_hum;
        rec.co2_ppm     = s_has_co2 ? (uint16_t)((s_co2_sum + s_co2_cnt / 2) / s_co2_cnt) // 四捨五入平均
                                    : motionField(); // CO2なし版: 加速度計があれば動いていた割合
        s_last_ok = true;
    }
    else
    {
        // 窓内に有効サンプルなし → 欠測レコード(時刻とindexの対応を保つため index は進める)
        rec.temperature = 0;
        rec.humidity    = 0;
        rec.co2_ppm     = CO2_INVALID;
        Measurement_MotionReset();
        s_last_ok = false;
    }

    if (!writeRecord(rec_latest, &rec)) return false;
    rec_latest++;
    return true;
}

bool Measurement_StoreMissing(void)
{
    if (rec_latest >= MAX_RECORD_COUNT) return false; // 満杯停止
    SensorData_t rec = { .temperature = 0, .humidity = 0, .co2_ppm = CO2_INVALID };
    if (!writeRecord(rec_latest, &rec)) return false;
    rec_latest++;
    return true;
}

bool Measurement_LastOk(void)
{
    return s_last_ok;
}
