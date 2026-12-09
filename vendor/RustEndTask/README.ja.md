<p align="center">
  <img src="assets/logo.png" width="96" height="96" alt="RustEndTask アイコン" />
</p>

# RustEndTask (`ret`)

[English](README.md) | **日本語**

Windows 10 / 11 のタスクバー上のアプリアイコン、「**隠れたインジケーター**」内の常駐アイコン、または開いているウィンドウ右上の閉じる（`×`）ボタンを右クリックして「**タスクを終了**」をクリックするだけで、タスクマネージャーを開かずにプロセスツリーを即座に強制終了できる軽量な Rust 製常駐ツールです。

- **PowerShell コマンド一発で導入完了:** GitHub Releases から取得し、`SHA256SUMS.txt` で SHA-256 を自動検証して即稼働します。
- **Windows 10 / 11 両対応・DLL インジェクション不要:** `explorer.exe` を書き換えたり再起動したりせず安全に動作します。
- **標準右クリックメニューをそのまま保持:** Windows 標準の Jump List・隠れたインジケーター内メニュー・ウィンドウ右上の `×` ボタン（応答なし / DWM `Ghost` ウィンドウにも対応）の近くに、OS のダーク / ライトテーマに追従する Fluent 風「タスクを終了」バーを即座に表示します。
- **フリーズ監視（Freeze Guard）:** 応答が止まったアプリをバックグラウンドで自動検出し、作業のフォーカスを奪わずに画面右下へ確認カード（**強制終了 / 待機 / 無視**）を表示します。全自動の **自動終了カウントダウン＋キャンセル** や、アプリ復旧時のカード自動消去にも対応しています。
- **Windows の表示言語へ自動追従（全 30 ロケール対応）:** `ja-JP` なら「タスクを終了」、`en-US` なら「End task」、簡体字中国語「结束任务」、繁体字中国語「結束工作」、韓国語「작업 끝내기」など全 30 ロケールへ自動対応します。
- **タスクトレイメニュー操作:** トレイアイコンからフリーズ監視モード（確認ウィンドウ / 自動終了 / オフ）・一時停止 / 再開・Windows 起動時の自動実行を切り替えたり、常駐を終了したりできます。
- **安全なプロセスツリー強制終了:** 子プロセスから順に `TerminateProcess` で終了し、`explorer.exe` / `dwm.exe` 等のシステム重要プロセスは確実に保護します。プロセスの終了が `ERROR_ACCESS_DENIED` で拒否された場合（管理者権限アプリなど）にのみ UAC (`runas`) を起動します。

## Windows 11 標準「タスクの終了」との比較

| 機能 | Windows 11 標準 | RustEndTask (`v0.2.1`) |
|---|---|---|
| タスクバー右クリックでタスク終了 | 対応 | 対応（30言語・プロセスツリーごと終了） |
| 「隠れたインジケーター」内の常駐アプリ終了 | 非対応 | 対応 |
| 開いているウィンドウ右上の閉じる（`×`）右クリック終了 | 非対応 | 対応（フリーズ / DWM `Ghost` 状態でも可） |
| フリーズアプリの自動検出・確認カード・自動終了 | 非対応 | 対応（確認カード / 自動カウントダウン＋キャンセル / 復帰時自動消去） |
| Windows 10 対応 | 非対応 | 対応 |

## デモ

<p align="center">
  <img src="docs/demo.gif" width="720" alt="Windows 11 のタスクバーで Microsoft Edge を右クリックし、タスクを終了で即座に終了する様子" />
</p>

<p align="center">
  <em>Windows 11 実機キャプチャ: タスクバーで Microsoft Edge を右クリックして「<strong>タスクを終了</strong>」をクリックし、プロセスツリー全体を即座に終了する様子です。</em>
</p>

---

## クイックインストール（PowerShell 一発コマンド）

PowerShell で次を実行します。

```powershell
irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/install.ps1 | iex
```

これだけで GitHub Releases から最新 ZIP をダウンロードし、SHA-256 を検証したうえで `%LOCALAPPDATA%\RustEndTask\bin` へ配置し、`bin` フォルダをユーザー `PATH` へ追加、Windows 起動時自動実行の登録、常駐デーモン `ret-host.exe` の起動まで一括完了します。

### オプション付きでインストールする場合

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/install.ps1))) -NoStartup
```

- `-NoStartup`: Windows 起動時の自動実行登録をスキップ
- `-NoPath`: ユーザー `PATH` への追加をスキップ
- `-NoStart`: ファイル配置のみ行い常駐プロセスを起動しない
- `-Version v0.2.1`: 指定バージョンのリリースを導入
- `-InstallDir <Path>`: インストール先ディレクトリを変更（既定: `%LOCALAPPDATA%\RustEndTask`）
- `-Uninstall`: `-InstallDir`（または既定先）からアンインストール

### アンインストール

```powershell
ret uninstall
```

カスタム先へ配置した `ret.exe` から実行した場合も配置先を自動検出して削除します。PowerShell からワンライナーで削除する場合:

```powershell
irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/uninstall.ps1 | iex
```

`-InstallDir` を指定して導入した場合:

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/uninstall.ps1))) -InstallDir <Path>
```

---

## ソースからビルドする場合

Windows 上に Rust（MSVC ツールチェーン）が必要です。

```powershell
git clone https://github.com/yebisu0529-ship-it/RustEndTask.git
cd RustEndTask
cargo build --release --workspace
.\target\release\ret.exe install
```

---

## CLI コマンド一覧

```text
ret install [--no-startup] [--no-path] [--no-start]
ret uninstall
ret start | stop | status [--json]
ret run
ret kill --pid <PID> [--pid <PID>...] [--tree] [--no-uac] [--silent] [--json]
ret i18n [--lang <TAG>] [--json]
ret doctor [--json]
ret logs [--lines N]
ret probe-taskbar [--json]
ret freeze-guard [--mode prompt|auto-kill|off] [--threshold N] [--countdown N] [--snooze N] [--ignore-exe NAME] [--unignore-exe NAME] [--json]
```

## 仕組み

1. `WH_MOUSE_LL` フックが `WM_MOUSEMOVE` をメモリ確保なしで素通ししつつ、`WM_RBUTTONDOWN` / `WM_RBUTTONUP` 座標だけをバックグラウンドのホストウィンドウへ通知します。
2. タスクバー（`Shell_TrayWnd` / `Shell_SecondaryTrayWnd`）上の右クリックを検知すると、専用スレッドの UI Automation ワーカーが押下時点でボタン情報を取得し（Windows 11 XAML アイランドのコンテナ判定時は子孫要素ヒットテストへ自動フォールバック）、実行中ウィンドウ群を 5 段階で照合して UWP アプリ（`ApplicationFrameHost.exe` や shell cloaked な実行中 UWP）の実プロセス PID も特定します。「隠れたインジケーター」（`TopLevelWindowForOverflowXamlIsland` / `NotifyIconOverflowWindow`）内での右クリック時は、開いたトレイコンテキストメニューの所有 PID（メニューが出ない場合は安全なツールチップ照合フォールバック）から対象プロセスを特定します。さらに通常アプリの右上閉じる（`×`）ボタン上（`DWMWA_EXTENDED_FRAME_BOUNDS` + `WM_NCHITTEST`、応答なしアプリは `IsHungAppWindow` / `SMTO_ABORTIFHUNG`）の右クリックでは、最大化・最小化・クライアント領域を除外したうえで対象ウィンドウのプロセスを直接選択します。
3. 未起動のピン留めアイコン、スタート / 検索 / ウィジェット / メイントレイ領域、`explorer.exe` や `ret-host.exe` などのシステム保護プロセスにはバーを表示しません。
4. Windows 標準の右クリックメニューやトレイメニューの位置（Windows 11 の `ShellExperienceHost` Jump List も座標ベースのウィンドウ探索で検出）とモニター DPI・個人用設定（ダーク / ライトモード）を自動取得し、フォーカスを奪わない（`WS_EX_NOACTIVATE`）ボタンバーを直上または横にドッキング表示します。
5. ボタンをクリックするとメニューを閉じたうえで、PID 再利用防止の生成時刻チェック付きで子プロセスから順にプロセスツリーを強制終了します。

## バイナリサイズ

`v0.2.1` リリースバイナリの目安サイズ（`lto = "fat"`, `codegen-units = 1`, `opt-level = 3`, `strip = true`）:

- `ret-host.exe` (常駐トレイ / フック / フリーズ監視本体): `約 550 KiB`
- `ret.exe` (CLI / インストーラー): `約 1.25 MiB`

## ライセンス

[MIT](LICENSE)
