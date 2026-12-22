<!--
Copyright (c) Meta Platforms, Inc. and affiliates.

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

    http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# Muse Gadgets

[English](README.md) · 日本語 · [Web Serial UI を開く](https://tomorrow56.github.io/muse-gadget-sdk/)

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset=".github/images/muse-gadgets-dark.png">
    <img src=".github/images/muse-gadgets-light.png" width="900" alt="Muse ガジェットの例。Waveshare の円形 AMOLED、M5Stack StickS3、Muse Home Link、Raspberry Pi、Seeed reTerminal の電子ペーパー端末">
  </picture>
</p>

Muse Gadgets は、市販の ESP32 ボードや Raspberry Pi を使って、Muse とやり取りできる機器を自作するためのオープンソースプロジェクトです。
画面に返答を表示したり、ボタンを押して話しかけたり、センサーやモーターを接続したりできます。

このフォークでは、円形液晶を搭載した **SpotPear ESP32-AI-1.28** で、日本語の返答表示、Google Cloud Text-to-Speech（WaveNet）による読み上げ、サイドチャットの切り替えに対応しています。

## USB で設定を変更する

対応ファームウェアを書き込んだ ESP32 があれば、ブラウザから設定と動作状態を確認できます。ローカルサーバーの起動は不要です。

1. データ通信対応の USB ケーブルで ESP32 をパソコンに接続します。シリアルモニターを使っている場合は閉じてください。
2. パソコンの Chrome または Edge で [Web Serial UI](https://tomorrow56.github.io/muse-gadget-sdk/) を開きます。
3. **Language** で **日本語** を選び、**USBで接続** をクリックします。
4. ESP32 のシリアルポートを選ぶと、実機の設定とステータスが読み込まれます。
5. 音量、明るさ、画面が消えるまでの時間、マイクゲインなどを調整し、**変更を保存** をクリックします。

### SpotPear で会話先を切り替える

対応ファームウェアに接続すると、**会話先** が表示されます。**メッセージの送信先** で **メインチャット** または **サイドチャット** を選びます。

- 新しいサイドチャットを始めるには、**新しいIDを生成** をクリックします。最初のメッセージを送ると会話が作成されます。
- 以前の会話を続けるには、その会話のセッション ID を入力します。後で戻れるように、切り替える前に現在の ID を控えておいてください。

**変更を保存** をクリックし、本体を再起動すると会話先が切り替わります。
BOOT ボタンを短く 1 回押して話し、もう 1 回押すと録音した音声が送信されます。
WaveNet が有効な場合は、読み上げに使う声も Web Serial UI から選択できます。

詳しくは [Web Serial UI の設定ガイド](esp32/tools/muse/SERIAL_SETUP.md) をご覧ください。

## 初めてガジェットを作る方へ

### SDK を選ぶ

| プロジェクト | できること |
|---|---|
| [ESP32 Device SDK](esp32) | ESP32 に画面、マイク、スピーカーやセンサーを接続して Muse とやり取りできます。 |
| [Linux Device SDK](linux) | Raspberry Pi や Linux マシンをガジェットとして使えます。独自のコマンドを追加して、システム管理や Home Assistant の操作を Muse に任せられます。 |
| [Zephyr Device SDK](zephyr) | Seeed XIAO nRF54L15 Sense 向けの Bluetooth ガジェットです。オフラインでもボタンを押しながら話せます。他の Zephyr ボードで使うには移植が必要です。 |
| [Beken Device SDK](beken) | BK7258 AI Toy 開発ボードの 2 つの円形画面をアバターの目に使います。Bluetooth での音声入力、写真撮影、Wi-Fi 経由の専用セッションに対応します。 |
| Muse Gadgets Test（[Android](android/musegadgetstest)・[iPhone](ios/musegadgetstest)） | スマートフォンのカメラ映像や動画を Wi-Fi で ESP32 に送信します。ボード側で H.264 または VP8 をデコードし、466 ピクセルの円形画面搭載機では毎秒 30 フレームで表示します。[映像通信の仕様](protocols/VIDEO.md)も参照してください。 |

### ファームウェアの書き込みとペアリング

ファームウェアの書き換えや配線の変更で、機器が起動しなくなったり、保証の対象外になったりする場合があります。使用するボードと電源の仕様を確認し、自己責任で作業してください。

1. 書き込みやペアリングの前に、[Gadget SDK 利用規約](https://gadgets.muse.ai/sdk-terms) を確認し、[SDK トークン](https://gadgets.muse.ai/settings/sdk-tokens) を取得します。どのガジェットもペアリングにトークンが必要です。
2. 使用する SDK の README に従ってセットアップします。公式のビルド済みファームウェアが提供されている ESP32 ボードなら、パソコンの Chrome または Edge で [Muse Gadget Web Flasher](https://meta.github.io/muse-gadget-sdk/) を使うと、ESP-IDF をインストールせずに書き込めます。公式配布版とこのフォークの SpotPear 版では、利用できる機能が異なります。
3. ESP32、Beken、Linux の場合は、iOS または Android の Muse アプリで **Settings → Devices** を開きます。**Developer mode** の **Allow community devices** を有効にして、名前が「MuseGadget」で始まる機器を選びます。

## 開発者向け資料

各 SDK のディレクトリには、導入手順をまとめた `README.md` と、[Muse Code](https://developer.meta.com/ai/lp/muse-code/) などのコーディングエージェント向けの `AGENTS.md` があります。

- [通信仕様](protocols)には、Zephyr、Beken、musegadgets BLE オーディオを有効にした ESP32 が Muse アプリと通信するための Bluetooth Low Energy（BLE）プロトコルが記載されています。
- [共通ライブラリ](xplat)には、音声などのコーデック、デバイスセッション管理、Muse の `ble.*` コマンド、Link の初期設定、乱数生成など、複数の SDK で使う C コードがあります。
- [デバイス情報](protocols/DEVICE.md)ではガジェットが自分の機能を Muse に伝える方法を、[エラー報告](protocols/ERROR_REPORT.md)ではクラッシュ後に送信する情報を説明しています。

### バッテリー駆動時の消費電力測定

[移植手順](esp32/docs/power/README.md)に従って、ボードごとに必要な処理と測定対象の状態を定義します。
オプションの診断機能では、[power_sweep.py](esp32/tools/power/power_sweep.py) を使って USB を外した状態で測定できます。
独立した診断モードではペアリングも SDK トークンも不要です。測定前に [PPK2 の使用ルール](esp32/docs/power/ppk2.md)を確認し、測定治具の安全確認とハードウェアの使用許可を得てください。

## コミュニティ

[Discord](https://discord.gg/3bhjCkZdd6) では、Muse ガジェットの製作やカスタマイズに取り組む人たちと、作品や開発のヒントを共有できます。

## ライセンス

Muse Gadgets には [Apache License 2.0](LICENSE) が適用されます。第三者のコード、フォント、画像、モデルなどには、それぞれのライセンスが適用されます。
対象ファイル、出典、ライセンス、帰属表示は[英語版のライセンス一覧](README.md#license)をご確認ください。[Jollybot アバター](esp32/avatar)は Apache License の対象外です。

ビルド時に取得する ESP-IDF コンポーネント、[シミュレーターの LVGL と SDL](esp32/simulator/THIRD_PARTY.md)、[Beken の SDK、AI ソリューション、ツールチェーン](beken/tools/fetch_sdk.sh)にも、それぞれのライセンスが適用されます。

Muse Gadgets Test のサンプル映像はリポジトリに含まれません。再生時に Blender Foundation のオープンムービー（CC BY 3.0）の一部を取得し、クレジットを表示します。
スマートフォン側で利用できる x264（GPL-2.0）のコードもリポジトリには含まれません。x264 を組み込んでビルドしたアプリには GPL が適用されます。詳しくは [Android 版](android/musegadgetstest/README.md) と [iPhone 版](ios/musegadgetstest/README.md) の説明をご確認ください。
