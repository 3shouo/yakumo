
#include "libvirt_vm_service.h"
#include "libvirt_connection.h"
#include "vm_state_converter.h"
#include <libvirt/libvirt.h>
#include <libvirt/virterror.h>
#include <sstream>
#include <QDomDocument>
#include <QString>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <vector>



// このファイル内だけで使う補助関数
namespace {
// createVM の入力検証で使う上限・下限
constexpr unsigned int MIN_MEMORY_MB = 256;
constexpr unsigned int MAX_MEMORY_MB = 32768;
constexpr unsigned int MIN_VCPUS = 1;
constexpr unsigned int MAX_VCPUS = 16;

// ファイル先頭のマジックナンバーでqcow2形式かどうかを判定する
bool isQcow2File(const std::string& path)
{
    // バイナリモードでファイルを開く
    std::ifstream file(path, std::ios::binary);
    if (!file){
        return false;
    }

    // 先頭4バイトを読み込む
    unsigned char magic[4] = {0};
    file.read(reinterpret_cast<char*>(magic), 4);
    if (file.gcount() != 4){
        return false;
    }

    // qcow2 のマジックナンバーは "QFI\xFB" (0x51 0x46 0x49 0xFB)
    return magic[0] == 0x51 &&
           magic[1] == 0x46 &&
           magic[2] == 0x49 &&
           magic[3] == 0xFB;
}

// VM名・スナップショット名の文字チェック（英数字と - _ . のみ許可）
bool isValidName(const std::string& name)
{
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))){
            continue;
        }

        if (c == '-' || c == '_' || c == '.'){
            continue;
        }

        return false;
    }

    return true;
}

// XML文字確認
static std::string escapeXml(const std::string& text)
{
    std::string escaped;
    escaped.reserve(text.size());

    for (char c : text) {
        switch (c){
        case '&':
            escaped += "&amp;";
            break;
        case '<':
            escaped += "&lt;";
            break;
        case '>':
            escaped += "&gt;";
            break;
        case '"':
            escaped += "&quot;";
            break;
        case '\'':
            escaped += "&apos;";
            break;
        default:
            escaped += c;
            break;
        }
    }
    return escaped;
}

// １台のVMの定義XMLを読み、ディスクとして使用しているファイルのパスを outPaths に集める
// 対象は<disk type='file' device='disk'>だけ。CD-ROM やフロッピーは複数VMでの共有が普通なので集めない
// バッキングファイル（<backingStore> の中の <source>）は辿らない
VMResult collectDiskFiles(virDomainPtr dom, std::vector<std::string>* outPaths)
{
    if (!dom || !outPaths){                                                 // 入力か出力先がなければ何もできない
        return VMResult::failure("内部エラー : 引数が指定されていません");
    }
    outPaths->clear();                                                      // 前回の内容が残らないように空にしておく

    char* xml = virDomainGetXMLDesc(dom, 0);                                // VM定義XMLをC文字列で取得
    if(!xml){
        std::string reason = virGetLastErrorMessage();
        return VMResult::failure("Failed to get domain XML: " + reason);
    }

    QDomDocument document;
    bool parsed = document.setContent(QString::fromUtf8(xml));              // XML文字列を解析してDOMツリー化
    free(xml);                                                              // libvirtがmallocで確保した文字列なのでfreeで解放する

    if (!parsed){
        return VMResult::failure("Failed to parse domain XML");
    }

    QDomNodeList diskNodes = document.elementsByTagName("disk");            // <disk>要素を全部集める

    for (int i = 0; i < diskNodes.count(); i++) {
        QDomElement disk = diskNodes.at(i).toElement();

        if (disk.attribute("type") != "file") {                             // ファイル以外（block、networkなど）は読み飛ばす
            continue;
        }

        if (disk.attribute("device", "disk") != "disk") {                   // cdrom・floppyは読み飛ばす（省略時はdisk扱い）
            continue;
        }

        QString file = disk.firstChildElement("source").attribute("file"); // 直下の<source>のfile属性
        if (file.isEmpty()){                                                // 空のドライブなどは読み飛ばす
            continue;
        }

        outPaths->push_back(file.toStdString());                            // 見つかったパスを出力先へ追加
    }

    return VMResult::success();
}

// 2つのパスが同じファイルを指しているかを判定する
// シンボリックリンクやハードリンクで別名になっていても、実体が同じならtrueを返す
bool isSameFile(const std::string& pathA, const std::string& pathB)
{
    std::error_code ec;                                                     // 例外の代わりにエラーを受け取る入れ物
    if(std::filesystem::equivalent(pathA, pathB, ec)){                      // 実体（デバイス番号とinode番号）が同じか
        return true;
    }

    // どちらかのファイルが無いなどで実体が比べられない場合は整理したパス文字列で比べる
    return std::filesystem::path(pathA).lexically_normal() ==
           std::filesystem::path(pathB).lexically_normal();
}

// 1台のVMが diskPath と同じファイルをディスクに使用していれば、そのVMを outNames に追加する
// selfName と同じ名前のVMは調べない（起動しようとしているVM自身を除外するため）
VMResult checkDomainForDisk(virDomainPtr dom, const std::string& diskPath, const std::string& selfName, std::vector<std::string>* outNames)
{
    if (!dom || !outNames){                                                 // 入力か出力先がなければ何もできない
        return VMResult::failure("内部エラー : 引数が指定されていません");
    }

    const char* rawName = virDomainGetName(dom);                            // VM名を取得（domが持つ文字列なのでfree不要）
    if (!rawName){
        std::string reason = virGetLastErrorMessage();
        return VMResult::failure("Failed to get domain name: " + reason);
    }
    std::string vmName = rawName;                                           // 扱いやすいstd::stringへコピー

    if (vmName == selfName){
        return VMResult::success();                                         // 自分自身は照合の対象外
    }

    std::vector<std::string> paths;                                         // このVMのディスクパスの受取用
    VMResult collected = collectDiskFiles(dom, &paths);
    if (!collected.ok) {
        return VMResult::failure("Failed to read disks of VM '" + vmName + "': " + collected.message);
    }

    for (const std::string& path : paths) {
        if (isSameFile(path, diskPath)){
            outNames->push_back(vmName);                                    // 同じディスクを使用しているVMとして記録
            break;                                                          // 同じVM名を二重に入れない
        }
    }

    return VMResult::success();
}

// diskPath と同じファイルをディスクに使用しているVMの名前を outNames に集める
// selfName : 照合から除外するVMの名前。除外しないなら空文字列を渡す
// activeOnly : true なら稼働中のVMだけ、false なら停止中も含めた全VMを調べる
// 1台でも定義を読めなければ失敗を返す（確認できないまま通さない）
VMResult findDiskConflicts(virConnectPtr conn, const std::string& diskPath,
                            const std::string& selfName, bool activeOnly,
                            std::vector<std::string>* outNames)
{
    if (!conn || !outNames) {                                              // 接続か出力先がなければ何もできない
        return VMResult::failure("内部エラー : 引数が指定されていません");
    }
    outNames->clear();                                                     // 前回の内容が残らないように空にしておく

    unsigned int flags = VIR_CONNECT_LIST_DOMAINS_ACTIVE;                  // 稼働中のVMは必ず調べる
    if (!activeOnly){
        flags |= VIR_CONNECT_LIST_DOMAINS_INACTIVE;                       // 指定があれば停止中のVMも調べる
    }

    virDomainPtr* domains = nullptr;                                       // ドメインの配列（libvirt側が確保する）
    int count = virConnectListAllDomains(conn, &domains, flags);
    if (count < 0){
        std::string reason = virGetLastErrorMessage();
        return VMResult::failure("Failed to list domains: " + reason);
    }

    VMResult result = VMResult::success();                                 // 途中で失敗したらここにいれて、解放だけは最後まで続ける

    for (int i = 0; i < count; i++) {
        if (result.ok) {
            result = checkDomainForDisk(domains[i], diskPath, selfName, outNames);
        }
        virDomainFree(domains[i]);                                         // 個々のドメインハンドルを解放
    }
    free(domains);                                                         // 配列本体はlibvirtがCのmallocで確保したのでfreeで解放

    return result;
}

// VM名の一覧を'a', 'b'の形の1つの文字列にまとめる（エラーメッセージ用）
std::string joinNames(const std::vector<std::string>& names)
{
    std::string joined;                                                    // 結果を組み立てていく文字列（最初は空）
    for (const std::string& name : names) {
        if (!joined.empty()) {                                             // 2つ目以降の前には区切りを入れる
            joined += ", ";
        }
        joined += "'" + name + "'";                                         // 名前を引用符で囲んで追加
    }
    return joined;
}

} // namespace

// ---- VMライフサイクル ----

VMResult LibvirtVMService::createVM(
    const std::string& name,
    unsigned int memoryMB,
    unsigned int vcpus,
    const std::string& diskPath)
{
    if (name.empty()) {
        return VMResult::failure("VM name is empty");
    }

    if (!isValidName(name)) {
        return VMResult::failure("VM name contains invalid characters");
    }

    if (memoryMB < MIN_MEMORY_MB || memoryMB > MAX_MEMORY_MB) {
        std::ostringstream message;
        message << "Memory must be between " << MIN_MEMORY_MB << " and " << MAX_MEMORY_MB << " MB";
        return VMResult::failure(message.str());
    }

    if (vcpus < MIN_VCPUS || vcpus > MAX_VCPUS) {
        std::ostringstream message;
        message << "vCPUs must be between " << MIN_VCPUS << " and" << MAX_VCPUS;
        return VMResult::failure(message.str());
    }

    if (diskPath.empty()) {
        return VMResult::failure("Disk path is empty");
    }

    if (!std::filesystem::path(diskPath).is_absolute()) {
        return VMResult::failure("Disk path must be absolute");
    }

    if (!std::filesystem::path(diskPath).is_absolute()) {
        return VMResult::failure("Disk path must be absolute");
    }

    if (!std::filesystem::exists(diskPath)) {
        return VMResult::failure("Disk image file does not exist");
    }

    if (!std::filesystem::is_regular_file(diskPath)) {
        return VMResult::failure("Disk path is not a regular file");
    }

    // 拡張子ではなくファイルの中身（マジックナンバー）でqcow2かどうかを判定する
    if (!isQcow2File(diskPath)) {
        return VMResult::failure("Disk image must be a qcow2 file");
    }

    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr existingDom = virDomainLookupByName(conn.get(), name.c_str());
    if (existingDom) {
        virDomainFree(existingDom);             // 見つかったハンドルを解放してから拒否
        return VMResult::failure("Domain already exists");
    }

    // 同じディスクイメージを使っているVMがすでにあれば作成を拒否する（停止中のVMも対象）
    std::vector<std::string> conflictNames;                          // 同じディスクを使用しているVM名の受取用
    VMResult conflictCheck = findDiskConflicts(conn.get(), diskPath, "", false, &conflictNames);
    if (!conflictCheck.ok) {                                          // 確認できなかった場合は安全のため作成しない
        return VMResult::failure(
            "Could not verify that the disk image is unused, so the VM was not created:" + 
            conflictCheck.message);
    }

    if (!conflictNames.empty()) {                                   // 1台でも見つかったら拒否
        return VMResult::failure(
            "Disk image '" + diskPath + "' is already used by VM " + joinNames(conflictNames) +
            ". Sharing one disk image between VMs can cause data loss. " +
            "Copy the image file and use the copy for the new VM.");
    }

    std::string escapedName = escapeXml(name);
    std::string escapedDiskPath = escapeXml(diskPath);

    std::ostringstream xml;

    xml
        << "<domain type='kvm'>"
        << "<name>" << escapedName << "</name>"
        << "<memory unit='MiB'>" << memoryMB << "</memory>"
        << "<vcpu>" << vcpus << "</vcpu>"
        << "<os>"
        << "<type arch='x86_64'>hvm</type>"
        << "</os>"
        << "<features>"      // ゲストに見せるハードウェア機能を宣言するブロック
        << "<acpi/>"        // ACPI を有効化。Shutdown/Rebootの電源ボタン通知が届くようになる
        << "<apic/>"        // APIC を有効化。x86の標準構成でvirt-managerも常に付与する
        << "</features>"    // ブロック終了
        << "<devices>"
        << "<disk type='file' device='disk'>"
        << "<driver name='qemu' type='qcow2'/>"
        << "<source file='" << escapedDiskPath << "'/>"
        << "<target dev='vda' bus='virtio'/>"
        << "</disk>"
        << "<interface type='network'>"
        << "<source network='default'/>"
        << "<model type='virtio'/>"
        << "</interface>"
        << "<graphics type='vnc' port='-1' autoport='yes' listen='127.0.0.1'>"
        << "<listen type='address' address='127.0.0.1'/>"
        << "</graphics>"
        << "<video>"
        << "<model type='virtio'/>"
        << "</video>"
        << "<input type='tablet' bus='usb'/>"
        << "<console type='pty'/>"
        << "</devices>"
        << "</domain>";

    virDomainPtr dom = virDomainDefineXML(conn.get(), xml.str().c_str());   // XMLをlibvirtに登録
    if (!dom) {
        return VMResult::failure("Failed to define domain");
    }

    virDomainFree(dom);
    return VMResult::success();
}

VMResult LibvirtVMService::startVM(const std::string& name)
{
    LibvirtConnection conn;         // 接続を開く（関数を抜けるときに自動で閉じる）
    if(!conn.isValid()){
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());     //名前からVM（ドメイン）を検索
    if(!dom){
        return VMResult::failure("Domain not found: " + name);
    }

    // 起動前に、このVMのディスクを稼働中の別のVMが使用していないか確認する
    std::vector<std::string> diskPaths;                                     // このVM自身のディスクパスの受取用
    VMResult collected = collectDiskFiles(dom, &diskPaths);
    if (!collected.ok) {                                                    // 自分の定義を読めなければ安全のため起動しない
        virDomainFree(dom);
        return VMResult::failure("Could not read the disks of VM '" + name + "', so it was not started: " + collected.message);
    }

    for (const std::string& diskPath : diskPaths) {
        std::vector<std::string> conflictNames;
        VMResult conflictCheck = findDiskConflicts(conn.get(), diskPath, name, true, &conflictNames);
        if (!conflictCheck.ok) {
            virDomainFree(dom);
            return VMResult::failure("Could not verify that the disks of VM '" + name + "' are unused, so it was not started: " + conflictCheck.message);
        }

        if (!conflictNames.empty()) {
            virDomainFree(dom);
            return VMResult::failure(
                "Cannot start VM '" + name + "': its disk image '" + diskPath +
                "' is in use by running VM " + joinNames(conflictNames) +
                ". Stop that VM first, or give this VM its own copy of the image.");
        }
    }

    int ret = virDomainCreate(dom);         // 起動（libvirtではCreateが「起動」の意味）
    if (ret != 0) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);                 // return する前にハンドルを解放
        return VMResult::failure("Failed to start VM '" + name + "': " + reason);
    }

    virDomainFree(dom);                     // ドメインハンドルを開放
    return VMResult::success();
}

VMResult LibvirtVMService::shutdownVM(const std::string& name)
{
    LibvirtConnection conn;
    if(!conn.isValid()){
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());
    if(!dom){
        return VMResult::failure("Domain not found: " + name);
    }

    int ret = virDomainShutdown(dom);      // ゲストOSへ通常終了を依頼
    if (ret != 0) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to shutdown VM '" + name + "': " + reason);
    }

    virDomainFree(dom);
    return VMResult::success();
}

VMResult LibvirtVMService::forceStopVM(const std::string& name)
{
    LibvirtConnection conn;
	if (!conn.isValid()) {
		return VMResult::failure("Failed to connect to hypervisor");
	}

	virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());
	if (!dom) {
		return VMResult::failure("Domain not found: " + name);
	}

    int ret = virDomainDestroy(dom);    // 電源断相当の強制停止
    if (ret != 0) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to force-stop VM '" + name + "': " + reason);
    }

    virDomainFree(dom);
    return VMResult::success();
}

VMResult LibvirtVMService::rebootVM(const std::string& name)
{
    LibvirtConnection conn;
	if (!conn.isValid()) {
		return VMResult::failure("Failed to connect to hypervisor");
	}

	virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());
	if (!dom) {
		return VMResult::failure("Domain not found: " + name);
	}

    int ret = virDomainReboot(dom, 0);  // 第2引数 0 = デフォルト方式で再起動
    if (ret != 0) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to reboot VM '" + name + "': " + reason);
    }

    virDomainFree(dom);
    return VMResult::success();
}

VMResult LibvirtVMService::deleteVM(const std::string& name)
{
    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + name);
    }

    // 起動中はVMを削除しない
    if (virDomainIsActive(dom) == 1) {
        virDomainFree(dom);             // return する前にハンドルを開放
        return VMResult::failure("Cannot delete a running VM. Shut it down first.");
    }

    // スナップショットが残っていると undefine が失敗するので、件数を数えて先に知らせる
    int snapshotCount = virDomainSnapshotNum(dom, 0);
    if (snapshotCount > 0) {
        virDomainFree(dom);
        std::ostringstream message;    // 数値を文中に埋め込むための文字列ストリーム
        message << "Cannot delete: " << snapshotCount << " snapshot(s) still exist. Delete the snapshots first.";
        return VMResult::failure(message.str());
    }

    int ret = virDomainUndefine(dom);   // VM定義の削除（ディスクイメージを消さない）
    if (ret != 0) {
        // 想定外の失敗は libvirt が返したエラー文をそのまま伝える
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to undefine domain '" + name + "': " + reason);
    }

    virDomainFree(dom);
    return VMResult::success();
}

// ---- 情報取得 ----
VMResult LibvirtVMService::listVMs(std::vector<VMInfo>* outVms)
{
    if (!outVms) {                              // 出力先がなければ何もできない
        return VMResult::failure("内部エラー : 出力先が指定されていません");
    }
    outVms->clear();                            // 前回の内容が残らないように空にしておく

    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr* domains = nullptr;            // ドメインの配列（libvirt側が確保している）
    int count = virConnectListAllDomains(
        conn.get(),
        &domains,
        VIR_CONNECT_LIST_DOMAINS_ACTIVE |       // 稼働中と
        VIR_CONNECT_LIST_DOMAINS_INACTIVE       // 停止中の両方を列挙
    );

    if (count < 0) {                            // 列挙自体の失敗（-1が返る）
        std::string reason = virGetLastErrorMessage();
        return VMResult::failure("Failed to list domains: " + reason);
    }

    for (int i = 0; i < count; i++) {
        virDomainInfo info;
        if (virDomainGetInfo(domains[i], &info) == 0) {
            VMInfo vm;
            vm.name     = virDomainGetName(domains[i]);
            vm.state    = convertState(info.state);
            vm.vcpus    = info.nrVirtCpu;
            vm.memoryMB = info.maxMem / 1024;
            vm.isActive = virDomainIsActive(domains[i]) == 1;

            // 停止理由を取得し、クラッシュ起因かどうかを判定する
            int state = 0;                      // libvirt生の状態値の受け取り用
            int reason = 0;                     // その状態になった理由の受け取り用
            if (virDomainGetState(domains[i], &state, &reason, 0) == 0) {    // 成功時のみ判定（失敗時はfalseのまま）
                vm.crashed =
                    (state == VIR_DOMAIN_CRASHED) ||                        // ゲストがパニックして保存された状態
                    (state == VIR_DOMAIN_SHUTOFF &&
                     reason == VIR_DOMAIN_SHUTOFF_CRASHED);                 // QEMUプロセスの異常死などで停止した
            }


            outVms->push_back(vm);
        }
        virDomainFree(domains[i]);              // 個々のドメインハンドルを開放
    }
    free(domains);                              // 配列本体はlibvirtがCのmallocで確保したのでfreeで開放

    return VMResult::success();
}


VMResult LibvirtVMService::getVncConsoleInfo(const std::string& name, VncConsoleInfo* outInfo)
{
    if (!outInfo) {
        return VMResult::failure("内部エラー : 出力先が指定されていません");
    }

    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), name.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + name);
    }

    if (virDomainIsActive(dom) != 1) {              // 停止中のVMにVNC画面はない
        virDomainFree(dom);
        return VMResult::failure("VM is not running");
    }

    char* xml = virDomainGetXMLDesc(dom, 0);  // VM定義XMLをC文字列で取得
    if (!xml) {
        virDomainFree(dom);
        return VMResult::failure("Failed to get domain XML");
    }

    QDomDocument document;
    bool parsed = document.setContent(QString::fromUtf8(xml));              // XML文字列を解析してDOMツリー化

    free(xml);                                                              // libvirtがmallocで確保した文字列なのでfreeで解放
    virDomainFree(dom);                                                     // 以降はXMLだけで用が足りるのでここで解放

    if (!parsed) {
        return VMResult::failure("Failed to parse domain XML");
    }

    QDomNodeList graphicsNodes = document.elementsByTagName("graphics");    // <graphics>要素を全部集める

    for (int i = 0; i < graphicsNodes.count(); ++i) {
        QDomElement graphics = graphicsNodes.at(i).toElement();

        if (graphics.attribute("type") != "vnc") {                         // vnc以外（spiceなど）は読み飛ばす
            continue;
        }

        bool ok = false;
        int port = graphics.attribute("port").toInt(&ok);                   // port属性を数値へ変換（成否がokに入る）

        if (!ok || port <= 0) {                                             // 未割り当て時はport="-1"が入っている
            return VMResult::failure("VNC port is not assigned");
        }

        QString host = graphics.attribute("listen");
        if (host.isEmpty()) {
            host = "127.0.0.1";                                             // listen指定がなければローカルとみなす
        }

        outInfo->host = host.toStdString();                                 // 見つかった接続情報を出力引数へ書き込む
        outInfo->port = port;

        return VMResult::success();
    }

    return VMResult::failure("VNC graphics device was not found");
}

// ---- スナップショット ----

VMResult LibvirtVMService::createSnapshot(
    const std::string& vmName,
    const std::string& snapshotName,
    const std::string& description)
{
    if (snapshotName.empty()) {
        return VMResult::failure("Snapshot name is empty");
    }

    if (!isValidName(snapshotName)) {
        return VMResult::failure("Snapshot name contains invalid characters");
    }

    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), vmName.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + vmName);
    }

    // スナップショット定義XMLを組み立てる（名前と説明はエスケープ）
    std::string escapedName = escapeXml(snapshotName);
    std::string escapedDesc = escapeXml(description);

    std::ostringstream xml;
    xml << "<domainsnapshot>"
        << "<name>"         << escapedName << "</name>"
        << "<description>"  << escapedDesc << "</description>"
        << "</domainsnapshot>";

    // flags=0 → 稼働中ならRAM込み、停止中はディスクのみ
    virDomainSnapshotPtr snap = virDomainSnapshotCreateXML(dom, xml.str().c_str(), 0);

    if (!snap) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to create snapshot '" + snapshotName + "': " + reason);
    }

    virDomainSnapshotFree(snap);        // 確保した順と逆に解放
    virDomainFree(dom);
    return VMResult::success();

}

VMResult LibvirtVMService::listSnapshots(const std::string& vmName, std::vector<SnapshotInfo>* outSnapshots)
{
    if (!outSnapshots) {
        return VMResult::failure("内部エラー : 出力先が指定されていません");
    }
    outSnapshots->clear();      // 前回の内容が残らないように空にしておく

    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), vmName.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + vmName);
    }

    virDomainSnapshotPtr* snaps = nullptr;      // スナップショットの配列（libvirtが確保する）
    int count = virDomainListAllSnapshots(dom, &snaps, 0);

    if (count < 0) {
        // 失敗理由は virDomainFree より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainFree(dom);
        return VMResult::failure("Failed to list snapshots of '" + vmName + "': " + reason);
    }

    for (int i = 0; i < count; i++) {
        SnapshotInfo info{};                    // メンバを0/空で初期化

        char* xml = virDomainSnapshotGetXMLDesc(snaps[i], 0);
        if (xml) {
            QDomDocument doc;
            if (doc.setContent(QString::fromUtf8(xml))) {
                QDomElement root  = doc.documentElement();
                info.name         = root.firstChildElement("name").text().toStdString();
                info.description  = root.firstChildElement("description").text().toStdString();
                info.state        = root.firstChildElement("state").text().toStdString();
                info.parent       = root.firstChildElement("parent")
                                        .firstChildElement("name").text().toStdString();
                info.creationTime = root.firstChildElement("creationTime").text().toLongLong();
            }
            free(xml);             // libvirt が確保した文字列を解放
        }

        info.isCurrent = (virDomainSnapshotIsCurrent(snaps[i], 0) == 1);

        outSnapshots->push_back(info);      // 出力引数へ追加
        virDomainSnapshotFree(snaps[i]);
    }

    free(snaps);
    virDomainFree(dom);
    return VMResult::success();
}


VMResult LibvirtVMService::revertSnapshot(const std::string& vmName, const std::string& snapshotName)
{
    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), vmName.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + vmName);
    }

    virDomainSnapshotPtr snap = virDomainSnapshotLookupByName(dom, snapshotName.c_str(), 0);
    if (!snap) {
        virDomainFree(dom);
        return VMResult::failure("Snapshot not found: " + snapshotName);
    }

    int ret = virDomainRevertToSnapshot(snap, 0);       // 復元実行

    if (ret != 0) {
        // 失敗理由は Free より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainSnapshotFree(snap);
        virDomainFree(dom);
        return VMResult::failure("Failed to revert snapshot '" + snapshotName + "': " + reason);
    }

    virDomainSnapshotFree(snap);
    virDomainFree(dom);

    return VMResult::success();
}

VMResult LibvirtVMService::deleteSnapshot(const std::string& vmName, const std::string& snapshotName)
{
    LibvirtConnection conn;
    if (!conn.isValid()) {
        return VMResult::failure("Failed to connect to hypervisor");
    }

    virDomainPtr dom = virDomainLookupByName(conn.get(), vmName.c_str());
    if (!dom) {
        return VMResult::failure("Domain not found: " + vmName);
    }

    virDomainSnapshotPtr snap = virDomainSnapshotLookupByName(dom, snapshotName.c_str(), 0);
    if (!snap) {
        virDomainFree(dom);
        return VMResult::failure("Snapshot not found: " + snapshotName);
    }

    // flags=0 : このスナップショットのみ削除（子は親側へ付け替えられる）
    int ret = virDomainSnapshotDelete(snap, 0);

    if (ret != 0) {
        // 失敗理由は Free より先に取り出す（Free を呼ぶと Libvirt 内部のエラーが消える）
        std::string reason = virGetLastErrorMessage();
        virDomainSnapshotFree(snap);
        virDomainFree(dom);
        return VMResult::failure("Failed to delete snapshot '" + snapshotName + "': " + reason);
    }

    virDomainSnapshotFree(snap);
    virDomainFree(dom);

    return VMResult::success();
}

