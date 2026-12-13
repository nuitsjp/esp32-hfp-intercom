# 無線を使わない試験

最優先の P2 を、ホストが 2 台を個別に処理できるか、実際のコントローラーが 2 本の eSCO を維持できるかに分けて検証する。この手順で扱うのは前者。結果と測定値は [検証記録](poc.md) にまとめた。

## ESP32 でのホスト試験

[ビルド手順](../README.md) で `build-host` を作る。`tests/sdkconfig.host` が内蔵 Bluetooth コントローラーを無効化する。無効になっていなければ CMake と C の両方でビルドを止める。`tests/host_test.c` が [Bluedroid の外部 HCI ドライバー](https://github.com/espressif/esp-idf/blob/v5.5.6/components/bt/host/bluedroid/api/esp_bluedroid_hci.c) として応答する。仮想の機器情報は RAM 内だけに置き、NVS を使わない。

書き込みは [退避と照合](poc.md#既存ファームウェアの保全) を済ませた個体に限定する。COM6 に接続した今回の個体で、バックアップが 1 個の場合の例を示す。USB モニターは閉じておく。

```powershell
$backup = (Get-Item "$env:LOCALAPPDATA\esp32-hfp-intercom\backup\*\before-poc-4mb.bin").FullName
uv run tools/slot.py install COM6 $backup --build build-host
uv run tests/run_host.py COM6
```

`tests/run_host.py` は USB シリアルからリセットし、`HOST begin controller=disabled nvs=memory` を待つ。起動から短時間試験の成功までは操作コマンドを送らない。`HOST PASS reconnect_A=10 reconnect_B=10 radio=off` が成功の目印。

| 入力・操作 | 確認する処理 |
|---|---|
| 仮想の機器 A と B | 探索結果の受け取り、ACL、L2CAP、SDP の HFP 1.7 情報、RFCOMM、AT 交換を経て HFP 制御接続を個別に確立 |
| A のリンクロール変更、単独音声 | Peripheral では開始を拒否。Central に戻すと開始。相手不在の無音と 500 Hz 試験音 4,000 標本を検査 |
| A と同じ相手を B に指定 | 重複を拒否。別の相手なら接続 |
| B を先に開始し、次の A を一度だけ拒否 | B の音声接続を保ち、A の再試行後は 2 方向のデータを検査 |
| ACL を A/B 交互にそれぞれ 10 回切断 | 生きている側に無音を返す。切れた側を再接続し、復旧後の音声の宛先・順序・内容を検査 |
| A を先に開始し、両側へ 7.5 ms ごとに 1,200 フレーム | 省電力タイマーの発火時間を超えてからも両方向の出力が一致することを確認 |

ログに出る `SCAN`、`FOUND`、`CONNECT` はすべて試験プログラム内のイベント。アドレスは `02:00:00:00:00:01` と `02:00:00:00:00:02`。実機の探索、ペアリング、暗号化、電波、実コーデック、ヘッドセットの処理は試験範囲外。

### 連続試験と液晶負荷試験

各コマンドは起動から短時間試験をやり直す。実行中に USB ケーブルを外したり、同じポートを別の端末で開いたりしない。ログは UTF-8 で保存する。

```powershell
uv run tests/run_host.py COM6 --hour > build-host/hour.log
python tools/check_links.py build-host/hour.log --hour

uv run tests/run_host.py COM6 --display > build-host/display.log
python tools/check_links.py build-host/display.log --display
```

- `--hour` は短時間試験の成功後に `h` を 1 文字送る。60 分間、各方向 480,000 フレームを検査する。
- `--display` は `d` を送る。1 分間、各方向 8,000 フレームを処理しながら、ボタンの押下・解放をソフトウェアで交互に与え、実際の ST7789 液晶を 120 回全画面更新する。押しボタンの接点と配線の検査は含まない。
- 開始時は A の入力を先に与えるので、A に返す最初の 120 バイトは無音。この時点で B から取り出せなかった 120 バイトが `STAT B` の `missing` に入る。最後に B の最終入力を A に出力するため、A に 1 フレーム追加する。A の送受信数が B より 1 多いのはこのため。
- `STAT` は 5 秒ごと、`PACE minute` は 1 分ごと。`gap_us` は模擬入力を作るタスクの最大起床間隔、`pending` はタイマー通知が重なった回数。`gap_ms` はホスト側で受信した際の最大間隔。ヒープの整合性を試験の前後に検査する。
- `PACE A->B` と `PACE B->A` は仮想 HCI に PCM を入れてから相手向けの HCI 出力を読み取るまで。`bin_us=100` のとき、例えば `p95_bin=8` は 800 µs 以上 900 µs 未満を示す。A/B を毎周期この順に入れるため、B→A はほぼ次の周期まで待つ。音響遅延は [別の方法](acoustic.md) で測る。

## AT 処理・送信待ちの直接入力試験

`tests/hci_test.c` は ACL、RFCOMM ポート、コントローラーの応答を置き換えて Bluedroid の内部処理を個別に試す。内蔵コントローラーはホスト試験版と同様に除外する。次の 1 行目で両方の設定に `CONFIG_BT_CONTROLLER_DISABLED=y` が出て、2 行目では該当する関数が出ないことを確認できる。

```powershell
Select-String -Path build-host/sdkconfig,build-hci/sdkconfig -Pattern '^CONFIG_BT_CONTROLLER_DISABLED=y$'
xtensa-esp32-elf-nm --defined-only build-host/intercom.elf build-hci/intercom.elf | Select-String ' (esp_bt_controller_init|esp_bt_controller_enable|esp_vhci_host_send_packet|esp_phy_enable|esp_wifi_start)$'
uv run tools/slot.py install COM6 $backup --build build-hci
idf.py -B build-hci -p COM6 monitor
```

起動時に実行し、成功すると `SYNTH PASS` が出る。Ctrl+] でモニターを終了。通常版に戻す場合は `uv run tools/slot.py install COM6 $backup` を実行する。元のアプリの無線動作は不明なため、技適の照合前は起動先を元のアプリに切り替えない。

## 基板を使わない再試験

[Espressif 版 QEMU](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-guides/tools/qemu.html) の仮想 ESP32 で短時間試験を行える。`-nic none` でネットワークを無効にする。`HOST PASS` または `SYNTH PASS` を確認したら Ctrl+A の後に X で終了する。実時間の測定と LCD 負荷試験は基板で行う。

```powershell
. .\tools\enter.ps1
# 初回のみ
python "$env:IDF_PATH\tools\idf_tools.py" install qemu-xtensa
. .\tools\enter.ps1
idf.py -B build-host qemu --qemu-extra-args="-nic none -icount shift=2,sleep=off"
idf.py -B build-hci qemu --qemu-extra-args="-nic none"
```

ホスト試験では命令数に応じて仮想時刻を進める。実時間での QEMU 実行中に `PCM mismatch side=A frame=589 got=00 want=8f`、`HOST FAIL line=435 false` が出たことがある。同じバイナリーの再実行は合格したが、タイマー通知の滞留が 16 回あった。失敗時点の直接原因は未特定。`-icount shift=2,sleep=off` を付けた 3 回の試験ではいずれも 1,200 フレームの照合と A/B 各 10 回の復旧に合格し、滞留は 0 回。ESP32 実機では仮想時刻を使わない。

PC では Clang で中継とボタンの処理を検査する。Python では模擬ログの判定と音響解析を検算する。以下は `build` がある状態で実行する。

```powershell
clang -std=c11 -Wall -Wextra -Werror -Imain main/relay.c tests/relay_test.c -o build/relay-test.exe
.\build\relay-test.exe
clang -std=c11 -Wall -Wextra -Werror -Imain tests/buttons_test.c -o build/buttons-test.exe
.\build\buttons-test.exe
clang -std=c11 -Wall -Wextra -Werror -Imain main/panel.c main/screen.c tests/panel_test.c -o build/panel-test.exe
.\build\panel-test.exe
uv run --no-project --python 3.12.16 --with numpy==2.3.5 python -m unittest discover -s tests -p "*_test.py" -v
```
