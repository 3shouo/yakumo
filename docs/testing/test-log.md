# 手動テスト記録（yakumo-gui）

yakumo-gui には自動テストがなく、動作確認は実機（libvirt + KVM）への手動テストで行っている。
このファイルはその実施記録。新しいものを上に追記する。

## 書き方

1 回のテストセッションごとに 1 項目。テンプレート:

```
## YYYY-MM-DD タイトル
- ブランチ / コミット: feature/xxx（abc1234）
- 対象: 何を確認したか（checklist.md の ID があれば併記）
- 環境: 通常と違う点だけ書く（省略可）
- 手順と結果:
  1. 操作 → 実際に観察した結果
- 気づき: 想定外の挙動、見つかったバグ、作業候補
- 判定: 合格 / 不合格 / 一部保留
```

- 「結果」は期待ではなく実際に見えたことを書く（例: 「数十秒後に shutoff になった」）。
- バグを見つけたら、修正コミットが入った時点でその項目に追記する。
- 2026-10-28 より前の項目は作業メモと git 履歴から復元したもので、細部が抜けている可能性がある。

## 共通環境

- ホスト: Ubuntu Desktop、libvirt 10.0.0、接続先 `qemu:///system`
- テスト用 VM: OS 入りの myvm.qcow2 をコピーした専用ディスク（例: test-vm03.qcow2）を使う。1 つの qcow2 を複数 VM で共有しない。
- GUI は Qt Creator から起動。ログは qDebug（コンソール）と `journalctl -u libvirtd` で確認。

---
## 2026-12-27 ディスク共有検知（作成時と起動時の照合）
- ブランチ / コミット: feature/disk-share-check（987c90e）
- 対象: CR-01, CR-07, CR-08, LC-01, LC-07, LC-08, WD-01
- 環境: 同じ myvm.qcow2 を使っている test-vm01 と test-vm02 を、共有検知のテスト用として使った。
- 変更の内容: VM の作成時に、定義済みのどれかの VM が同じディスクイメージを使っていれば作成を拒否する。VM の起動時に、稼働中の別の VM が同じディスクイメージを使っていれば起動を拒否する。どちらも、使用中の VM の名前を文言に入れる。
- 手順と結果:
  1. 名前 share-test、ディスク `/var/lib/libvirt/images/myvm.qcow2` で作成した。メッセージ A の警告が出て、VM は作成されなかった。
  2. test-vm01 を Start した。正常に起動し、コンソールからログインできた。
  3. 続けて test-vm02 を Start した。メッセージ B の警告が出て、test-vm02 は停止中のままだった。
  4. test-vm01 を ForceStop してから test-vm02 を Start した。起動した。
  5. test-vm02 を ForceStop してから、ディスクを共有していない test-vm03 を Start した。正常に起動し、コンソールからログインできた。
  6. myvm.qcow2 へのシンボリックリンク `/home/fujisawa/myvm-link.qcow2` を作り、名前 link-test でそのパスを指定して作成した。メッセージ A と同じ内容の警告が出て、VM は作成されなかった。文言のパスにはリンクのほうが表示された。
  7. `qemu-img create -f qcow2 ~/share-test.qcow2 1G` で空のイメージを作り、名前 share-test01 で作成した。作成に成功した。
  8. 同じイメージを指定して、名前 share-test02 で作成した。使用中の VM として share-test01 の名前が入った警告が出て、VM は作成されなかった。
  9. test-vm03 が稼働中に `sudo pkill -9 -f 'guest=test-vm03'` を実行した。およそ 5 秒以内に自動で再起動が始まり、一覧の状態は Running になった。ステータスバーの通知は確認していない。
- メッセージ A（手順 1）:

  ```
  Disk image '/var/lib/libvirt/images/myvm.qcow2' is already used by VM 'test-vm01', 'test-vm02'. Sharing one disk image between VMs can cause data loss. Copy the image file and use the copy for the new VM.
  ```

- メッセージ B（手順 3）:

  ```
  Cannot start VM 'test-vm02': its disk image '/var/lib/libvirt/images/myvm.qcow2' is in use by running VM 'test-vm01'. Stop that VM first, or give this VM its own copy of the image.
  ```

- 気づき:
  - 2026-12-13 の調査で見た QEMU のエラーと違い、どの VM がディスクを使っているかが文言で分かるようになった。
  - 起動時の照合は稼働中の VM だけを相手にしている。そのため、共有している 2 台を交互に起動することはできる（手順 4）。この使い方ではスナップショットが混線するおそれがあり、知らせるには「警告して続行」の仕組みが要る。今回は見送った。
  - 照合の対象は、VM の定義に直接書かれたファイルだけである。qcow2 の親ファイル（バッキングファイル）と、物理ディスクを直接使う VM は照合していない。
  - 照合そのものが失敗した場合（他の VM の定義を読めない場合）は、作成も起動も止めるようにしてある。この経路は、失敗を意図的に起こす方法がないため、実機では確認していない。
- 判定: 合格（照合失敗時の経路は未確認）

## 2026-12-13 同じ qcow2 を共有する VM の同時起動（ディスク共有検知の事前調査）
- ブランチ / コミット: main（125afe7）。yakumo-gui は使わず、virsh だけで確認した。
- 対象: ディスク共有検知機能を設計する前に、libvirt と QEMU が素の状態でどこまで防いでくれるかを確認した。checklist.md に対応する ID はまだない。
- 環境: 同じ myvm.qcow2 を使っている test-vm01 と test-vm02 を使った。共通環境の「1 つの qcow2 を複数 VM で共有しない」の例外にあたる。QEMU は 8.2.2。
- 手順と結果:
  1. `virsh -c qemu:///system start test-vm01` を実行した。test-vm01 は正常に起動した。
  2. 続けて `virsh -c qemu:///system start test-vm02` を実行した。起動は失敗し、下のエラーが表示された。
  3. `virsh -c qemu:///system list --all` で確認した。test-vm01 は running、test-vm02 は shut off のままだった。
  4. `virsh -c qemu:///system destroy test-vm01` で test-vm01 を停止し、実験前の状態に戻した。
- 手順 2 のエラー（タイムスタンプと QEMU の引数は省略）:

  ```
  error: Failed to start domain 'test-vm02'
  error: internal error: process exited while connecting to monitor: ... Failed to get "write" lock
  Is another process using the image [/var/lib/libvirt/images/myvm.qcow2]?
  ```

- 気づき:
  - 同じ qcow2 を 2 台が同時に書き込みで開くことは、QEMU のイメージロック（起動時にディスクファイルへかける排他ロック）が防いでいる。yakumo が何もしなくても、同時起動でディスクが壊れることはない。
  - ただし、エラーに出るのは起動に失敗した VM の名前とディスクのパスだけで、そのディスクをどの VM が使っているかは書かれていない。利用者は原因の VM を自分で探す必要がある。
  - ディスク共有検知機能では、使用中の VM の名前を添えて断るようにしたい。yakumo-gui の Start ボタンで同じ操作をしたときの表示は、今回は確認していない。
  - 判定: 検証完了

## 2026-12-08 スナップショット操作の失敗時に libvirt の理由文を表示する修正
- ブランチ / コミット: fix/snapshot-error-messages（8738ee6）
- 対象: SN-01, SN-04, SN-05, SN-11, SN-12, SN-13
- 環境: 失敗をわざと起こすため、同じ myvm.qcow2 を使っている test-vm01 と test-vm02 を使った。共通環境の「1 つの qcow2 を複数 VM で共有しない」の例外にあたる。
- 手順と結果:
  1. 停止中の VM でスナップショットを Create した。警告は出ず、一覧に追加された。
  2. 停止中の VM でスナップショットを Revert した。警告は出ず、★ が Revert 先に移った。
  3. 停止中の VM でスナップショットを Delete した。警告は出ず、一覧から消えた。
  4. test-vm02 を Start してから、停止中の test-vm01 で「b2-test」という名前で Create した。理由文の付いた警告（メッセージ A）が出て、スナップショットは作成されなかった。
  5. 手順 4 と同じ状態で、test-vm01 の snaptest02（running 状態のスナップショット）を Revert した。理由文の付いた警告（メッセージ B）が出て、Revert されなかった。
  6. 手順 4 と同じ状態で、test-vm01 の snaptest02 を Delete した。警告は出ず、一覧から消えた。
  7. test-vm02 を ForceStop で停止してから、test-vm01 で既存の名前「snaptest01」を指定して Create した。理由文の付いた警告（メッセージ C）が出て、スナップショットは作成されなかった。
- 表示されたメッセージ:
  - メッセージ A（手順 4）。別のプロセスが qcow2 を使用中で、書き込みロックを取れなかったという内容。
    ```
    Failed to create snapshot 'b2-test': internal error: Child process (/usr/bin/qemu-img snapshot -c b2-test /var/lib/libvirt/images/myvm.qcow2) unexpected exit status 1: qemu-img: Could not open '/var/lib/libvirt/images/myvm.qcow2': Failed to get "write" lock
    Is another process using the image [/var/lib/libvirt/images/myvm.qcow2]?
    ```
  - メッセージ B（手順 5）。Revert のために起動しようとした QEMU が、同じく書き込みロックを取れずに終了したという内容。途中の QEMU の起動オプションは省略した。
    ```
    Failed to revert snapshot 'snaptest02': internal error: process exited while connecting to monitor: （中略）: Failed to get "write" lock
    Is another process using the image [/var/lib/libvirt/images/myvm.qcow2]?
    ```
  - メッセージ C（手順 7）。同じ名前のスナップショットが既にあるという内容。「moment」は libvirt 内部でのスナップショット類の呼び名。
    ```
    Failed to create snapshot 'snaptest01': operation failed: domain moment snaptest01 already exists
    ```
- 気づき:
  - 修正前は「Failed to create snapshot」としか表示されなかった。修正後は、コロンの後ろに libvirt の理由文が付き、失敗の原因が読み取れるようになった。
  - 手順 4 と 5 で働いたのは、QEMU のイメージロックである。稼働中の QEMU が qcow2 を開いている間、別のプロセスからの書き込みは拒否される。同時に書き込んでイメージが壊れるのを防ぐための仕組み。
  - 手順 6 の Delete は成功と表示されたが、実際には qcow2 の中にスナップショットの本体が残っていた。`virsh snapshot-list test-vm01` には snaptest02 が無いのに、`qemu-img snapshot -l myvm.qcow2` には snaptest02（ID 6、532 MiB）が残っている。libvirt が管理情報だけを消して成功を返したとみられる（libvirt 10.0.0、qemu-img 8.2.2）。
  - この残骸は yakumo の一覧に表示されず、yakumo からは消せない。libvirt が成功を返すため、yakumo 側の戻り値の確認では検知できない。ディスクの共有そのものを防ぐ「ディスク共有検知」が必要である根拠になる。残った snaptest02 は、2026-12-13 に両方の VM を停止した状態で `qemu-img snapshot -d` を使って削除した。
  - Delete と一覧取得が失敗する状況は実機で作れなかった。この 2 つの失敗時の文言は、コードの目視確認だけで済ませた。
- 判定: 一部保留。Create と Revert の失敗時の表示、および 3 操作の成功時の動作は合格。Delete と一覧取得の失敗時の表示は未確認。

## 2026-11-16 Snapshot ダイアログを閉じた後の一覧更新
- ブランチ / コミット: fix/refresh-after-snapshot-dialog（0a2cdfd）
- 対象: SN-09
- 手順と結果:
  1. running 状態の VM で Snapshot ダイアログを開き、State が shutoff 状態のスナップショットへ Revert して Close ボタンを教えてSnapshotダイアログを閉じる→ VM一覧内のRevertしたVMの状態列が shutoff、詳細の Active が No になり、Start が押せて ForceStop が押せない状態にすぐ切り替わった。
  2. shutoff 状態の VM に対して、State が running 状態のスナップショットへ Revert して Close ボタンを押しSnapshot ダイアログを閉じる→ running 用の表示にすぐ切り替わった。
  3. 何もせずに開いて閉じる → 表示は変わらず、選択行もそのままだった。
- 気づき:
  - 2026-11-04 に見つかった不具合（ダイアログを閉じた後も一覧・ボタンが閉じる前の状態のまま）はこの修正で解消。
- 判定: 合格

## 2026-11-15 スナップショット操作の対象を選択行で判定する修正
- ブランチ / コミット: fix/snapshot-selection（4ab3420）
- 対象: SN-10
- 手順と結果:
  1. スナップショットのダイアログを開いた直後、何もクリックせずに Revert と Delete → どちらも「Please select a snapshot.」が出た。
  2. 行をクリックして Revert / Delete → その行の名前が入った確認ダイアログが出た。No で閉じた。
  3. 行を選んで Delete を実行 → 完了後にハイライトが消えた。そのまま Delete を押すと「Please select a snapshot.」が出た。
  4. 行を選んでから一覧の空白部分をクリック → ハイライト（青色）は残った。
- 気づき:
  - 手順 4 は Qt の単一選択モードの標準挙動。ハイライトされた行が操作対象なので見た目と動作は一致しており、対応不要。
  - 2026-11-13 の手順 5 で見つかった不具合（未選択でも先頭行が対象になる）はこの修正で解消。
- 判定: 合格

## 2026-11-13 スナップショット Revert / Delete のワーカースレッド化（手順③）
- ブランチ / コミット: feature/async-snapshot（17f1d27）
- 対象: SN-04, SN-05, SN-07, SN-08
- 手順と結果:
  1. RAM 込みのスナップショットへ Revert → 処理中にメッセージが出て、ダイアログをドラッグしても固まらず、☓ で閉じなかった。
  2. 完了後にスナップショット一覧が更新され、★ が Revert 先に移った。
  3. Delete → 一覧から消えた。子を持つスナップショットも削除できた。
  4. Revert / Delete の確認ダイアログで No → 何も起きなかった。
  5. スナップショットを選択していない状態で Revert / Delete → 「Please select a snapshot.」は出ず、一覧の先頭のスナップショットを対象にした確認ダイアログが出た。
- 気づき:
  - 手順 5 は既存の不具合。`selectedSnapshotName()` が選択ではなくカレント行（`currentRow()`）を見ているため。今回の変更が原因ではない → 作業候補（`selectedItems()` で判定する）。
  - 対応: 4ab3420（2026-11-15）で `selectedItems()` による判定に修正。→ 2026-11-15 の項目を参照。
- 判定: 合格（手順 5 は 4ab3420 で修正済み）

## 2026-11-12 スナップショットダイアログの処理中ガード（手順②）
- ブランチ / コミット: feature/async-snapshot（71ab6d2）
- 対象: SN-08
- 手順と結果:
  1. running 状態の VM でSnapshotを Create 中に ☓、Esc、Alt+F4 → どれも閉じなかった。
  2. Snapshotd作成処理中は Delete の右に「Create Snapshot in progress...」が出て、一覧の行をクリックしても選択が変わらず、カーソルが作業中表示になった。
  3. 完了後にメッセージが消えてカーソルが戻り、グレーアウトしていた4 ボタンと一覧が使えた。Esc と ☓ で閉じられた。
  4. shutoff 状態の VM でSnapshotを Create した→ 一瞬だけメッセージが出てすぐ戻った。
  5. shutoff 状態の test-vm02 でSnapshotを Create → 「Failed to create snapshot」。コンソールに `qemu-img: Could not open '/var/lib/libvirt/images/myvm.qcow2': Failed to get "write" lock`。
- 気づき:
  - 手順 5 は test-vm01（running）と test-vm02 が myvm.qcow2 を共有していたため。QEMU のロックによる正常な拒否で、環境側の問題。
  - ダイアログの文言に libvirt の理由が出ないので原因が分かりにくい → 作業候補（スナップショット系 4 関数に `virGetLastErrorMessage()` を付ける）。
- 判定: 合格（SN-08）


## 2026-11-11 スナップショット作成中の GUI 応答性（SN-07）
- ブランチ / コミット: feature/async-snapshot（f472867）
- 対象: SN-07
- 手順と結果:
  1. running 状態の VM でスナップショットの Create を実施（RAM 込み、30 秒以上）→ 処理中にダイアログのタイトルバーをつかんで動かし続けたが、描画は止まらず「応答なし」も出なかった。
  2. コンソールの `timer fired` / `updateTable called` は遅延していないように見えたが、処理と重なったか確証なし。
- 判定: 合格

## 2026-11-04 スナップショット作成のワーカースレッド化（手順①）
- ブランチ / コミット: feature/async-snapshot（f472867）
- 対象: SN-03, SN-06, SN-08（新規）
- 手順と結果:
  1. running の test-vm03 で Create → OS の「応答なし」は出ず、完了後に一覧が更新され ★ が付いた。
  2. 処理中は Create / Revert / Delete / Close の 4 ボタンがグレーアウトし、完了後に戻った。
  3. 処理中に ☓ を押す → ダイアログが閉じた（② で塞ぐ予定の既知の挙動）。
  4. ☓ で閉じた後に ForceStop → コンソールに `libvirt: QEMU Driver error : Unable to read from monitor`、ForceStop の間 GUI が数秒固まり、約 1 秒後に yakumo-gui がクラッシュした（21:53:08）。
- 気づき:
  - ダイアログを閉じた後、MainWindow の一覧・ボタンが閉じる前の状態のまま（既存バグ: `on_snapshotButton_clicked` が `exec()` 後に更新しない）。ForceStop を押すと `runVMAction` 末尾の更新で直った。
  - 手順 4 で savevm 中の QEMU が kill され、qcow2 に libvirt が知らないスナップショット `t`（520 MiB）と leaked cluster 3 個が残った（`qemu-img snapshot -l` / `qemu-img check` で確認）。
  - クラッシュは coredump / apport / カーネルログに痕跡なし、原因未特定。
- 判定: 一部保留（SN-03, SN-06 合格。クラッシュは ② 実装後に再テスト）


## 2026-10-28 createVM の domain XML に ACPI を追加
- ブランチ / コミット: feature/acpi（b36d960）
- 対象: CR-01, CR-02, LC-02
- 手順と結果:
  1. `<apci/>` のタイプミスがある状態で CreateVM（test-vm03 / 2048 MB / 2 vCPU / test.qcow2）→ 「Failed to define domain」。`journalctl -u libvirtd` に `unsupported configuration: unexpected feature 'apci'` が記録されていた。
  2. `<apic/>` に修正。myvm.qcow2 をコピーした test-vm03.qcow2 を指定して CreateVM → 作成成功。
  3. `virsh dumpxml test-vm03 | grep -A3 features` → `<acpi/>` と `<apic/>` を確認。
  4. Start でログイン画面まで起動 → Shutdown → 数十秒後に行をクリックするとボタン配置が shutoff 用に切り替わり、その後の定期更新（70〜90 秒）で一覧の状態列も shutoff になった。
- 気づき:
  - createVM 失敗時の文言に libvirt の理由が付かない（ライフサイクル 4 関数には付けてある）→ 作業候補。開発者向けには有用だが、一般ユーザーの需要は未定。
  - 行クリックは詳細パネルとボタンだけ更新し、一覧の状態列は定期更新待ちになる（`on_vmTable_cellClicked` が `updateDetail` だけを呼ぶため）。小さな不整合。
  - test.qcow2 は空ディスク（20 GiB / 実サイズ 6 MiB、OS 無し）なので起動・停止のテストには使えない。
- 判定: 合格

## 2026-10-27 UI 改善 ③④（復元）
- ブランチ / コミット: feature/ui-improvements → main に ff マージ（④ c35d9b6、③ efca672）
- 対象: SN-02, DEL-01, DEL-02, DEL-03
- 手順と結果:
  1. ④ スナップショット名を空（空白のみを含む）で OK → 警告ダイアログ。キャンセル → 無言で閉じる。
  2. ③ 稼働中の VM で Delete → 確認ダイアログを出さずに理由を表示。
  3. ③ スナップショットが残る VM で Delete → 同様に理由を表示。
  4. ③ 削除可能な VM で Delete → 確認ダイアログ → 削除成功（test-vm03 を実際に削除）。
- 判定: 合格

## 2026-10-26 UI 改善 ②（復元）
- ブランチ / コミット: feature/ui-improvements（3f06f0c）
- 対象: LC-05
- 手順と結果:
  1. VM の状態ごとにボタンの有効/無効が切り替わることを確認（shutoff 中は ForceStop が押せない等）。
- 気づき: Shutdown / Reboot を押してもゲストに何も起きない。原因は生成 XML に `<features><acpi/>` が無く、i440fx で ACPI が無効のまま QEMU が起動していたため → feature/acpi で対応。
- 判定: ボタン制御は合格。ACPI は別作業。

## 2026-10-19 libvirt エラー理由の取得順序（復元）
- 対象: LC-06 の準備（UI 改善 ①）
- 手順と結果:
  1. 失敗した API の後に `virDomainFree` を呼んでから `virGetLastErrorMessage()` → "no error" になる（libvirt 10.0.0）。
  2. Free の前に取得 → "Requested operation is not valid: domain is not running" のような理由文が取れる。
- 対応: 96023ac（2026-10-20）で 4 関数とも Free より前に理由を取る順序に統一。
- 判定: 検証完了

## 2026-10-16 ウォッチドッグ v1（復元）
- ブランチ / コミット: feature/watchdog（2fe9ddd、7e22831）
- 対象: WD-01, WD-02, WD-03
- 手順と結果:
  1. `pkill -9` で qemu プロセスを落とす → 自動再起動、ステータスバーに復旧通知、一覧が即時更新。
  2. 4 回連続で落とす → 3 回まで再起動し、4 回目で諦め通知が 1 回だけ出る。
  3. 諦めた後に手動 Start → 再アームされ、再び自動再起動する。
- 判定: 合格

## 2026-10-03 コア IF 化 第 2 段階後の通しテスト（復元）
- ブランチ / コミット: main（519e67b）
- 対象: VM 操作・スナップショット操作の一通り
- 手順と結果:
  1. 全操作を一通り実行 → 機能面は問題なし。
- 気づき: 稼働中 VM へのスナップショット作成（RAM 込み）で `virDomainSnapshotCreateXML` が長時間ブロックし、OS の「応答なし」ダイアログが出る。待てば完了する。IF 化以前からの既存問題 → 作業候補（ワーカースレッド化）。
- 判定: 合格（既知問題 1 件）

## 2026-09-25 メモリ表示の単位（復元）
- 対象: 一覧・詳細のメモリ表示
- 手順と結果:
  1. 一覧のメモリが実際の 1024 倍で表示される（`virDomainInfo.maxMem` は KiB 単位）。
- 対応: d7cfeed（2026-09-26）で `info.maxMem / 1024` に修正。
- 判定: 不合格 → 修正済み

## 2026-07-11 スナップショット機能（復元）
- ブランチ / コミット: 0c935e4
- 対象: SN-01, SN-03, SN-04, SN-05
- 手順と結果:
  1. 停止中 VM と稼働中 VM で Create / List / Revert / Delete を実行 → 動作。
  2. 子を持つスナップショットを Delete → 子が reparent され削除成功（内部スナップショットの仕様）。
- 対応: 「子があると失敗」と書いていたコメントを 4103e91 で訂正。
- 判定: 合格
