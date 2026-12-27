# 手動テストチェックリスト（yakumo-gui）

大きな変更の後やリリース前に通しで確認する項目。実施結果は test-log.md に日付付きで残す。
ID は test-log.md から参照するためのもの。項目を増やすときは各表の末尾に追加し、既存の ID は変えない。

## 前提
- テスト VM は OS 入りディスクのコピー（例: test-vm03.qcow2）を使う。空の qcow2 では起動・停止系のテストができない。
- 1 つの qcow2 を複数の VM で共有しない（スナップショットが混線する）。例外として、test-vm01 と test-vm02 は共有検知（CR-07、LC-07、SN-12）のテスト用に、意図的に myvm.qcow2 を共有させている。
- GUI は `qemu:///system` に接続できるユーザー（libvirt グループ）で起動する。

## VM 作成（CreateVM）
| ID | 手順 | 期待結果 |
|---|---|---|
| CR-01 | 正常な名前・2048 MB・2 vCPU・qcow2 を指定して作成 | 一覧に shutoff で現れる |
| CR-02 | `virsh dumpxml <name>` を確認 | `<features><acpi/><apic/>`、virtio ディスク/NIC、VNC（127.0.0.1）がある |
| CR-03 | 既存と同じ名前で作成 | "Domain already exists" で拒否 |
| CR-04 | 名前にスペースや `/` などを含める | 名前不正で拒否 |
| CR-05 | メモリ 255 MB または 32769 MB、vCPU 0 または 17 | 範囲外で拒否 |
| CR-06 | 拡張子だけ .qcow2 の raw ファイルを指定 | 拒否（マジックナンバー判定） |
| CR-07 | 他の VM が使っている qcow2 を指定して作成 | 使用中の VM 名とディスクのパスが入った文言で拒否され、作成されない |
| CR-08 | 他の VM が使っている qcow2 へのシンボリックリンクを指定して作成 | CR-07 と同じく拒否される |

## ライフサイクル
| ID | 手順 | 期待結果 |
|---|---|---|
| LC-01 | shutoff の VM で Start | running になり、VNC で起動画面が見える |
| LC-02 | ログイン画面まで起動してから Shutdown | ゲストが自分で停止し、数十秒〜1 分で shutoff になる |
| LC-03 | running の VM で Reboot | ゲストが再起動する（状態は running のまま） |
| LC-04 | running の VM で ForceStop | 即座に shutoff になる |
| LC-05 | VM の状態ごとのボタン | 状態に合わないボタンが無効化される（例: shutoff 中は ForceStop が押せない） |
| LC-06 | 失敗時の文言（例: virsh で先に止めた VM に Shutdown） | ダイアログに libvirt の理由文が出る |
| LC-07 | 同じ qcow2 を使う別の VM が running のときに Start | 稼働中の VM 名が入った文言で拒否され、shutoff のまま |
| LC-08 | LC-07 の相手の VM を停止してから Start | 起動する |

## 削除
| ID | 手順 | 期待結果 |
|---|---|---|
| DEL-01 | running の VM で Delete | 確認ダイアログを出さず、稼働中である旨を表示 |
| DEL-02 | スナップショットが残る VM で Delete | 確認ダイアログを出さず、件数付きの理由を表示 |
| DEL-03 | 削除可能な VM で Delete | 確認ダイアログ → 一覧から消える。ディスクファイルは残る |

## スナップショット
| ID | 手順 | 期待結果 |
|---|---|---|
| SN-01 | shutoff の VM で名前を付けて Create | 一覧に現れ、Current（★）が付く |
| SN-02 | 名前を空または空白だけにして OK | 警告ダイアログ。キャンセルは無言で閉じる |
| SN-03 | RAM 込みで作成される。GUI は固まらず、処理中はボタンが無効になる |
| SN-04 | Revert | 選んだスナップショットの状態に戻る |
| SN-05 | 子を持つスナップショットを Delete | 子が reparent され削除成功 |
| SN-06 | running の VM で Create 中にダイアログの 4 ボタンを見る | すべて無効。完了後に有効へ戻る |
| SN-07 | Create 中（30 秒超）にダイアログをドラッグし、コンソールの timer fired / updateTable を見る | 描画が止まらず、定期更新も遅延なく出る |
| SN-08 | Create 中に ☓ / Esc / Close | 閉じない（② 実装後） |
| SN-09 | ダイアログ内で Revert してから Close | MainWindow の状態列・詳細・ボタンが即座に更新される |
| SN-10 | ダイアログを開いた直後、何も選択せずに Revert / Delete | 「Please select a snapshot.」が出る |
| SN-11 | 既存のスナップショットと同じ名前を指定して Create する | 「Failed to create snapshot '名前': 」に続けて libvirt の理由文（already exists）が表示され、作成されない |
| SN-12 | 同じ qcow2 を使う別の VM を起動しておき、停止中の VM で Create する | libvirt の理由文（Failed to get "write" lock）が表示され、作成されない |
| SN-13 | SN-12 と同じ状態で、running 状態のスナップショットへ Revert する | 「Failed to revert snapshot '名前': 」に続けて libvirt の理由文が表示され、Revert されない |

## VNC コンソール
| ID | 手順 | 期待結果 |
|---|---|---|
| VNC-01 | running の VM で Console | 画面が描画される |
| VNC-02 | キーボード入力（Shift 付きの記号を含む） | ゲストに正しく届く |

## ウォッチドッグ
| ID | 手順 | 期待結果 |
|---|---|---|
| WD-01 | `sudo pkill -9 -f 'guest=<VM名>'` でクラッシュさせる | 15〜25 秒以内に自動再起動。ステータスバーに通知、一覧が即時更新 |
| WD-02 | 4 回連続で落とす | 3 回まで再起動し、4 回目で諦め通知が 1 回だけ出る |
| WD-03 | 諦めた後に手動 Start → 再度落とす | 再び自動再起動する（再アーム） |
| WD-04 | GUI から Shutdown / ForceStop | ウォッチドッグは介入しない（勝手に再起動されない） |

## 状態更新
| ID | 手順 | 期待結果 |
|---|---|---|
| ST-01 | 何もせず待つ | 70〜90 秒ごとに一覧が更新される（コンソールに "timer fired"） |
| ST-02 | 一覧の行をクリック | 詳細パネルとボタンが最新状態になる（状態列は次の定期更新で反映） |
