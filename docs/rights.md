# ソースの利用条件と出所

## このプロジェクトの範囲

Copyright 2026 @nuits_jp

2人用全二重インカムの独自コード、試験、ビルド定義、文書には [Apache License, Version 2.0](../LICENSE) を適用します。ライセンスの条件に従い、改変、再配布、商用利用ができます。このプロジェクトの公開者が無償で提供するのはソースとその利用に必要な資料だけです。ファームウェアを配布せず、製品の販売も行いません。

| このプロジェクトに含めるもの | 役割 |
|---|---|
| `main/` | 制御、音声中継、表示、アプリの設定とビルド定義 |
| `CMakeLists.txt`、`sdkconfig.defaults`、`sdkconfig.probe`、`sdkconfig.lab`、`partitions.csv` | ビルド構成と配置 |
| `tools/`、`tests/` | SDK のローカル変更、試験用の入力生成と検査、書き込み・測定用のプログラム |
| `README.md`、`docs/` の設計・操作・試験・権利の文書と [固定リビジョン一覧](submodules.lock)、`.gitignore` | 手順、由来と対象の限定 |
| [LICENSE](../LICENSE)、[NOTICE](../NOTICE) | 許諾条件の全文、公開名義、SDK 改修元とデータ抽出元の表示 |

再配布時はライセンスの全文を渡し、変更したファイルにはその旨を明示してください。派生物のソースでは関係する著作権・特許・商標・帰属表示を保持します。`NOTICE` のうち該当する表示もライセンス第4条に従って引き継いでください。許諾内容はライセンス本文に従います。

## 利用者が別途取得するもの

[ESP-IDF v5.5.6](https://github.com/espressif/esp-idf/tree/880a203ae603d08a94d06aa01e0d6761958e5e9e) と同版が指定するサブモジュール、開発ツールは同梱しません。各ファイルの許諾や表示を個別に確認してください。[Espressif のライセンス説明](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32/COPYRIGHT.html) と個別表示が異なる場合は、個別表示に従います。

以下はこのプロジェクトの Python スクリプトが直接使う主な外部モジュールとコマンドです。版は 2026-12-15 の検証環境で確認したものです。利用者が [環境構築手順](guide.md) に沿って別途用意します。ここでの Apache-2.0 の適用範囲に、これらの配布物は含まれません。

| 名称と版 | 利用箇所 | 提供元の表示 |
|---|---|---|
| pyserial 3.5 | `tools/observe.py` がシリアル通信に使用 | [BSD-3-Clause](https://github.com/pyserial/pyserial/blob/v3.5/LICENSE.txt) |
| pyelftools 0.33 | `tools/flash.py` が ELF を検査 | [Public domain](https://github.com/eliben/pyelftools/blob/v0.33/LICENSE)。同パッケージ内の Construct は [MIT](https://github.com/eliben/pyelftools/blob/v0.33/elftools/construct/LICENSE) |
| gen_esp32part.py | `tools/flash.py` がパーティション表を検査 | [ESP-IDF v5.5.6、Apache-2.0](https://github.com/espressif/esp-idf/blob/880a203ae603d08a94d06aa01e0d6761958e5e9e/components/partition_table/gen_esp32part.py) |
| esptool 4.14.0 | `tools/flash.py` が `python -m esptool` を別プロセスとして実行。引数、終了コード、出力、ファイルで情報を受け渡す | [GPL-2.0-or-later](https://pypi.org/project/esptool/4.14.0/) |
| Git for Windows 2.56.1.windows.2 | `tools/prepare.py` が SDK の版と変更前の内容を取得 | [Git 本体は原則 GPL-2.0-only](https://github.com/git-for-windows/git/blob/v2.56.1.windows.2/COPYING) |
| Clang 23.1.7 | `tools/vectors.py`、`tests/host.py` が PC 用試験プログラムをコンパイル | [Apache-2.0 WITH LLVM-exception](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.7/clang/LICENSE.TXT) |
| Ninja 1.12.1 | `tools/inventory.py` がビルド時に参照したファイルを列挙 | [Apache-2.0](https://github.com/ninja-build/ninja/blob/v1.12.1/COPYING) |

## SDK の変更と生成物

- [改修スクリプト](../tools/prepare.py) には固定版のファイル名、行番号、設定名、識別子、処理の追加・変更指示があります。再利用する既存行は利用者の SDK から取り出します。変更後の短い記述、API 呼び出し、条件式や定数名の一部はスクリプトにも直接含まれます。改修元13ファイルには Apache-2.0 の表示があります。変更前の表示を保持し、変更した各ファイルの先頭に改修の旨を付けます。対象と目的は [設計書](design.md) に記載しています。
- 無音時のデータは `external/sbc/plc/sbc_plc.c` の `indices0` から生成します。`generated/silence.h` に由来と権利表示を付けます。データそのものをこのプロジェクト独自の著作物として扱いません。
- `tools/prepare.py` が `tools/vectors.py` を呼び、利用者の PC で独自の入力を SDK の符号器・復号器に通します。全版の通知音を `generated/tones.h`、計測版の経路検査用データを `generated/vectors.h` に生成します。試験用に SDK から取り出した処理、生成済みヘッダー、音声、計測記録は公開ファイルに含めません。
- 利用者の環境でビルドした結果には、SDK、メーカー提供のライブラリー、ランタイムや抽出データが入ります。このプロジェクトのライセンスだけで、それらの再配布条件を満たすとは限りません。

## 名称と使用上の注意

機器名と会社名は対象機器と資料の出所を示すために記載しています。本プロジェクトは各メーカーの公式製品ではなく、提携や認定を示すものでもありません。Apache-2.0 の特許許諾には第3条の範囲があり、商標の扱いは第6条に従います。

実機での通話試験は、製品の資格認証や個別の無線設備の適合性を証明するものではありません。電波を出す前に [手順書](guide.md) の機器条件と国内の使用条件を確認してください。
