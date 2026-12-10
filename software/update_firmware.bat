@echo off
chcp 65001 > nul
setlocal
rem C-Logger のファームウェアを USB で更新する (ブートローダ euboot + avrdude)。
rem 使い方: ダブルクリックする。別の hex を書き込むときは、hex ファイルをこの bat に重ねて置く (ドラッグ＆ドロップ)。
rem 書き込む hex: 指定した hex → 開発用のビルド (clogger.X の production) → 配布用 (firmware\release\clogger.hex) の順に探す。
rem 書き込みは clogger.py update で行う: ブートローダの領域に触れる hex を断り、avrdude に -D (自動消去しない) を付ける。
rem avrdude.exe と avrdude.conf は、このフォルダに置いておく (リポジトリには入れていない)。
cd /d %~dp0
set PYTHONIOENCODING=utf-8

set HEX=%~1
if "%HEX%"=="" if exist "..\firmware\clogger.X\dist\default\production\clogger.X.production.hex" set HEX=..\firmware\clogger.X\dist\default\production\clogger.X.production.hex
if "%HEX%"=="" if exist "..\firmware\release\clogger.hex" set HEX=..\firmware\release\clogger.hex
if "%HEX%"=="" (
    echo 書き込む hex が見つかりません。ファームウェアをビルドするか、hex をこの bat に重ねて置いてください。
    goto end
)
if not exist "%HEX%" (
    echo ファイルがありません: %HEX%
    goto end
)
if not exist avrdude.exe (
    echo avrdude.exe がありません。このフォルダ ^(%~dp0^) に avrdude.exe と avrdude.conf を置いてください。
    goto end
)

echo ============================================================
echo  C-Logger ファームウェアの更新
echo ============================================================
echo 書き込む hex: %HEX%
for %%F in ("%HEX%") do echo 更新日時    : %%~tF
echo.
echo 本体をブートローダで起動してください:
echo   1. 電池を外し、USB ケーブルも抜く
echo   2. ボタンを押したまま、USB ケーブルをつなぐ
echo   3. LED がブートローダの点滅になったら、ボタンを離す
echo.
echo 電池を外すので、時計は消え、記録も止まります。書き込んだ後、操作ページで時計を合わせて記録を始めてください。
echo 保存してあるデータと設定 (記録間隔・補正係数) は消えません。
echo.
echo 準備ができたら何かキーを押してください (やめるときはこのウィンドウを閉じる)。
pause > nul

python clogger.py update "%HEX%"
if errorlevel 1 (
    echo.
    echo 書き込めませんでした。本体がブートローダで起動しているか ^(LED の点滅^) を確かめて、もう一度実行してください。
)

:end
echo.
pause
