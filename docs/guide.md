# 環境構築と本体の操作

対象は 0.2.10 です。R-01〜03、R-07〜11、F-01〜13、N-07・09・10 に対応します。

## 機材と前提

| 用途 | 必要なもの |
|---|---|
| 通常利用 | T-Display V1.1（ESP32、4 MB、PSRAM 不使用）1枚、USB 電源、BTR5 と BTR7 各1台、各利用者のイヤホンと通話用マイク |
| 開発・計測時のみ | Windows PC、USB データケーブル。音響測定では別に、校正した同期収録系、基準マイク、試験信号の再生系、イヤホン出力の測定治具 |
| 既存登録の利用 | 本体に国内利用可能な指定2台だけが登録済み。使用個体の認証、無改造のアンテナ・無線回路、変更範囲、保全担当による実装環境外での退避と復旧手順を事前確認 |

**電波を出す前に**、使用する個体の技適表示、型式、証明の対象と改修範囲を照合します。アンテナ・送信電力・RF/PHY の設定を変えないことだけで、改修後も証明の範囲に収まるとは判断できません。確認できない場合は無線を使わず、メーカーや登録証明機関などに確認してください。本体の起動時に無線が始まるため、書き込み前に確認を済ませてください。PC だけで行うビルド・試験に基板は不要です。

機器の向き、距離、実際に選ばれているマイク、イヤホン、音量を記録してください。相手はほかのホストとの接続を解除します。通常の接続時にペアリング操作は不要です。実機で確認していない機種、基板版、無線構成には適用しません。

## 新規環境でのビルド

検証環境は Windows、PowerShell 7.6、Git for Windows 2.56.1、Python 3.13.17、Clang 23.1.7（x86_64-w64-windows-gnu）です。Clang は試験データの生成と PC 試験に使います。通常版単体のビルドには不要です。[Espressif の開発環境手順](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/get-started/index.html) に対応します。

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
$env:Path = "$(Split-Path (py -3.13 -c 'import sys;print(sys.executable)'));$env:Path"
Set-Location "$base\src"
git clone --depth 1 --branch v5.5.6 --single-branch https://github.com/espressif/esp-idf.git $env:IDF_PATH
git -C $env:IDF_PATH config core.longpaths true
git -C $env:IDF_PATH submodule update --init --recursive --depth 1 --jobs 6
python "$env:IDF_PATH/tools/idf_tools.py" install --targets=esp32
python "$env:IDF_PATH/tools/idf_tools.py" install-python-env
python tools/prepare.py
. "$env:IDF_PATH/export.ps1"
```

`ESP_IDF_SHELL` は PowerShell 7 を明示し、Python の起動に使うツールを SDK がシェルと誤認しないようにします。`prepare.py` は固定したコミットと `docs/submodules.lock` の全27件を照合します。12ファイルへの変更をこの SDK 内に限定し、無音フレームを `generated/silence.h` に抽出します。既知の出力のハッシュを SDK の `.git/intercom.json` に記録します。対象ファイルに別の編集があれば停止します。適用内容は `git -C $env:IDF_PATH diff` で点検できます。改修を破棄したい場合は、新規の専用ディレクトリに未変更の SDK を取得します。

3. 必要な版をビルドします。版ごとに設定とビルド出力を別のディレクトリに置きます。設定を変更した場合は新規のビルドディレクトリで作り直します。

```powershell
python "$env:IDF_PATH/tools/idf.py" -B build-device -D SDKCONFIG=$base/src/build-device/sdkconfig build

python tools/vectors.py
python "$env:IDF_PATH/tools/idf.py" -B build-probe -D SDKCONFIG=$base/src/build-probe/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.probe" build

python "$env:IDF_PATH/tools/idf.py" -B build-lab -D SDKCONFIG=$base/src/build-lab/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.lab" build
```

| 版 | 登録領域 | USB からの操作 | 用途 |
|---|---|---|---|
| `device` | 読み取り専用 | 診断の受信のみ | 本体操作、既存登録で通話 |
| `probe` | 読み取り専用 | 限定した試験指示 | 本体操作に加えて P1・P2、合成信号の経路と復旧。USB から実音声の通話は開始できない |
| `lab` | 書き込み可 | 診断の受信のみ | 許可された別環境での登録・解除。既存登録を保全する対象個体では使用禁止 |

## 既存登録を保つ更新と復旧

書き込み先は USB を接続した対象個体に限定します。USB 変換器名、ポート番号、フラッシュ容量だけで個体を断定できません。対象を特定し、保全担当の退避・復旧確保と無線利用条件を確認した場合だけ `--preserved` を付けます。値は例示用の変数に入れます。以下の `COM番号` は実際の対象ポートに置き換えます。

```powershell
[System.IO.Ports.SerialPort]::GetPortNames()
$port = 'COM番号'
Get-FileHash build-device/intercom.bin
python tools/flash.py $port device --preserved
```

**両方の登録済み機器が起動していると、書き込み後のリセットでも自動的にマイク音声が相手に届きます。** 通話してよい環境で作業してください。計測時は `device` を `probe` に替えます。更新前に通話を終了し、無線停止表示を確認してシリアルを解放します。ツールは書き込むアプリの設定、サイズ、末尾の SHA-256、対応 ELF の埋め込みハッシュと登録操作用シンボルの有無を確認します。これらは版の取り違えを検出する検査です。個体の特定や電子署名による真正性確認は別途必要です。

| 確認対象 | 書き込み条件と変更範囲 |
|---|---|
| フラッシュ | ESP32、4 MiB、暗号化とセキュアブートが無効。設定変更はしない |
| パーティション表 | 開始 `0x8000`、長さ `0xc00`。ROM 経由で表を一時ファイルに読み、MD5 と以下の2エントリーを確認。検査後はファイルを削除。表は書き換えない |
| factory アプリ | 開始 `0x10000`、長さ `0x200000`、終端 `0x210000` 未満。アプリの実サイズを含む消去セクターだけが対象 |
| nvs | 開始 `0x3e0000`、長さ `0x10000`、終端 `0x3f0000` 未満。退避、初期化、消去、書き換えを行わない |

`tools/flash.py` は別途導入した esptool のコマンドで容量、保護設定、パーティション表を順に確認します。検査中は USB ケーブルや接続先を変更しないでください。確認に失敗した場合は書き込みません。検査に通ると `intercom.bin` だけを書き、`Hash of data verified.` を確認します。ブートローダー、表、その他の領域は書き込み対象外です。ビルド末尾に SDK が出す一括書き込み例は使いません。起動と自動接続を確認してください。無線を停止するには GPIO35 を約1.6秒長押しします。

- 条件不一致、タグ違い、エラー、登録数が2件でない場合は停止します。片方に接続できなくても、既存登録の初期化・削除・再登録をしません。
- 転送中断時は電源と接続先を確認し、保全を維持したまま同じ検証済みアプリを同じ手順で書き直します。書き込み確認が得られない場合、元の状態への復帰が必要な場合は、保全担当が環境外で確保した復旧手順を使います。旧ファームウェア、鍵、退避物を開発環境へ渡しません。
- 新規登録用 `lab` の実機試験は、この保全対象から分離した別途許可済みの試験環境に限定します。試験管理者が同じレイアウトと空の試験用 NVS を持つ個体に `build-lab/intercom.bin` をアプリ位置へ導入します。保全用ツールは `lab` の書き込みを拒否します。既存登録中のヘッドセット側の登録変更にも別途許可が必要です。

## 本体の操作

縦向き、USB 端子を下にした配置を想定しています。実際の上下、表示位置、各ボタンの位置は現地で確認します。ボタンは起動時に離してください。短押しは離した時に確定します。選べる操作だけが表示されます。通常版と計測版は、電源を入れると登録済みの両側を識別し、自動で通話を始めます。片側の電源が後から入っても再確認します。`TALKING` は、両側の音声接続と基板内の双方向中継が動作している表示です。相手のイヤホンで聞こえることは双方の声で確認してください。手動で停止した後は、未識別の登録先があるときは `CHECK`、両側を識別できたときは `CALL` を選べます。

| 表示・操作 | 結果 |
|---|---|
| `RADIO OFF` → GPIO35 短押し | 通常版・計測版は無線を開始し、登録先を確認して通話を開始。`A BTR5`、`B BTR7` の行を確認 |
| GPIO0 短押し | 待機中の操作を順に選択。実行は GPIO35 短押し |
| `CHECK HF` や `UNKNOWN` → `CHECK` | 機器の電源と他ホストの切断を確認し、未識別の登録先だけを再照会。両側を識別すると `CAN START` |
| 電源投入時の自動開始、または `CALL` → GPIO35 短押し | `CONNECTING` → `CONTROL` → `AUDIO WAIT` → `MSBC WAIT` → `MSBC OK`。両側の準備が完了すると `TALKING` |
| `P1 A`、`P1 B`、`P2 AB` | 送信内容が無音の試験。`TEST ONLY` 表示中に利用者音声は中継しない |
| 準備中の `CANCEL`、通話中の `END CALL`、試験中の `35 END` で GPIO35 短押し | 通話の自動再開を取り消す。音声接続を開いている場合は `ENDING` の間に閉じて待機へ戻る。可能な側の制御接続を残す |
| `CTRL LOST`、`LINK LOST`、`NO DATA` | 中継停止。対象機器の電源、距離、他ホストの状態を確認。通常通話では終了処理の完了後に自動で再接続する |
| `REOPEN` | BTR5 の接続直後に正常な入力の到着が遅れたため、通話開始前に BTR5 の音声だけを一度開き直す。基板の操作は不要 |
| `RETRY SOON` | 約2秒後に未識別側を再確認、または通話を再開。`CANCEL` で GPIO35 を短押しすると自動処理を中止する |
| `TALKING` で片方向だけ聞こえない | `END CALL` で GPIO35 を短押しし、待機に戻って `CALL` を短押しする。両側の制御を維持したまま音声を再開できる。発生した方向と直前に再接続した機器を記録する |
| `STOP TIME` | 終了に30秒以上かかった。終了通知を待っている間は新規接続を行わない。自動再開が有効なら `CANCEL` で取り消せる。通知が戻らない場合は GPIO35 の長押しで無線を停止する |
| `SYNC FULL` | 表示された側の同期接続が上限で拒否された。両側がほかのホストに接続していないことを確認。通常通話では終了処理を待って再試行する。登録は保持される |
| `NO MSBC`、`MSBC TIME` | 対象側が広帯域通話に入れない。狭帯域通話は行わない。相手側の通話設定を確認 |
| 無線動作中に GPIO35 を約1.6秒長押し | 音声を停止し、制御切断を要求。約700 ms 後にソフトウェア再起動し、`RADIO OFF` に戻る。最下段の `HOLD35 OFF` が目印。`HOLD 35` 表示の異常時も同じ |

`lab` の初回登録では指定の一方だけを登録待ちにし、`ADD A` または `ADD B` を選びます。該当機種の候補が1台だけの場合に機種名を表示します。GPIO0 で取り消し、GPIO35 で確定します。確定後、選択したアドレスに限って最長30秒間登録を許可します。同名機器のなりすましを名前だけで識別することはできません。管理下の対象機器だけで行います。2台目も同様です。電源を入れ直して登録の保持を確認します。

解除は対象側の制御接続がないときに `DELETE A` または `DELETE B` を選び、もう一度 GPIO35 で確定します。GPIO0 で取り消せます。対象側が制御接続中の場合は削除操作が表示されません。GPIO35 を長押しして無線を停止し、再度開始してから、通話開始前に操作します。解除後にもう一方の登録と接続を確認します。全消去操作はありません。
