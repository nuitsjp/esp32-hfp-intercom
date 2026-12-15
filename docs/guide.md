# 環境構築と本体の操作

実用版 0.3.0 の [UC-1〜UC-8](practical-ui-spec.md) に対応します。

## 機材と前提

| 用途 | 必要なもの |
|---|---|
| 通常利用 | T-Display V1.1（ESP32、4 MB、PSRAM 不使用）1枚、USB 電源、HFP / mSBC 対応ヘッドセット2台（通話用マイク付き） |
| 開発・計測時のみ | Windows PC、USB データケーブル。音響測定では別に、校正した同期収録系、基準マイク、試験信号の再生系、イヤホン出力の測定治具 |
| 実機の利用 | 使用個体の認証、無改造のアンテナ・無線回路、変更範囲、保全担当による実装環境外での退避と復旧手順を事前確認 |

**電波を出す前に**、使用する個体の技適表示、型式、証明の対象と改修範囲を照合します。アンテナ・送信電力・RF/PHY の設定を変えないことだけで、改修後も証明の範囲に収まるとは判断できません。確認できない場合は無線を使わず、メーカーや登録証明機関などに確認してください。本体の起動時に無線が始まるため、書き込み前に確認を済ませてください。PC だけで行うビルド・試験に基板は不要です。

相手機器はほかのホストとの接続を解除します。登録済みなら通常の接続時にペアリング操作は不要です。計測時は機種、向き、距離、使用マイク、イヤホン、音量を記録します。対応コーデックやスピーカー音量制御の動作は各機器で確認してください。

## 新規環境でのビルド

PC 検証には Windows、PowerShell 7.6、Git for Windows 2.56.1、Python 3.12.16、Clang 23.1.7（x86_64-w64-windows-gnu）を使いました。全版の通知音を生成するため `clang` を PATH に通してください。[Espressif の開発環境手順](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/get-started/index.html) に対応します。

1. 短い英数字の新規パスを作成し、ソース一式をその下の `src` に置きます。以下の例では `D:\intercom-new\src` です。`idf`、`tools`、`src\generated`、`src\build-*` は新しく作ります。以前の SDK、生成物、ビルドキャッシュをコピーしません。
2. PowerShell で次を実行します。途中でエラーが出たら止め、原因を確認します。新しいシェルでは変数の設定、`Set-Location` と `export.ps1` をやり直します。

```powershell
$base = 'D:\intercom-new'
$env:IDF_PATH = "$base\idf"
$env:IDF_TOOLS_PATH = "$base\tools"
$env:IDF_COMPONENT_MANAGER = '0'
$env:ESP_IDF_SHELL = 'pwsh'
$env:PIP_NO_CACHE_DIR = '1'
$env:PYTHONUTF8 = '1'
$env:CCACHE_DISABLE = '1'
$env:PYTHONNOUSERSITE = '1'
$env:Path = "$(Split-Path (py -3.12 -c 'import sys;print(sys.executable)'));$env:Path"
Set-Location "$base\src"
git clone --depth 1 --branch v5.5.6 --single-branch https://github.com/espressif/esp-idf.git $env:IDF_PATH
git -C $env:IDF_PATH config core.longpaths true
git -C $env:IDF_PATH submodule update --init --recursive --depth 1 --jobs 6
python "$env:IDF_PATH/tools/idf_tools.py" install --targets=esp32
python "$env:IDF_PATH/tools/idf_tools.py" install-python-env
python tools/prepare.py
. "$env:IDF_PATH/export.ps1"
```

`ESP_IDF_SHELL` は PowerShell 7 を明示し、Python の起動に使うツールを SDK がシェルと誤認しないようにします。`prepare.py` は固定したコミットと `docs/submodules.lock` の全27件を照合します。13ファイルへの変更をこの SDK 内に限定し、無音フレームを `generated/silence.h` に抽出します。続けて `tools/vectors.py` が SDK のコーデックを PC 用にビルドし、通知音を `generated/tones.h`、計測用の信号を `generated/vectors.h` に生成して復号結果を検査します。既知の出力のハッシュを SDK の `.git/intercom.json` に記録します。対象ファイルに別の編集があれば停止します。適用内容は `git -C $env:IDF_PATH diff` で点検できます。改修を破棄したい場合は、新規の専用ディレクトリに未変更の SDK を取得します。

3. 必要な版をビルドします。版ごとに設定とビルド出力を別のディレクトリに置きます。設定を変更した場合は新規のビルドディレクトリで作り直します。

```powershell
python "$env:IDF_PATH/tools/idf.py" -B build-device -D SDKCONFIG=$base/src/build-device/sdkconfig build

python "$env:IDF_PATH/tools/idf.py" -B build-probe -D SDKCONFIG=$base/src/build-probe/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.probe" build

python "$env:IDF_PATH/tools/idf.py" -B build-lab -D SDKCONFIG=$base/src/build-lab/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.lab" build
```

| 版 | 電源投入時 | USB からの操作 | 用途 |
|---|---|---|---|
| `device` | 無線開始 | 診断の受信のみ | 通常利用 |
| `probe` | 無線開始 | 限定した試験指示 | P1・P2、合成信号の経路と復旧。USB から実音声の通話は開始できない |
| `lab` | `RADIO OFF` で待機 | 診断の受信のみ | 許可された別の試験環境専用。更新ツールの対象外 |

3版とも本体操作で機器を登録・解除し、音量を保存できます。生成ヘッダーはリポジトリに含めません。再生成だけを行うときは、準備済みの SDK で `python tools/vectors.py` を実行します。

## 既存登録を保つ更新と復旧

書き込み先は USB を接続した対象個体に限定します。USB 変換器名、ポート番号、フラッシュ容量だけで個体を断定できません。対象を特定し、保全担当の退避・復旧確保と無線利用条件を確認した場合だけ `--preserved` を付けます。値は例示用の変数に入れます。以下の `COM番号` は実際の対象ポートに置き換えます。

```powershell
[System.IO.Ports.SerialPort]::GetPortNames()
$port = 'COM番号'
Get-FileHash build-device/intercom.bin
python tools/flash.py $port device --preserved
```

**両方の登録済み機器が起動していると、書き込み後のリセットでも自動的にマイク音声が相手に届きます。** 通話してよい環境で作業してください。計測時は `device` を `probe` に替えます。更新前に通話を終了し、無線停止表示を確認してシリアルを解放します。ツールは書き込むアプリの設定、サイズ、末尾の SHA-256、対応 ELF の埋め込みハッシュ、版の識別子、登録と音量制御に必要なシンボルを確認します。これらは版の取り違えを検出する検査です。個体の特定や電子署名による真正性確認は別途必要です。

| 確認対象 | 書き込み条件と変更範囲 |
|---|---|
| フラッシュ | ESP32、4 MiB、暗号化とセキュアブートが無効。設定変更はしない |
| パーティション表 | 開始 `0x8000`、長さ `0xc00`。ROM 経由で表を一時ファイルに読み、MD5 と以下の2エントリーを確認。検査後はファイルを削除。表は書き換えない |
| factory アプリ | 開始 `0x10000`、長さ `0x200000`、終端 `0x210000` 未満。アプリの実サイズを含む消去セクターだけが対象 |
| nvs | 開始 `0x3e0000`、長さ `0x10000`、終端 `0x3f0000` 未満。更新ツールは読み出し・初期化・消去・書き換えを行わない |

起動したアプリはこの NVS に Bluetooth の鍵と A / B のアドレス・表示名・音量を保存します。アプリだけを更新したときは、保存済みの割り当てを引き継ぎます。旧版の鍵しかない場合は機種名や保存順で割り当てず、`PAIR A` / `PAIR B` で機器を指定して確認します。

`tools/flash.py` は別途導入した esptool のコマンドで容量、保護設定、パーティション表を順に確認します。検査中は USB ケーブルや接続先を変更しないでください。確認に失敗した場合は書き込みません。検査に通ると `intercom.bin` だけを書き、`Hash of data verified.` を確認します。ブートローダー、表、その他の領域は書き込み対象外です。ビルド末尾に SDK が出す一括書き込み例は使いません。起動と自動接続を確認してください。無線を停止するには GPIO35 を約1.6秒長押しします。

- 条件不一致、タグ違い、エラーの場合は停止します。登録が見つからない場合は、保存内容と更新前の版を確認します。復旧のために `RESET ALL` を実行すると既存の鍵を失います。
- 転送中断時は電源と接続先を確認し、保全を維持したまま同じ検証済みアプリを同じ手順で書き直します。書き込み確認が得られない場合、元の状態への復帰が必要な場合は、保全担当が環境外で確保した復旧手順を使います。旧ファームウェア、鍵、退避物を開発環境へ渡しません。
- `lab` の試験では、同じ配置の試験用個体を使います。更新ツールは `lab` を拒否します。

## 本体の操作

縦向きで USB 端子を下にした配置を想定しています。起動時はボタンを離します。GPIO0 で選択し、GPIO35 で決定します。短押しは離したときに確定します。`TALKING` と `MENU` は無操作15秒で消灯します。消灯中の最初の操作は長押しも含めて点灯だけです。

### 初回登録と入れ替え（UC-5）

1. 片方のヘッドセットをペアリング待ちにします。`SETUP` または `READY` で `PAIR A` か `PAIR B` を選んで決定します。入れ替え時は対象側の制御接続をいったん切ります。
2. `SCANNING...` が終わると候補の番号、名前、受信強度が表示されます。GPIO0 で各候補、`RESCAN`、`CANCEL` を順に選べます。候補がない場合は `RESCAN` から始まります。`HFP READY` は探索時に Hands-Free のサービスを広告した機器です。`HFP?` でも選択できます。
3. 目的の機器で `PAIR THIS` を決定します。名前が同じでも別の候補です。名前や受信強度だけでは相手を認証できないため、管理下の対象機器を確認して操作します。選択したアドレスだけに最長30秒間、SSP による登録を許可します。PIN・パスキー入力には対応しません。
4. `AUTH...` → `CHECK MSBC` と進み、広帯域音声とデータの往復を確認すると `PAIRED OK` が表示され、登録した側に通知音が出ます。反対側の登録と音量は変わりません。探索中と登録中は GPIO35 で中止できます。中止・認証失敗・`NO MSBC` では新しい機器に切り替えません。
5. もう一方も登録し、`CALL` を決定します。以後は電源投入時に自動接続します。登録・解除の処理中は、完了通知を受けるまで次の登録を開始しません。

### 接続、通話、音量と停止（UC-1〜4・8）

| 画面 | 操作と結果 |
|---|---|
| `OFF`（`RADIO OFF`） | GPIO35 で無線を開始。2台の割り当てと鍵がそろっていれば自動接続し、そろっていなければメニューへ |
| `CONNECTING` | A / B の `DIALING`、`SLC`、`MSBC WAIT`、`MSBC OK` を確認。GPIO35 の `CANCEL` で再試行を中止 |
| `TALKING` | GPIO0 で `VOL A` → `VOL B` → `END CALL` の順に選択。GPIO35 で決定。初期選択は `VOL A` |
| `VOLUME` | GPIO0 で −1、GPIO35 で ＋1。バーと `LEVEL nn/15` で確認。3秒間操作しないと `TALKING` の `VOL A` に復帰 |
| `MENU`（`SETUP` / `READY`） | 2台登録時は `CALL` で開始。ほかに `PAIR A`、`PAIR B`、登録があるときは `RESET ALL` を選択可能 |
| `ERROR` | 理由を記録し、GPIO35 を約1.6秒長押しして無線停止・再起動。短押しで再開しない |

- 音量は登録時に 8/15 です。変更した側だけに `+VGS` を送り、次の接続時にも設定します。イヤホンの `AT+VGS` 通知も保存します。機器側の実際の音量対応、特に下限で無音になるかは機種によって確認してください。
- 通話開始と終了は両側、相手切断は残った側、音量変更は変更側に通知音が出ます。`TALKING` は基板内で中継が成立した表示です。聞こえ方は両側で確認します。
- `END CALL` はマイク中継を直ちに止め、通知音の後に音声接続（eSCO）を閉じます。制御接続（SLC）を保ち、自動再開を止めます。`CALL` で音声を開き直せます。片方向だけ無音のときもこの操作を使います。
- 点灯中に GPIO35 を約1.6秒長押しすると、音声を止めて制御切断を要求し、約700 ms 後にソフトウェア再起動して `RADIO OFF` になります。異常リセット後も無線は自動開始しません。

### 全登録の初期化（UC-6）

`RESET ALL` は `NO CANCEL` が初期選択です。GPIO35 を押すだけなら取り消します。GPIO0 で `YES ERASE` に切り替えてから GPIO35 を押すと、制御切断後に本体の全 Classic 登録鍵と A / B の割り当てを消し、両側の音量を 8 に戻します。`CLEARING` から `CLEARED` になるまで待ちます。ヘッドセット側の登録は各機器で管理します。

### 表示から判断すること

| 表示 | 意味と対処 |
|---|---|
| `CTRL LOST` / `LINK LOST` / `NO DATA` | 中継を停止。電源、距離、他ホストとの接続を確認。通常通話では自動復帰を試みる |
| `REOPEN` | A の初回音声データが遅れたため、通話開始前に音声だけを一度開き直す |
| `RETRY SOON` | 約2秒後に接続を再試行。GPIO35 で中止可能 |
| `SYNC FULL` | 同期接続が上限で拒否された。他ホストとの接続を確認 |
| `AUTH FAIL` / `AUTH TIME` | 認証失敗または時間切れ。機器とペアリング待ち状態を確認 |
| `NO MSBC` / `MSBC TIME` | 広帯域通話を確認できない。CVSD のみの通話には切り替えない |
| `VGS ERROR` | 音量変更要求を送れなかった。値を確認して再操作 |
| `STOP TIME` / `BOND ERROR` / `NVS ERROR` | 終了通知の時間切れ、鍵の処理異常、設定の読み書き異常。長押しで再起動。異常が続く場合はレイアウトと保存状態を確認し、無条件に消去しない |
