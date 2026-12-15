# 0.3.0 の設計と根拠

実用版の [8ユースケース](practical-ui-spec.md) と [画面シミュレーター](ui-simulator.html) を基に実装しました。0.3.0 の検証は PC 上で行いました。以下の実機での測定値と不具合の事例は 0.2.10 以前の記録です。

2026-12-14 から 15 日にかけて Codex が、要求された外部動作と下記の採用版を基に設計・実装・試験しました。通信・音声の調査は公式 SDK とその対応文書で完結させています。SDK 内の外部参照先は調査に使いません。AI の事前学習や引き渡し前の環境は本作業から検証できません。独立性、権利非侵害、公開可否に関する保証はありません。

## 参照した資料

以下の資料は 2026-12-14 に参照を開始し、15 日にも SDK と許諾表示を確認しました。パスは [Espressif ESP-IDF v5.5.6](https://github.com/espressif/esp-idf/tree/v5.5.6) の commit `880a203ae603d08a94d06aa01e0d6761958e5e9e` が基準です。サブモジュールのパスとコミットは [submodules.lock](submodules.lock) に記載しています。

| ID、発行元 | 参照箇所・用途 | 要件 |
|---|---|---|
| S1 LILYGO | [T-Display](https://wiki.lilygo.cc/products/t-display-series/t-display/) の仕様、Display、Buttons。4 MB、ST7789V、2ボタン、ピンの対応だけに使用 | R-01・08、F-06 |
| S2 LILYGO 掲載 | [認証一覧](https://lilygo.cc/en-us/pages/certifications)、[T-Display V1.1 の証明書](https://cdn.shopify.com/s/files/1/0617/7190/7253/files/Shenzhen_Xin_Yuan_211-211207_MIC_Radio_Certificate_compressed.pdf?v=1692410202) の型式、番号、アンテナ。個体のラベル照合は別作業 | R-11 |
| S5 Espressif | [開発環境](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/get-started/index.html)、`tools/idf_tools.py`、`tools/tools.json`、`Kconfig` の `APP_REPRODUCIBLE_BUILD` | R-10・13、N-07 |
| S6 Espressif | [HFP AG API](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/api-reference/bluetooth/esp_hf_ag.html) の登録、制御・音声接続とイベント、[設定リファレンス](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/api-reference/kconfig-reference.html#config-bt-hfp-use-external-codec) の HCI、外部コーデック、WBS と下記の実装 | R-02〜06・12、F-03・05・10・13 |
| S7 Espressif | [著作権とライセンス](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/COPYRIGHT.html)、`docs/en/COPYRIGHT.rst`、ファイル冒頭と各配下のライセンス。記述の相違はファイル別に確認 | R-10・13、A-12 |

### 書き込み前の検査

2026-12-15 に、PC 側の `tools/flash.py` から [esptool のコマンド](https://docs.espressif.com/projects/esptool/en/release-v4/esp32/esptool/basic-commands.html) を呼ぶようにしました。ESP32 の状態確認は固定版 SDK の `components/soc/esp32/register/soc/` の `reg_base.h` と `efuse_reg.h`、`components/efuse/esp32/esp_efuse_table.csv` のブロック 0 に基づきます。`0x3ff5a000` のビット20〜26のうち立っているビットの数が奇数のとき、または `0x3ff5a018` のビット4・5のいずれかが立っているときは更新しません。容量、保護設定、パーティション表の検査に失敗しても停止します。

## 電源投入から通話開始、切断からの復帰

`main/main.c` の `boot_radio` は各版で A / B の設定を読み込み、`device` と `probe` で `esp_reset_reason() == ESP_RST_POWERON` の場合だけ無線を自動開始します。`lab` は常に `OFF` から始めます。GPIO35 の長押しは音声を止めてから `esp_restart()` で再起動します。`ESP_RST_SW` と異常リセット時は自動送話しません。根拠は ESP-IDF v5.5.6 の `components/esp_system/include/esp_system.h` の `esp_reset_reason_t` と `components/esp_system/port/soc/esp32/reset_reason.c` の `get_reset_reason` です。

- `OFF` からの本体操作でも自動接続を要求します。無線初期化後に A / B の両方を登録鍵と照合できれば `CONNECTING`、不足なら `MENU` に入ります。計測版の USB 指示 `O` は試験のため無線だけを開始します。
- `want_call` が有効な間は `start_mode` と `progress` が制御・音声接続を順に開きます。片側が切れた場合や正常音声が途絶えた場合は両側の古い入力を破棄し、必要な終了通知がそろってから2秒後に再試行します。再試行中も両側が準備できるまで送話しません。
- `END CALL` は音声だけを閉じ、制御接続を維持します。直後に `CALL` を決定しても両側の音声終了を確認してから開き直します。`END CALL`・`CANCEL`・無線停止・致命エラーは自動再開の要求を取り消します。単独・合成試験は自動再開しません。

### BTR5 の再接続時に音声が片方向になる事象（旧版の実測）

計測版 0.2.10 では、電源投入相当のリセットから約16秒で自動通話に入りました。基板からの制御切断は A / B 各10回で復帰し、合成入力で45分0.938秒の連続中継を確認しました。BTR5 の電源を戻した試験は対策後3回とも双方向で聞こえ、うち2回は本体操作なしで復帰しました。

2026-12-15 の現地試験で、BTR5 の制御再接続直後に BTR7 → BTR5 が聞こえない事象がありました。送受信の計数は両側とも進み、本体で通話終了・開始を選び直すと両方向とも聞こえました。BTR5 の音声開始から最初の正常受信までの時間は、制御再接続直後に1,310・1,430 ms、手動での音声再開後に102 ms でした。前者のうち1,310 ms の回は聞こえたので、遅さだけで障害を断定できません。

- `main/main.c` の `fresh_a` は、新たな A の制御接続で最初の音声準備を区別します。最初の正常受信が1,000 ms 以上なら `progress` が B の音声要求前に A の音声を一度閉じます。制御は両方維持し、終了通知と待機を経て音声接続をやり直します。最初の接続には相手のマイク音声を送りません。2回目の準備も遅かった場合に同じ処理を繰り返しません。試験用の単独接続や合成入力では行いません。1,000 ms はこの個体で試すための実測に基づく値です。原因が確定したことや再生の成功を意味しません。
- 計測版では、`main/relay.c` で有効な通常の中継入力と送信を受け付けた相手向けの本体のスケール値を、件数だけに集計します。ESP-IDF v5.5.6 の `components/bt/host/bluedroid/external/sbc/encoder/srce/sbc_encoder.c` の `SBC_Encoder` と `sbc_packing.c` の `EncPacking` を参照しました。CRC 後の4バイトにある8個の4ビット値で、上位ビットの有無を分けます。音声本体も個別の値も出力しません。中継・再接続の判断に使わず、無音でも処理を止めません。F-05・07・10、N-09 に対応します。

## 2台の状態と送受信を分ける

1. `main/radio.c` が Classic 専用コントローラーと Bluedroid AG を開始します。接続相手は HF です。電話発着信処理を持たず、通話状態照会には発着信なしと応答します。Wi-Fi は初期化・開始しません。`components/bt/controller/esp32/Kconfig.in` の ACL と同期接続数を各2、`components/bt/host/bluedroid/Kconfig.in` で HFP AG、HCI 音声経路、外部コーデック処理、WBS を選びます。ここで外部処理はアプリによる圧縮フレームの取り扱いを意味します。追加ハードウェアはありません。
2. `main/main.c` の `profile_ready` で、保存した各スロットの BD アドレスと Classic 登録一覧を照合します。`known` の下位2ビットが A / B の有効性を示します。`side_of` はそのアドレスで各イベントの対象を決めます。名前、登録順、接続順を判定に使いません。アドレスをログに出しません。
3. `control.c` の `begin/advance/finish` が必要な制御接続をそろえてから、音声を順に開きます。両側を使用するときは、A の正常受信と送信完了を確認して B の音声を要求します。制御接続30秒、音声接続15秒、各データ待ち5秒、終了処理30秒を上限とします。片側の通信停止から切断通知までに従来の8秒を超えたため、`stack/btm/btm_acl.c` の初期値 `HCI_DEFAULT_INACT_TOUT`（`stack/include/stack/hcidefs.h` では20秒）を考慮し、制御待ちの取り消しと同じ時間にしました。`esp_gap_bt_api.h` の `esp_bt_gap_set_page_timeout` に `0x4000` を指定し、呼び出し待ちの設定値を 10.24 秒（1単位0.625 ms）としました。15秒で制御接続を諦めた後に接続通知が到来した実測を受け、制御待ちを延ばしました。停止要求中の遅延接続は切断し、終了できない場合は `STOP TIME` を表示します。0.3.0 の主タスクは終了タイムアウトを致命エラーとし、長押し再起動まで新たな接続を開きません。片側の切断時は両側の中継を止め、通常通話の要求が有効なら残る制御接続を利用して再開します。

   `stack/btm/btm_sco.c` で発信側の `HCI_ERR_MAX_NUM_OF_SCOS`（`hcidefs.h` の 0x0A）を検出したら `ic_sync_full` で該当側に通知します。該当側に `SYNC FULL` を表示し、今回の音声接続を終了します。B が2本目として拒否された場合は、既存の A の音声を閉じてから A の制御も解放します。B の制御を残して A を開き直すと両側が復帰した2例に基づく処理です。次の試行で A の制御から作り直します。接続数の拒否と送信待ち枠の不足は別に集計します。
4. `main/audio.c` で相手のアドレスと音声ハンドルの組み合わせを照合し、`main/relay.c` が2つの独立した列を管理します。主タスクと BTU の共有区間だけを排他制御します。主タスクは約10 ms 周期で状態を進めます。汎用の制御イベントキューは24件で、あふれたら中継と登録受付を停止します。音声本体をこのキューに渡しません。

## SDK の内部変更

公開 API だけでは受信・送信両方の対応を保証できませんでした。採用版の `btc_hf_ag.c` は受信通知で先頭要素の同期ハンドルを参照し、`btc_hf_ag_audio_data_send` は直近の接続を選びます。BTA の音声状態とヘッダーの連番にも共有箇所があります。コントローラーの枠数と登録数だけではこの動作は変わりません。

`tools/prepare.py` の `edit` が固定コミットのファイルを読み、指定行範囲に変更を加えます。置換文中の `@line(N)` は変更前の同じファイルの N 行目を使います。番号は1から数え、直前の編集で行が移動しても参照先は変わりません。`ag_line` は送信バッファーの確保、待受状態の判定、タイマーの停止に使う記述を指定ファイルから取得します。既存のコードを含む差分ファイルは同梱しません。

`per_link` は音声状態の参照を制御ブロック別に変更し、共通のパラメーター設定は共用します。元のファイルと生成後のファイルの差分は専用 SDK で `git diff` により再生成できます。下表の相対パスは `components/bt/host/bluedroid/` 配下です。最後の1件だけ SDK ルートから示します。

| 対象 | 変更の目的、関数・設定 |
|---|---|
| `common/include/common/bt_target.h` | `BTM_MAX_SCO_LINKS_AG` を2にする |
| `btc/profile/std/include/btc_hf_ag.h` | `BTC_HF_NUM_CB` を2にする |
| `btc/profile/std/hf_ag/btc_hf_ag.c` | HFP に絞り、2枠の登録完了を待って初期化完了を通知。音声認識による音声の自動開始を抑止 |
| `bta/hf_ag/include/bta_ag_int.h` | `BTA_AG_NUM_SCB` を2にし、各 SCB の音声状態を別々に保持 |
| `bta/hf_ag/bta_ag_main.c` | 機能有効化だけで先頭の合意済みコーデックを決めない |
| `bta/hf_ag/bta_ag_act.c` | `bta_ag_start_open` で制御接続作成時のロール交代を抑制。`bta_ag_rfc_fail/close` で前回のコーデック合意を破棄 |
| `bta/hf_ag/bta_ag_cmd.c` | 機器別に BAC による更新と BCS の一致を確認。機器からの自動音声開始要求 BCC を拒否 |
| `bta/hf_ag/bta_ag_sco.c` | `bta_ag_sco_event`、接続・切断通知、交渉、音声受信を機器別に処理。待受解除を実リンク切断と区別。コーデック交渉中の終了でもタイマーを止め、音声終了を通知。広帯域の合意、実際の eSCO、透過モードがそろわない場合は通話を許可しない |
| `stack/btm/btm_sco.c` | `BTM_WriteScoData` の送信待ちを各2パケットまでに制限。`btm_sco_check_send_pkts` でコントローラーの同時送信枠をリンク別に制限。音声または ACL の切断時に未完了分を返却。`btm_sco_process_num_completed_pkts` でハンドル別の完了数を通知 |
| `stack/btm/btm_sec.c` | `btm_io_capabilities_req`、`btm_sec_pin_code_request` でアプリが選択した登録対象に限定 |
| `btc/core/btc_dm.c` | `btc_dm_auth_cmpl_evt` で新規の鍵保存を登録許可中の相手に限り、認証失敗時の既存登録自動削除を抑止 |
| `btc/core/btc_config.c` | 初期化直後に読み込んだ鍵情報を無条件に書き戻す処理を除去 |
| `components/bt/common/osi/config.c` | 各版で鍵の保存を許可し、`config_save` の失敗を `ic_bond_error` でアプリに通知 |

改修は採用バージョン専用です。SDK 更新時は対象行、構造体の寿命、スレッド、送信バッファーの所有権、完了通知、登録制御を再調査し、P0〜P5 と権利確認を再実施します。メーカー提供コントローラーバイナリー、アンテナ、送信電力、RF/PHY の設定を変更しません。

## 正常音声と試験データ（R-04〜06・12、N-01・08）

- `stack/btm/btm_sco.c` の受信処理が実ハンドルから求めた SCO 番号を `ic_owner` が SCB に対応付けます。`BTM_ReadScoHandle` とアドレスを同時に確認します。AG/HF というプロファイル上の役割とは別に `BTM_GetRole` で実ロールを取得します。定数の参照箇所は `stack/include/stack/btm_api.h`、`hcidefs.h` と `bta/include/bta/bta_ag_api.h` です。
- F-02・03・07、N-04。B の単独接続で基板が Slave のとき正常入力を得られず、制御を残して2台を接続し Master になった後は B 単独でも正常に受信できました。`bta/hf_ag/bta_ag_act.c` の発信時、サービス探索前に `L2CA_SetDesireRole(L2CAP_ROLE_DISALLOW_SWITCH)` を呼びます。`stack/l2cap/l2c_api.c` の同関数と `stack/l2cap/l2c_utils.c` の `l2cu_create_conn_after_switch`、`stack/include/stack/l2c_api.h` の定義に基づき、発信による ACL 作成時にロール交代を許可しない設定です。接続後の設定についても、同じ箇所で `bta_sys_clear_default_policy(BTA_ID_AG, HCI_ENABLE_MASTER_SLAVE_SWITCH)` を呼びます。`bta/sys/bta_sys_conn.c`、`bta/dm/bta_dm_act.c` の `bta_dm_policy_cback`、`stack/btm/btm_acl.c` の `BTM_SetDefaultLinkPolicy` を経由し、新しいリンクの既定設定からロール交代のビットを外します。B の再接続時に接続作成時だけの設定では Slave のまま音声要求に至り、2本目を拒否されたことへの対策です。両方の設定はスタック共通で、発信先は割り当てた相手または本体で選択した登録候補に限ります。既にあるリンクの実ロールや相手の動作は仮定せず、`BTM_GetRole` の値を音声開始前と受信時に計測します。
- `external/sbc/encoder/srce/sbc_encoder.c` の `SBC_Encoder_Init` で mSBC はモノラル、16 kHz、15ブロック、8サブバンドです。120標本分は7.5 ms に相当します。`bta/hf_ag/include/bta_ag_int.h` と `bta_ag_sco_data_send_msbc` に従い、転送単位60バイトからヘッダー2バイトと末尾1バイトを分けます。30バイトの前後半も処理します。実機で確認した組み合わせは両側とも60バイトです。30バイトの組み合わせは PC 試験でのみ確認しました。受信と送信の前後半を別々に管理し、後半を待つ間に有効なヘッダーと本体先頭の検査を通る新しい前半を受けると、古い前半を破棄します。後半が偶然この条件に一致する場合や前後半自体の順序が逆転する場合を完全には識別できません。
- `valid_body` は `external/sbc/encoder/include/sbc_encoder.h` と `srce/sbc_packing.c` の `EncPacking` に基づき、同期値、予約部、CRC 対象部分を確認します。初期値 `0x0f`、更新値 `0x1d` を使い、本体の添字1、2、4〜7を検査します。すべてのビットを検出できる検査ではありません。コントローラーの状態 `BTM_SCO_DATA_CORRECT`、長さ、転送ヘッダーも併用します。
- `relay_packet` は相手側が受け取った正常な本体57バイトを送信先ごとの新しい転送ヘッダーに挟みます。連番の組み立ては `btc/profile/std/hf_ag/bta_ag_co.c` の `bta_ag_h2_header` に基づき、出力先別に進めます。通常の中継には符号器・復号器や発話判定は入りません。機器自身の自声モニターは別途聴取で判別します。
- 各入力に新着順の固定長3フレームを置きます。満杯時は最古を捨て、取り出し時に24 ms 以上経過したものを捨てます。値は3フレーム相当の22.5 ms と時刻の分解能を考慮した独自の初期値です。24 ms はアプリの待ち行列の判定値で、無線や機器を含む遅延上限ではありません。正常入力または送信完了が100 ms 止まると両列を破棄して再び準備状態にします。開閉・切断時も保留中の本体と前後半を消します。
- 双方で正常な本体を受け取り、各側で少なくとも1フレーム分の送信完了を得るまでは無音を送ります。準備前の入力は保持しません。破損、欠落、送る本体がない場合にも直前の音声を繰り返しません。無音は `external/sbc/plc/sbc_plc.c` の `indices0` をローカルで抽出したものです。SHA-256 は `f1a80a4794f24af5c85395cecfd0cc3471cadf70f3ca922b0cacbcc77a06dd55` です。
- `ic_sent` は `BTM_WriteScoData` への受付を集計します。採用版 HCI 実装の `BTM_NO_RESOURCES` は高水位でもキュー投入に成功した経路です。実際の投入失敗は別の戻り値です。`ic_completed` はハンドル別のコントローラー完了イベントを数えます。再生音は測定器で別に確認します。
- 採用したコントローラーの送信枠は合計4件です。再接続時に一方が3件を使い、もう一方が1件しか使えず送信待ちが満杯となる事象を実測しました。`btm_sco_process_num_bufs` で得た総数を `BTM_MAX_SCO_LINKS`（2）で割り、1台の完了待ちを2件までとします。アプリの入力列3件、SDK の送信待ち2件とは別の上限です。通常の音声切断 `btm_sco_removed` と、先に ACL が消失する `btm_sco_acl_removed` の両方で同じ処理により未完了分を返却し、切断済みの相手には送りません。
- `tests/vectors.c` が120標本中1標本だけ値2、残り0の独自入力を順次生成します。`tools/vectors.py` は SDK の `external/sbc/encoder` と `decoder` を Windows ホストでのみコンパイルします。異なる本体を32個選び、`OI_CODEC_SBC_DecoderReset/DecodeFrame` で無音との全1,089通りの隣接関係と65,536フレームの連続復号を確認します。期待値は120標本すべてゼロです。SDK の復号器での結果であり、各ヘッドセットの音響出力は未測定です。
- `PATH` は正常受信時の投入直前に、A には先頭16種、B には残る16種の本体を順に入れます。実マイク音は投入しません。両列は通常通話と同じ処理を通ります。出力先から反対側の受信数と残数で期待する番号を決め、送信直前に57バイトを全比較します。不一致ならそのデータを渡さず経路を閉じます。PC 試験は通常の `CALL` 経路にも異なる本体を直接入力し、接続順を逆にした場合と意図的な破損も検査します。

## 機器登録と保存（UC-5〜7）

1. `main/radio.c` は通常時も探索時も本体を発見不可・外部からの接続不可にします。`PAIR A` / `PAIR B` は交換対象の SLC だけを解放して Classic 探索を始めます。候補は先着24台まで、BD アドレスごとに名前、RSSI、EIR の Hands-Free UUID（`0x111e`）をまとめます。同名でも別アドレスは別候補とし、反対側の登録アドレスは除きます。サービス広告の有無は表示の目安です。
2. `PICK` で選んだアドレスに限り `ic_pair_allowed` が最大30秒、新しい鍵の取得を許します。SSP は入出力なしの設定で、PIN やパスキーの要求は拒否します。認証と SLC の通知は順不同で処理します。保存済みの鍵を再利用する場合も登録一覧、SLC、実音声の確認を行います。
3. `PAIRING` では片側の音声だけを開き、`ESP_HF_AUDIO_STATE_CONNECTED_MSBC`、有効な受信本体、送信完了を確認してから、新しい割り当てと初期音量 8 を確定します。単独確認ではマイクを相手へ送れません。CVSD は `NO MSBC` とし、取り消し・失敗時には既存の有効な割り当てを維持します。
4. `main/settings.c` は `nvs`（`0x3e0000`、64 KiB）の位置・サイズと書き込み属性を確認します。`intercom` 名前空間の `slots` に2台のアドレス、最大11文字の表示名、音量と処理中の印を1つの blob として保存し、`nvs_commit` します。鍵は Bluedroid が別途管理します。初期化・読み書きの失敗でパーティション全体を消去しません。
5. 新規鍵の取得前にその候補を `pending` に記録します。成功時は新しい割り当てと同時に `pending` を旧アドレスに変更し、音声を閉じてから旧鍵を削除します。取り消しや中断時は未割り当ての鍵だけを削除します。`RESET ALL` は初期選択 `NO` で、`YES` の確定と両制御切断の後に空の割り当てと `resetting` を保存し、Classic 鍵を1件ずつ削除します。次の無線初期化でも未完了の処理を再開できます。
6. `tools/flash.py` は版別の ELF 識別子と登録・音量 API のシンボルを確認します。更新対象は `factory` のアプリだけです。NVS の鍵、割り当て、音量には触れません。

## 音量と通知（UC-8）

- `esp_hf_ag_volume_control` の送信先は指定スロットの BD アドレス、対象は `ESP_HF_VOLUME_CONTROL_TARGET_SPK`、値は 0〜15 です。通常通話の音声を開く前にも保存値を送ります。`ESP_HF_VOLUME_CONTROL_EVT` はスピーカーの変更だけを同期し、同値なら保存も再送もしません。NVS の操作は主タスクで行います。
- `tests/vectors.c` が通話開始（660→880 Hz）、切断（440→330 Hz）、停止（520 Hz）、登録完了（780→980 Hz）、音量（600 + 25 × 値 Hz）を PC で生成し、SDK で符号化・復号検査して `generated/tones.h` に出力します。
- `audio_notify` は通知先とフレーム列を設定し、`playout` が次の完全な本体から差し替えます。30バイトの前後半を混ぜず、通知で置き換えた音声を後から再生しません。反対向きの中継は続きます。停止・切断・登録完了では先に `relay_mute` で中継と残留データを消し、通知終了または400 ms を上限に音声切断へ進みます。本体上で PCM 変換や音量演算は行いません。

## 表示と診断

- `main/panel.c` は S1 に従い MOSI 19、SCK 18、CS 5、DC 16、RST 23、BL 4、操作に GPIO0 と35を割り当てます。`components/esp_lcd/src/esp_lcd_panel_st7789.c` のパネル API、`esp_driver_spi` と `esp_driver_gpio` を使います。自作の5×7文字を使い、135×240画素を10行に分けて変更行だけを再描画します。表示オフセット (52, 40)、縦方向、反転色、ボタンの極性、35 ms の安定待ちは現地確認前の設計値です。
- 表示は10行×11文字で、スロット行は `A ` / `B ` の後に名前の先頭9文字を表示します。単独表示は11文字までです。英小文字は大文字にし、未対応文字は `?` で表示します。`VOLUME` のバーは9区画で、3秒で `TALKING` の `VOL A` に戻ります。`MENU` と `TALKING` では15秒後に GPIO4 を消灯し、最初の操作を再点灯に使います。
- `tools/observe.py` は許可した短い診断行だけを通します。音声本体、名前、アドレス、鍵を記録しません。ファームウェアではスタックログを停止し、異常時の出力を抑止します。通常通話を USB から開始するコマンドはありません。起動ごとの乱数と一時的なハンドルは計測の継続性を識別するためだけに使います。
