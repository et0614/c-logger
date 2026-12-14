# C-Logger 基板 3.3.1 設計用部品表

部品ごとの役割と、選んだ理由をまとめた表。JLCPCB に入稿する BOM は `v3.3/fab/JLCPCB_BOM_v3.3.xlsx`（型番と LCSC 番号はこの表と同じ）。参照記号は回路図 `v3.3/pcb/clogger_v3.3_schematic.pdf` のもの。

- 実装する部品は 28 品目・37 個（UPDI のテストパッドは部品ではないので入れない）。
- 区分は JLCPCB の部品区分（Basic / Preferred / Extended）。Extended は1品目ごとに部品の積み込み料がかかる。2026-11 時点の検索結果。
- C7・C15・R6・R7・R8・U7 は欠番（3.1・3.2 にあった部品。`archive/v3.1/` を参照）。

## マイコンまわり

| 参照記号 | 数 | 役割 | 型番（メーカー） | パッケージ | LCSC | 区分 | 選んだ理由・注意 |
|---|---|---|---|---|---|---|---|
| U1 | 1 | マイコン | AVR64DU32-I/RXB（Microchip） | VQFN-32 | C27283587 | Extended | USB を内蔵し、32kHz 水晶の RTC で眠ったまま時計を進められる。JLC に在庫がないことが多いので Global Sourcing で頼む |
| C1, C2 | 2 | VDD のデカップリング 100nF | CL05B104KO5NNNC（Samsung） | 0402 | C1525 | Basic | VDD（28番）と VDD_2（18番）に1個ずつ |
| C3 | 1 | VUSB のデカップリング 470nF | CL05A474KP5NNNC（Samsung） | 0402 | C47339 | Preferred | データシートの CVUSB = 470nF に合わせた |
| Y1 | 1 | 32.768kHz 水晶 | Q13FC13500004 / FC-135（Epson） | 3215 | C32346 | Basic | JLC の在庫がある小型品 |
| C4, C5 | 2 | 水晶の負荷容量 18pF | 0402CG180J500NT（FH） | 0402 | C1549 | Basic | FC-135 の CL = 12.5pF から、2 ×（CL − 浮遊容量 2〜5pF）で 18pF。時計のずれは1台ずつ補正できる（`set_clock_calib`） |
| SW1 | 1 | ボタン | TS-1088-AR02016（XUNPU） | SMD 4 × 3mm | C720477 | Basic | 状態の確認と、押したまま USB をつないでブートローダに入るのに使う |
| D2 | 1 | LED 赤 | KT-0603R（Hubei KENTO） | 0603 | C2286 | Basic | |
| R1 | 1 | LED の電流制限 1k | 0402WGF1001TCE（UNI-ROYAL） | 0402 | C11702 | Basic | LED の電流 約1.3mA |
| RN2 | 1 | I2C・ボタン・フラッシュの CS のプルアップ 10k × 4 | 4D02WGJ0103TCE（UNI-ROYAL） | 0402 × 4（凹型） | C25725 | Preferred | 4本を1個にまとめて部品の数を減らした |

## センサ

| 参照記号 | 数 | 役割 | 型番（メーカー） | パッケージ | LCSC | 区分 | 選んだ理由・注意 |
|---|---|---|---|---|---|---|---|
| U2 | 1 | 温湿度センサ | SHT40-AD1B-R3（Sensirion） | DFN-4 1.5 × 1.5mm | C2848306 | Extended | I2C アドレス 0x44。基板の角に置き、熱を出す部品から離している。洗浄・コーティングをしない |
| C6 | 1 | U2 のデカップリング 100nF | CL05B104KO5NNNC（Samsung） | 0402 | C1525 | Basic | |
| U8 | 1 | 3軸加速度計 | SC7A20HTR（Silan） | LGA-12 2 × 2mm | C19274408 | Extended | 持ち歩きの記録で「動いていたか」を数える。I2C アドレス 0x19（SDO は未接続）。INT1 → マイコンの PD1（11番）。INT2・CS・NC は未接続。フットプリントと 3D モデルは `lib/SC7A20H.lbr`・`SC7A20H.stp` |
| C16, C17 | 2 | U8 のデカップリング 100nF | CL05B104KO5NNNC（Samsung） | 0402 | C1525 | Basic | VDD と VDDIO に1個ずつ |

## メモリ

| 参照記号 | 数 | 役割 | 型番（メーカー） | パッケージ | LCSC | 区分 | 選んだ理由・注意 |
|---|---|---|---|---|---|---|---|
| U3 | 1 | フラッシュメモリ 128Mbit | W25Q128JVSIQ（Winbond） | SOIC-8 208mil | C97521 | Basic | 約275万件。書き込みの合間は Power-down にする |
| C8 | 1 | U3 のデカップリング 100nF | CL05B104KO5NNNC（Samsung） | 0402 | C1525 | Basic | |

## 電源

| 参照記号 | 数 | 役割 | 型番（メーカー） | パッケージ | LCSC | 区分 | 選んだ理由・注意 |
|---|---|---|---|---|---|---|---|
| BT1 | 1 | CR2032 電池ホルダ | MY-2032-06（MYOUNG） | スルーホール（裏面） | C964823 | Extended | 電池のマイナスは基板の Ø14 のパッドで受ける。そのため表面処理は ENIG にし、パッドにはんだを盛らない（ステンシルはオフ） |
| Q1 | 1 | 電池の切り離し Pch MOSFET | AO3415A（AOS） | SOT-23-3 | C133233 | Extended | ゲートは VBUS。USB 接続中は電池を切り離す。電池の逆接保護も兼ねる |
| R4 | 1 | Q1 のゲートのプルダウン 100k | 0402WGF1003TCE（UNI-ROYAL） | 0402 | C25741 | Basic | |
| C14 | 1 | 電池側のバルク 100uF | CL31A107MQHNNNE（Samsung） | 1206 | C15008 | Basic | フラッシュの書き込み（約25mA）のときに、ボタン電池の電圧降下を和らげる |
| C11 | 1 | U6 の入力容量 10uF | CL10A106KP8NNNC（Samsung） | 0603 | C19702 | Basic | |
| U6 | 1 | 昇降圧 DC/DC 3.3V | TPS63900DSKR（TI） | WSON-10 2.5 × 2.5mm | C1518762 | Extended | 自己消費 75nA。3.2 の昇圧 IC（TPS61021A、約17uA）と帰還抵抗（約5uA）をやめ、記録中の電流を約46uA → 約17.5uA にした。裏面パッドは GND で、下のビア4本はレジストで覆う（3.3.1）。結線は `v3.3/fab/README.md` |
| L1 | 1 | U6 のインダクタ 2.2uH | WPN252012H2R2MTY01（Sunlord） | 2520 | C279858 | Extended | TPS63900 の推奨値。定格 2.1A / Isat 2.7A / 85mΩ。LCSC には載っておらず JLC の部品ライブラリのみ |
| R5 | 1 | U6 の出力電圧の設定 16k ±1% | 0402WGF1602TCE（UNI-ROYAL） | 0402 | C25759 | Basic | CFG3 に付けて 3.3V を選ぶ（範囲 15.71〜16.69kΩ に入る）。起動時に一度読むだけで、そのあとは電流が流れない |
| C12, C13 | 2 | U6 の出力容量 22uF | CL10A226MQ8NRNC（Samsung） | 0603 | C59461 | Basic | 3.3V の DC バイアスでも実効 10uF 以上ある |
| U5 | 1 | USB 用 LDO 3.3V | XC6206P332MR-G（Torex） | SOT-23-3 | C5446 | Basic | VBUS → 3.3V |
| C9, C10 | 2 | U5 の入出力容量 1uF | CL05A105KA5NQNC（Samsung） | 0402 | C52923 | Basic | |
| D1 | 1 | U5 の出力 → U6 の入力のショットキー | B5819W SL（JSCJ） | SOD-123 | C8598 | Basic | USB と電池のダイオード OR |
| R2 | 1 | VBUS の検出の分圧（上）22k | 0402WGF2202TCE（UNI-ROYAL） | 0402 | C25768 | Basic | 22k / 47k で約3.4V を UDTC（PD2）へ。VIH（2.31V）に余裕を持たせた。ファームウェアは 2.5V を境に USB の接続を判断する |
| R3 | 1 | VBUS の検出の分圧（下）47k | 0402WGF4702TCE（UNI-ROYAL） | 0402 | C25792 | Basic | |

## USB

| 参照記号 | 数 | 役割 | 型番（メーカー） | パッケージ | LCSC | 区分 | 選んだ理由・注意 |
|---|---|---|---|---|---|---|---|
| J1 | 1 | USB Type-C | TYPE-C 16PIN 2MD(073)（SHOU HAN） | SMD＋シェル足スルーホール | C2765186 | Extended | シェル足の長穴は外形レイヤで描いているので、発注時に PTH を指定する |
| RN1 | 1 | CC のプルダウン 10k × 4 | 4D02WGJ0103TCE（UNI-ROYAL） | 0402 × 4（凹型） | C25725 | Preferred | 2本ずつ並列にして、CC1・CC2 とも 5.0kΩ |
| U4 | 1 | USB の ESD 保護 | USBLC6-2SC6 互換（TECH PUBLIC） | SOT-23-6 | C2827654 | Extended | |
