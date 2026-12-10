#include "i2c_master.h"
#include "mcc_generated_files/i2c_host/twi0.h"
#include "mcc_generated_files/timer/delay.h"
#include <avr/io.h>

// TWI0 のピン (PORTMUX.TWIROUTEA = 0: SDA = PA2、SCL = PA3)
#define I2C_SDA_bm  PIN2_bm
#define I2C_SCL_bm  PIN3_bm

// 転送の後、STOP が実際にバスに出終わる (SDA と SCL が両方 High に戻る) まで待つ。
// MCC の TWI0 ドライバは STOP の命令を書いた直後に「終わった」と返す (MSTATUS も IDLE に書き換える)。
// そのまま次の転送を始めたり STANDBY / POWER-DOWN で眠ったりすると、STOP の途中で TWI が止まり、
// SDA か SCL が Low のまま残ってプルアップに電流が流れ続ける (FW 3.6.0 で待機・記録中とも約 0.45mA 増えた)。
// NACK のビット (SCL High の間 SDA も High) を STOP と取り違えないよう、両方 High が 20us 続くまで待つ。
// 1ms 待っても戻らなければ TWI を作り直して線を離す。
static void wait_bus_released(void)
{
    uint8_t high = 0;
    for (uint16_t i = 0; i < 200; i++)
    {
        if ((VPORTA.IN & (I2C_SDA_bm | I2C_SCL_bm)) == (I2C_SDA_bm | I2C_SCL_bm))
        {
            if (++high >= 4) return;
        }
        else high = 0;
        DELAY_microseconds(5);
    }
    TWI0.MCTRLA &= ~TWI_ENABLE_bm;
    TWI0.MCTRLA |= TWI_ENABLE_bm;
    TWI0.MSTATUS = TWI_BUSSTATE_IDLE_gc;
}

// I2C完了待ちのタイムアウト上限 (ループ回数)。SDA固着やデバイス無応答で永久に
// ビジーが解けない場合に、ここで打ち切ってシステムのハングを防ぐ。
// いちばん長い転送は加速度計の FIFO のまとめ読み (約100バイト、400kHz で約 2.5ms)。
// 1回のループは数 us (12MHz。実測はしていない) なので、25000 回は 0.1 秒前後で、転送の数十倍の余裕がある。
// 以前の 1000000 回は数秒になり、センサの判別 (3つのアドレスを順に試す) で固着があると合計が
// USB通信モードのウォッチドッグ (約8秒) を超えるおそれがあった。ウォッチドッグでリセットされると
// 時計と「記録を続けるか」が消える。
#define I2C_BUSY_TIMEOUT  25000UL

// 内部関数: 転送完了を待ち、エラー状態を確認する
static bool wait_for_completion(void)
{
    // ビジー状態である間、タスクを回して処理を進める (タイムアウト付き)
    uint32_t timeout = I2C_BUSY_TIMEOUT;
    while (TWI0_IsBusy())
    {
        TWI0_Tasks();
        if (timeout-- == 0) return false; // タイムアウト: I2C詰まり等
    }

    wait_bus_released(); // STOP が出終わるまで待つ (眠る前・次の転送の前に)

    // エラー状態を確認
    i2c_host_error_t error = TWI0_ErrorGet();

    // エラーがなければ成功 (I2C_ERROR_NONE == 0 と仮定)
    return (error == I2C_ERROR_NONE);
}

bool I2C_IsConnected(uint8_t address)
{
   // ダミーデータ（送信はされないがポインタとして必要）
    uint8_t dummy = 0;
    
    // 長さ0で書き込みを試みる (アドレス送信 -> ACKチェック -> Stop)
    // Melodyのバージョンによっては、長さ0だと何もせずtrueを返す場合があるため要確認
    if (!TWI0_Write(address, &dummy, 0)) return false;

    uint32_t timeout = I2C_BUSY_TIMEOUT;
    while (TWI0_IsBusy())
    {
        TWI0_Tasks();
        if (timeout-- == 0) return false; // タイムアウト
    }
    wait_bus_released();

    return (TWI0_ErrorGet() == I2C_ERROR_NONE);
}

bool I2C_Write(uint8_t address, const uint8_t *data, size_t len)
{
    // 転送開始要求
    if (!TWI0_Write(address, (uint8_t *)data, len)) return false; // 他の転送が進行中

    // 完了待ち
    return wait_for_completion();
}

bool I2C_Read(uint8_t address, uint8_t *buffer, size_t len)
{
    if (len == 0) return true;

    // 転送開始要求
    if (!TWI0_Read(address, buffer, len)) return false;
 
    // 完了待ち
    return wait_for_completion();
}

bool I2C_WriteRead(uint8_t address, const uint8_t *writeData, size_t writeLen, uint8_t *readBuffer, size_t readLen)
{
    // MelodyのWriteRead機能を使用
    if (!TWI0_WriteRead(address, (uint8_t *)writeData, writeLen, readBuffer, readLen)) return false;

    // 完了待ち
    return wait_for_completion();
}

bool I2C_WriteByteAndStop(uint8_t address, uint8_t data)
{
    // Write関数で1バイト送信するのと同義
    return I2C_Write(address, &data, 1); 
}