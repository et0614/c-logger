# C-Logger 基板 3.1 製造データ（JLCPCB入稿用）

基板バージョン: **3.1**（シルク表記「Version 3.1」）

**過去の版**。現行は 3.3.1（`hardware/v3.3/`）。3.1 は CO2 センサ（STCC4）を載せられる唯一の版なので、参考のために残している。版の履歴は `hardware/README.md`。このフォルダの説明は 3.1 を作ったときのまま（パスは移動前の `hardware/v3.1/` のところがある）。

| ファイル | 内容 |
|---|---|
| `clogger_gerber.zip` | ガーバー一式（Fusion Electronics 出力、2層、26 × 26 mm） |
| `JLCPCB_BOM_CO2.xlsx` / `JLCPCB_CPL_CO2.xlsx` | CO2あり版の入稿用BOM・部品配置データ（U7 実装、R7・R8 なし） |
| `JLCPCB_BOM_noCO2.xlsx` / `JLCPCB_CPL_noCO2.xlsx` | CO2なし版（温湿度のみ）の入稿用BOM・部品配置データ（U7 なし、R7・R8 に 0Ω） |

- BOM の列: Comment / Designator / Footprint / JLCPCB Part #。CPL の列: Designator / Mid X / Mid Y / Layer / Rotation
- BOM・CPL は Fusion の部品配置出力（CAM の Assembly: `PnP_C-Logger_front.txt` / `back.txt`）と、当時の設計用部品表（`hardware/BOM.xlsx`、3.3.1 の整理で `hardware/BOM.md` に置き換えて削除）から作成。UPDIテストパッドは実装部品ではないため除外。参照記号とパッケージは配置出力と全数一致を確認済み
- 設計データ: `hardware/archive/v3.1/pcb/clogger.f3z`、回路図: `hardware/archive/v3.1/pcb/clogger_schematic.pdf`、外観: `docs/images/`、ケース（蓋）: `hardware/enclosure/case.stp`
- 3.1 だけで使った部品のデータシート: `hardware/archive/v3.1/datasheet/`（U6 = TPS61021A、U7 = STCC4、L1 = 0.47uH）。ほかの部品は `hardware/datasheet/`

## CO2あり版・なし版
同じ基板で、実装する部品だけを変える。

| 部品 | CO2あり | CO2なし |
|---|---|---|
| U7（STCC4, CO2センサ） | 実装 | なし |
| R7・R8（0Ω, SDA/SCL を温湿度センサへ直結） | **なし** | 実装 |

- CO2あり版で R7・R8 を実装すると I2C の親が2つになり通信できなくなる。必ずどちらか一方の組み合わせで発注する
- 1回の注文では1種類しか指定できないので、両方作るときは注文を分ける

## 発注時の指定
- 表面処理 **ENIG**（金の厚さ 1U"）。電池のマイナス接点を基板のパッドで受けるため、はんだめっき（HASL）にしない（電池ホルダ MPD の推奨）
- 板厚 **1.2 mm**（ガーバージョブファイルは 1.22 mm になっているので発注画面で指定する）
- USB-C（J1）のシェル足用長穴は外形レイヤ（GKO）のミリングで定義。**めっきスルーホール（PTH）として加工**されるよう備考で指定し、プレビューで確認する
- AVR64DU32（U1）は JLC在庫なし → Global Sourcing
- BT1（CR2032 電池ホルダ C964823）は**裏面のスルーホール部品**（Layer=Bottom）。JLCで実装するとスルーホール実装の費用がかかる。手はんだにする場合は BOM と CPL の BT1 行を削除
- 部品の向き（Rotation）は Fusion の値のまま。**JLCのプレビューで、特にU1〜U7・Q1・D1・D2・J1・Y1・SW1の向きと1番ピン位置を確認**し、ずれていれば発注画面で補正する

## 版の履歴
| 版 | 日付 | 変更内容 |
|---|---|---|
| 3.0 | 2026-10-23 | 初版（試作）。USB-C・USB給電、CR2032、W25Q128、CO2なし版（R7・R8 の 0Ω で切替）に対応 |
| 3.1 | 2026-11-05 | 電池のマイナス接点のパッドを Ø14 にし、電池の下の配線・ビア・GND ベタを除いた。UDTC を PF2 → PD2（ファームウェアの変更が必要）。表面処理を ENIG に |

- ロゴの元データ: popolo3 リポジトリの `assets/logo/`

## 未対応
- [ ] 裏面のペースト層（`.GBP`）に電池のマイナス接点（Ø14）と UPDI のパッドが入っている。両面実装で発注すると電池の接点にはんだが印刷されるので、再発注の前に 3.2 と同じく BT1・UPDI のフットプリントでステンシルをオフにしてガーバーを出し直す
- [ ] 回路図の Value が未設定（コンデンサ・抵抗が「CAPACITOR0402」等、RN=EXB-28V103JX 表記）。Value修正後に回路図PDFを再出力する
