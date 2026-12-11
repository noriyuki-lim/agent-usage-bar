# Agent Usage Bar

Windows 11のタスクバーに Claude Code、Codex、Antigravity の利用枠を表示する独立したユーティリティ。タスクバーのバーをクリックすると、詳細が開く。5時間枠と週次枠がそろう場合は、上が5時間枠、下が週次枠。週次枠の使用率が週の経過率を5ポイント以上上回ると、数字を赤く表示する。

## ダウンロード

[GitHub Releases](https://github.com/noriyuki-lim/agent-usage-bar-release/releases/latest) から Windows x64用 ZIP を取得する。展開後、任意の場所に置いた `agent-usage-bar.exe` を起動する。アンインストーラーは不要。右クリックメニューの「終了」で閉じる。自動起動を有効にした場合は、実行ファイルを移動や削除する前にメニューで解除する。

対象は Windows 11 x64。Windows 11 25H2で動作確認済み。配布バイナリにはコード署名が付いていない。

## 利用量の取得

| ツール | 事前設定と取得方法 |
| --- | --- |
| Codex | Windows版CLIを導入し、ChatGPTでログインする。ローカルの [Codex App Server](https://developers.openai.com/codex/app-server/) から利用枠を読む。 |
| Antigravity | [Antigravity CLI](https://antigravity.google/docs/cli/getting-started/) を導入してログインする。CLIの `/usage` を使う。 |
| Claude Code | [statusLine](https://code.claude.com/docs/en/statusline#rate-limit-usage) を設定する。対応プランで応答後に届く5時間枠と週次枠、または対応ゲートウェイの支出上限を読む。通常のEnterprise月間クレジット枠は含まれない。 |

Claude Code の設定例。パスは展開した実行ファイルの場所に置き換える。

```json
{
  "statusLine": {
    "type": "command",
    "command": "\"C:/path/to/agent-usage-bar.exe\" --claude-statusline"
  }
}
```

既存のステータスラインがある場合は、そのスクリプトから標準入力の JSON を `--claude-statusline` にも渡せる。既存の表示を使いたい場合は、既存スクリプトの標準出力をそのまま使う。最初の Claude Code 応答後に値を取得できる。手動でアプリを更新すると反映を早められる。

## 保存先と通信

アプリは認証情報を読み取ったり保存したりしない。Codex と Antigravity の通信とログインは、それぞれ導入済みのCLIが扱う。Claude Code の連携では、受け取った利用率、リセット時刻、取得時刻だけを `CLAUDE_CONFIG_DIR` またはユーザーの `.claude` ディレクトリ内の `agent-usage-bar-statusline.json` に保存する。端末の設定と前回値は `%APPDATA%/agent-usage-bar-release/` に保存する。

製品名は対応ツールを示すために使っている。

## ソースからビルド

Visual Studio 2022 Build Tools の MSVC x64 と Windows SDK を導入し、PowerShellで実行する。

```powershell
.\scripts\build.ps1
.\dist\agent-usage-bar.exe
```

配布用 ZIP と SHA-256 チェックサムを作るには、PowerShell で `.\scripts\package.ps1 -Version 0.1.0` を実行する。

## ライセンス

[MIT License](LICENSE)
