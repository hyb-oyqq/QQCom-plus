# QQCom-plus OTA 自动升级方案

QQCom-plus 采用 Windows 桌面程序常见的 Release + zip + 独立更新器方案：客户端读取一个很小的 JSON 清单，发现新版本后下载 GitHub Release 的 zip 包；更新器等待主程序退出，解压并覆盖程序目录，然后重新启动 QQCom-plus。

本方案刻意不做旧版本回滚。更新失败时保留错误日志，用户可以重新下载当前版本的 Release 包覆盖修复。这样实现简单，适合 QQCom-plus 当前单机工具的发布规模。

## 资源布局

GitHub 仓库只保存源码和清单，二进制放在 Release 附件：

```text
https://api.github.com/repos/hyb-oyqq/QQCom-plus/contents/ota/stable.json?ref=master
https://github.com/hyb-oyqq/QQCom-plus/releases/download/v<version>/QQCom-plus-<version>-win64.zip
```

客户端通过 GitHub Contents API 读取清单：响应的 `content` 字段是带换行的 base64 正文，客户端解码后再按下文校验。未登录调用按 IP 每小时限 60 次，启动检查和手动检查远低于这个量；多人共用出口 IP 时可能偶尔被限流。大陆网络访问 `api.github.com` 和附件下载域名可能不稳定，自动检查失败只在状态栏提示，可稍后手动重试或直接从 Release 页面下载。Release 附件链接会跳转到 GitHub 的附件下载域名，客户端只跟随 HTTPS 跳转。

稳定清单应在 zip 已发布、校验并人工试装后再更新。清单示例见 [`ota/stable.example.json`](../ota/stable.example.json)。

## 下载线路与镜像

大陆网络直连 GitHub 常不稳定，设置里提供三档更新线路（偏好键 `update/route`）：

| 线路 | 行为 |
| --- | --- |
| 自动（默认，设置里显示为「自动：自动优选线路」） | 先直连 GitHub 读清单，首个请求只等 5 秒。拿不到 GitHub 的更新信息时（网络错误、HTTP 错误含限流返回的 403、返回内容不是合法清单）改用所选镜像再读一次，状态栏提示「已改用镜像线路」。镜像也失败只报一次「检查更新失败」，不在两条线路间来回重试。镜像前缀有效时，安装包下载前先测速，从快的一边下载，见下文 |
| 镜像（设置里显示为「总是用镜像」） | 清单和安装包都经所选镜像，不先试直连 |
| 直连（设置里显示为「只连 GitHub」） | 只访问 GitHub，不使用镜像 |

镜像的用法是把原始地址整个接在镜像前缀后面。经镜像读取清单时，地址由 raw 清单地址和前缀拼成：

```text
https://raw.githubusercontent.com/hyb-oyqq/QQCom-plus/master/ota/stable.json
→ <前缀>https://raw.githubusercontent.com/hyb-oyqq/QQCom-plus/master/ota/stable.json
```

安装包地址同理，是清单里的 `download.url` 前面接上前缀。「总是用镜像」「只连 GitHub」两档（以及没有有效镜像前缀、退回直连的「自动」）里，安装包线路跟随清单：清单经镜像取得，安装包也走镜像；清单直连取得时，安装包也直连。「自动」且镜像前缀有效时不再跟随清单，每次下载的来源都由下载前测速排定，见下一段。镜像前缀（偏好键 `update/mirror`）须是 HTTPS 地址，不能带用户信息、查询或片段，保存时补末尾 `/`。设置窗口预置了几个实测可用的镜像，也可手填，并可以点「一键测速」：对 GitHub 直连、全部预置镜像和有效的自定义镜像各取一次原始清单（直连取 raw 清单地址，镜像取接上前缀后的地址，每项最多等 5 秒），能读到合法清单才算可用，耗时是发出到收完的时间。镜像返回网页（拦截页）或连不上记为不可用，超时同样不可用；无效的自定义地址不发请求。测速只给出各源的延迟，不改线路和镜像的选择，也不写偏好。

「自动」线路在安装包下载前先测速，再决定每次下载走哪边。仅当线路为「自动」且镜像前缀有效时才测；「镜像」「直连」不测，行为不变。清单的取得方式不变（先直连 GitHub API，失败再用镜像），测速只决定安装包的来源，无论从哪边下载，都按清单里的大小和 SHA-256 核对。测速对直连和所选镜像各取一次原始清单，每项最多等 3 秒，两项同时进行，期间状态栏提示「正在比较 GitHub 与镜像的速度…」，最迟 3 秒后照常开始下载。下载最多 4 次，各次的来源按测速结果排：

| 测速结果 | 4 次下载的来源顺序 |
| --- | --- |
| 两边都可用 | 快的先（耗时相等时直连先），之后交替 |
| 只有一边可用 | 前 3 次用可用的一边，第 4 次试另一边 |
| 两边都不可用（含都超时） | 直连、镜像交替，直连先 |

这样镜像宕机或 GitHub 偶然失败一次时，重试会回到可用的一边，不会把几次机会都耗在坏源上。

经镜像获取清单后，「发现新版本」确认框首行写明「更新信息来自镜像 <镜像域名>」。确认框里的说明页地址取自清单，只在是 HTTPS 地址时列出，并按纯文本显示。安装包地址接上镜像前缀后同样要是允许的更新地址，否则这次下载算失败，不发请求。

SHA-256 来自清单。清单若也经镜像获取，镜像可同时替换安装包和哈希；「自动」档因此总是先试直连 GitHub。

启动自动检查由偏好键 `update/autoCheck`（默认开启）和环境变量 `QQCOM_DISABLE_UPDATE` 共同决定：两者任一关闭就不自动检查，设置 → 更新 →「立即检查」始终可手动使用。`--local-update-source` 与 `QQCOM_OTA_MANIFEST_URL` 指定的来源优先于线路设置，都不接镜像，仍按「网络代理」设置走代理（本地回环自测来源除外：`--local-update-source` 指向的回环地址一律不经代理，那是本机自测，不是真正的更新请求）；`--local-update-source` 另会无视自动检查开关，保持本地自测行为不变。线路设置每次检查时读取，修改后无需重启。设置窗口里的「立即检查」按页面上当前选的线路、镜像和代理检查，不必先点「确定」，也不保存；覆盖来源同样优先。

## 网络代理

更新请求另有一项网络代理设置（设置 → 更新 →「网络代理」）。它作用于检查更新的全部请求：GitHub 与镜像的清单、设置里的「一键测速」、「自动」线路下载前的测速和安装包下载，跟随的跳转也一样；端点通信（串口、TCP、UDP）不受影响。

| 选项（偏好键 `update/proxyMode`） | 行为 |
| --- | --- |
| 使用系统代理（默认，`system`） | 按 Windows 的系统代理设置走 |
| 不使用代理（`none`） | 都不经代理，系统里设了代理也不用 |
| 自定义代理（`custom`） | 都经 `update/proxyType`（`http` 默认或 `socks5`）、`update/proxyHost`、`update/proxyPort`（1–65535）指定的代理，HTTP 代理对 HTTPS 地址用 CONNECT 隧道。代理连不上时这次请求失败，按原有的失败提示和重试处理，不会绕过代理去连。不支持需要用户名和密码的代理 |

代理设置在「确定」后写入偏好，每次检查时读取，不用重启；已经开始的检查和下载沿用开始时的代理；「立即检查」「一键测速」用页面上还没「确定」的设置。四个键一起写，没改就都不写。未知的模式按使用系统代理，未知的类型按 HTTP，端口不在 1–65535 按未填。自定义代理的地址只能是裸主机（主机名、IPv4 或不带方括号的 IPv6；带 `://`、`/` 或方括号，或写成 `host:port` 的都不算）。地址或端口缺了或不合格时设置页不让「确定」；配置被手改成这样时，检查和测速一个请求都不发，按失败处理。代理在 update.log 里的记录见下文「更新日志格式」。

## 清单格式

| 字段 | 说明 |
| --- | --- |
| `schema` | 清单协议版本，当前为 `1` |
| `product` | 必须为 `QQCom-plus` |
| `channel` | `stable` 或 `beta` |
| `version` | 目标版本，使用 `主.次.修订` |
| `mandatory` | 是否强制升级；默认 `false` |
| `releaseDate` | 发布时间（UTC，ISO 8601），仅供记录，客户端不使用 |
| `download.type` | 必须为 `zip` |
| `download.url` | Release zip 的 HTTPS 地址 |
| `download.size` | zip 字节数 |
| `download.sha256` | zip 的 SHA-256，用于发现下载损坏 |
| `notesUrl` | Release 说明地址。安装包根目录另有一份 `更新记录.md`，就是仓库根目录的同名文件 |

客户端处理规则：

1. 只接受 HTTPS、`product=QQCom-plus`、已知 `schema` 和 `type=zip`。本地自测可以用 `--local-update-source http://127.0.0.1:<端口>` 打开本次进程的回环源；这个源不写入配置，也不能把下载地址改到其它主机或端口。
2. 目标版本不高于当前版本时忽略；不支持降级。
3. 下载到 `%TEMP%\QQCom-plus-update\<version>\`，校验文件大小和 SHA-256。
4. 校验成功后启动更新器，主程序退出；校验失败删除临时文件并提示用户。
5. 启动约 3 秒后自动检查。有新版本时询问是否下载；下载过程显示进度，可以取消。状态栏只显示简短状态：「正在检查更新」「已是最新版本」「已改用镜像线路」「正在比较 GitHub 与镜像的速度…」（自动线路下载前测速，最多 3 秒）或「检查更新失败」。不展示 HTTP 码、路径或清单字段。自动检查失败不弹窗。手动检查使用同样的状态文案。自动检查可在设置里关闭，`QQCOM_DISABLE_UPDATE=1` 同样只关闭自动检查，手动检查不受影响。线路与镜像见上文「下载线路与镜像」。

安装包由程序自己下载，不经 Qt 的下载组件（QNetworkAccessManager）：每次尝试用一条加密连接发一个 HTTP/1.1 请求，跟随跳转时每一跳各用一条。原因是 Qt 的下载组件把 HTTPS 连接的读缓冲固定为 64 KB，Qt 6.10.1 的 HTTP 代理和 SOCKS5 通道在这个上限下会丢读通知，经代理下载时会在中途或末尾卡住；程序自己的连接读缓冲不设上限。清单和测速的应答都很小，仍经 Qt 的下载组件。安装包连接的代理按「网络代理」设置决定，使用系统代理时取系统给出的第一项。跳转最多跟 5 次，目标必须是允许的更新地址，且 HTTPS 不能跳到 HTTP；不允许的目标一次都不连，这一次尝试算失败。一次尝试从开始到收到第一段正文（连接、握手、跟随跳转和等应答头加在一起）超过 10 秒，或之后连续 10 秒没有收到新的正文（两段正文之间，或最后一段之后迟迟不结束），都算卡住，这一次被中断后重试。每次重试前先等一会儿，而且一次比一次等得久：第 2 次之前 400 毫秒，第 3 次之前 3 秒，第 4 次之前 8 秒，不论这一次是因为什么失败的。这样网络瞬间就失败时（例如 Wi-Fi 断开、代理切换节点），4 次机会不会在一秒内用光，短暂的中断能等过去，已收到的部分也能接着续传。等待期间进度框一直显示「连接中断，正在重新下载（第 N/4 次）」，可以取消。收到的正文（累计数）超过清单里的大小时，这一次马上中断，超出的部分不写盘，按失败重试。

安装包支持断点续传。下载时先写到 `<安装包路径>.part`，同一次下载的 4 次尝试共用这个文件：

- 一次尝试开始时，`.part` 已有 N 字节（0 < N < 清单大小）就在请求里带 `Range: bytes=N-`。不带 `If-Range`，换了线路（直连与镜像之间）也照样续传，最后由大小和 SHA-256 把关。`.part` 正好有清单大小那么多字节时不再请求，直接校验；比清单大小还大时丢掉，这一次从 0 下。
- 应答 206 且 `Content-Range` 是 `bytes N-<清单大小-1>/<清单大小>`：接着写。应答 200 且长度等于清单大小或不知道长度（服务器不支持续传）：清空 `.part`，从头写。应答 200 但 `Content-Length` 不是清单大小（多半是镜像的拦截页或别的文件）：不清空 `.part`，这一次中断、按失败（`error`）算，下一次接着续传。206 但范围对不上（起点不是 N、没到结尾或总长不是清单大小），或应答 416：这一次算失败，删掉 `.part`，下一次不带 Range 从头下。是否接受续传在第一段正文到达之前就定下来，不会把整份正文接在旧内容后面。
- 一次尝试正常结束（不论按 `Content-Length`、分块传输还是收到对方断开为止），`.part` 就改名为安装包，再校验大小和 SHA-256。比清单小的文件同样按校验不符处理，不当成没收完留着续传。校验不符时删掉安装包（这时已没有 `.part`），下一次不带 Range 从头下。
- 只有这一次尝试本身失败时，`.part` 才留着供下一次续传：卡住被中断；连接出错（包括按长度或分块收时没收完连接就断了）；地址或跳转目标不被允许；应答是 HTTP 错误状态码（如 403、404、5xx）；应答格式有误（206 范围对不上的除外，见上一条）；以及上面带 Range 却收到长度不对的 200。
- 最后一次尝试失败时，如果 `.part` 已经有清单大小那么多字节（例如整个文件收完了对方却迟迟不结束，被当成卡住中断），不放弃，照样改名并校验，通过就照常安装。
- 用户取消（任何阶段）、4 次都失败、文件出错（删不掉、打不开、写不进、改不了名）、校验不符、正文超过清单大小时，都删掉 `.part`；下载进行中程序退出时也删掉。成功改名后就没有 `.part` 了；之后更新器脚本缺失或启动失败时，删掉的是安装包。开始一次新的下载时，先删掉以前留下的 `.part` 和安装包；删不掉（被别的程序占着）时不开始下载，提示「无法保存更新文件。」。

SHA-256 不是发布者签名，但可以发现 CDN/网络传输损坏。生产环境还应对 `QQCom-plus.exe` 做 Windows Authenticode 签名；如果未来接入独立 CDN 或公开分发，再增加清单签名字段，不改变上述基本流程。

## 更新流程

主程序不能覆盖正在运行的自身，因此更新动作由随发布包提供的 `qqcom-plus-updater.ps1` 完成。以后需要降低 PowerShell 依赖时，可以把它替换为同样参数的 Qt console updater，主程序协议不变：

```text
powershell.exe -File qqcom-plus-updater.ps1 \
  -ProcessId <qqcom-plus-pid> \
  -Package <zip-path> \
  -InstallDir <program-dir> \
  -Restart <qqcom-plus-exe>
```

更新器执行以下步骤：

1. 等待 `-ProcessId` 指定的主程序退出，最多等待固定时间；超时则终止更新并记录原因。
2. 创建唯一 staging 目录并解压 zip。
3. 确认 staging 内存在 `QQCom-plus.exe`，再把 staging 文件直接复制到安装目录并覆盖同名文件。
4. 保留 `%LOCALAPPDATA%\QQCom-plus\QQCom-plus` 下的用户配置、日志和导出文件，不从 zip 删除这些目录。
5. 把结果追加到 `%TEMP%\QQCom-plus-update\update.log`，启动新的 QQCom-plus，更新器退出。失败时保留这份日志和下载包，不回滚已经覆盖的文件。

覆盖时只处理发布包中的文件，不执行 zip 内脚本，也不删除安装目录里包中没有的文件。更新记录改过名：2.1.0 及更早的包把它叫 `固件更新记录.md`，之后叫 `更新记录.md`，升级后两份会并存。旧名字那份由新程序清理：正常启动时（快照和延迟探针除外），程序目录里已有 `更新记录.md`、`固件更新记录.md` 的开头又是本程序更新记录的标题（`# QQCom-plus-`）时，删掉后者并在 `update.log` 记一行 `legacy notes removed`；只有旧名字那份、或同名文件是别的内容时不动，删不掉（只读、被占用）就留到下次启动再试。安装目录建议使用用户可写的 `%LOCALAPPDATA%\Programs\QQCom-plus`，这样普通用户可以完成升级；如果采用 `Program Files`，更新器需要管理员权限或单独安装器。

### 更新日志格式

主程序和更新器共用 `update.log`，每行是 `<时间戳> <内容>`。时间戳都是带 UTC 偏移的 ISO 8601：主程序写到毫秒，例如 `2026-11-25T10:20:30.123+08:00`（零偏移写作 `Z`）；更新器写 7 位小数，偏移总写成 `±hh:mm`。两边的小数位数和零偏移写法不同，行按写入顺序追加，不要把时间戳当字符串排序，按时刻比较才能把两个来源的行排到一起。除原有的检查、测速、下载、重试行以外，还记录以下内容：

- 确认方式，每次检查发现新版本时记一次（同一版本再次被检查到会再记）：`offer <版本> accepted automatically`（自动接受）、`offer <版本> confirmed by user`（用户点了确认）、`offer <版本> declined by user`（用户拒绝，不会开始下载）。
- 代理方式：选「不使用代理」或「自定义代理」时，每次检查和「一键测速」开始时记 `proxy mode none` 或 `proxy mode custom <http|socks5> <地址>:<端口>`；自定义代理缺地址或端口时记 `proxy mode custom without host or port, request not sent`。使用系统代理时不记这一行，而是每次查询系统代理记 `proxy <地址> -> <结果>`。
- 校验结果：`package verify size expected <字节> actual <字节> sha256 expected <hex> actual <hex>`，写在 `package ok` 或 `package size or SHA-256 mismatch` 之前，可直接比对期望值与实际值。
- 安装包下载：跟随的跳转记 `redirect <地址>`，最终应答记 `response HTTP <码> <地址>`；只记最终应答的状态码，跳转途中的 3xx 不单独记。应答格式有误（状态行、头部、正文的收法或 206 的范围不合格）时没有 `response HTTP` 这一行，收到了状态码的话写在失败行 `package HTTP <码> …` 里。一次尝试失败记 `package <错误>`，已经收到最终应答时写成 `package HTTP <码> <错误>`。错误文字是英文，例如 `redirect to a disallowed URL`（跳转目标不被允许）、`body larger than the manifest size`（正文超过清单大小）、`connection closed before the body was complete`（正文没收全连接就断了）、`content range total is not the manifest size`（续传应答的总长不是清单大小）、`content length is not the manifest size`（续传请求收到的 200 长度不是清单大小）、`aborted`（被中断）。重试行写作 `retry N/4 after <原因> received <字节>`，原因为 `stall`、`error`、`mismatch`（大小或 SHA-256 不符）或 `disallowed URL`（地址或跳转目标不被允许）。
- 断点续传：这次尝试带 Range 时，紧跟在 `download attempt` 那一行后面记 `download resume from <N>`。服务器忽略 Range、回了整份时记 `download resume refused (HTTP <码>), restarting from 0`（码是 200），`.part` 清空后从头收。范围对不上或应答 416 时，在这一次的失败行之后记 `download resume mismatch, restarting from 0`，这时 `.part` 已删，下一次从头下。
- 字节数：`progress`、`watch`、`stall abort`、`retry … received`、`download canceled received` 和 `download body received` 里的字节数都是整个文件的累计数，含 `.part` 里前几次已收的部分；续传被拒、从头重收时从 0 重新计。`retry … received` 是这一次结束时的累计数。
- 下载彻底放弃时，每次都在给用户的失败提示之前记 `download failed after <次数> attempts (<原因>)`。次数是已经开始的尝试数；4 次都失败时，原因取最后一次的 `stall`、`error`、`mismatch` 或 `disallowed URL`。因文件出错放弃时原因是 `write failed`，这时前一行先记出错的原因 `package file <open|write|rename|remove> failed: <错误>`（错误文字来自 Qt 和 Windows，可能是中文），例如：

  ```text
  package file write failed: <错误>
  download failed after 2 attempts (write failed)
  ```

  开始下载时删不掉旧文件记作 `remove failed`，次数是 0；建不了下载目录记作 `open failed: cannot create the folder <目录>`，次数同样是 0。
- 检查以「检查更新失败」结束时记 `check failed`，写在说明具体原因的那一行之后。
- 判为卡住（见上文安装包下载一段）而中断的下载记为 `stall abort ...`，随后的失败行前面加 `stalled `（例如 `stalled package HTTP 200 aborted`），重试原因为 `retry N/4 after stall`（不是 `error`）。

### 从 QQCom 迁移

QQCom-plus 使用独立的程序名、配置目录和 CLI 实例标识，可以与原 QQCom 同时安装。首次启动且新配置不存在时，把 `%LOCALAPPDATA%\QQCom\QQCom\preferences.ini` 复制为 QQCom-plus 的配置，原文件保留不动。原 QQCom 客户端读取的是原仓库的清单，不会自动升级为 QQCom-plus，需要从 GitHub Release 手动下载安装。

## 发布流程

发布前先清理 `docs/`：删掉已经过时的说明，把还在用的文档改成和当前程序一致。版本记录仍写仓库根目录的 `更新记录.md`，不在 `docs/` 另写一份。

最终交付按根目录 [AGENTS.md](../AGENTS.md) 执行；需要本地留档时直接平铺在 `build/releases/`：

```text
build/releases/
  QQCom-plus-<version>-win64.zip
  更新记录.md
```

构建运行目录、暂存目录和 `manifest.json` 放在其他 `build/` 子目录。用户在交付目录修订更新记录后，先同步回根目录源文件，再打包。

发布校验报告、线上清单/Release 快照及测试日志统一保存到 `build/release-verification/<version>/`，测试截图放在其中的 `screenshots/`。确认线上与最终 ZIP 一致后，可删除重复下载包、打包暂存和旧版本运行库；清理前检查正在运行的 QQCom-plus 程序路径。

1. 版本号直接改 `version/version.h` 里的主/次/修订号，构建只刷新时间戳。本版更新记录标题用 `# QQCom-plus-<version>-win64`，最新记录置顶，保留原有历史标题和 `1.内容`、条目间空行的格式。
2. 使用固定 Qt Kit 构建 Release，并运行 core、update、UI 测试（命令见 [开发与验证](DEVELOPMENT.md)）。检查工作区并 `git fetch origin master` 核对分支差异，提交源码、规则、文档和更新记录，创建并推送 `v<version>` 标签及 `master`。不提交构建产物，不强制推送，不移动已有发布标签。
3. 推送标签后，GitHub Actions 构建 Release 并运行核心、升级和 UI 测试，整理仅含运行文件的目录（程序、Qt/MSVC 运行库、插件、更新器及 CLI 入口和说明），用 `scripts/package_release.ps1` 打包并校验，再创建同名 Release `QQCom-plus-<version>-win64` 并上传 ZIP。包内的 `更新记录.md` 就是根目录这一份，Release 说明取其中本版一节。工作流失败时不生成 Release；修复后发新的修订版本，不移动标签。工作流细节见 [开发与验证](DEVELOPMENT.md#github-actions-自动构建与发布)。
4. 从 Release 附件链接重新下载 ZIP，检查完整性，核对大小和 SHA-256 与 Release 说明一致；需要本地留档时把 ZIP 和 `更新记录.md` 复制到 `build/releases/`。清单数据以验证后的线上附件为准。
5. 在干净机器安装旧版本，验证清单检查、下载、文件覆盖、配置保留和重新启动。
6. 将实际附件的版本、Release 日期、HTTPS 下载地址、字节数、SHA-256 和说明页地址写入 `ota/stable.json`，提交并推送到 `origin/master`；灰度时先使用 `beta` 通道，验证后再切到 `stable`。源码及稳定清单可以分次提交，已发布标签仍指向原构建源码。
7. 推送后核对远端分支提交和标签，读取客户端使用的 GitHub Contents API，确认 `ota/stable.json` 的产品名、版本、链接、大小和哈希已更新。生成包和本地提交本身不代表线上发布完成。

远端固定为 `origin`（`https://github.com/hyb-oyqq/QQCom-plus.git`），发布分支为 `master`。源码推送、Release 附件和稳定清单分别验收：前者供代码同步，附件供下载，稳定清单决定客户端是否提示升级。

当前 Windows Widgets 版默认不部署软件 OpenGL 和 D3D/DXC 编译器。`windeployqt` 不清理旧文件，打包脚本会另行排除输入根目录残留的 `opengl32sw.dll`、`d3dcompiler_47.dll`、`dxcompiler.dll`、`dxil.dll`。不会删除用户安装目录中的旧文件。若改用 GPU 渲染或需要完整图形运行库，须在 `deploy_qt_windows.ps1` 和 `package_release.ps1` 两步都加 `-IncludeGraphicsRuntime`，并验收实际依赖。打包目录不得包含编译中间产物，输出目录不能等于或位于输入目录内。

本地打包和校验（排查问题或离线留档时使用，正式附件由工作流生成）：

```powershell
# 先把完整运行文件整理到 build/release-runtime/<version>，不含编译中间产物。
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/package_release.ps1 `
  -BinaryDir build/release-runtime/<version> `
  -Version <version> `
  -BaseUrl https://github.com/hyb-oyqq/QQCom-plus/releases/download/v<version>

powershell -NoProfile -ExecutionPolicy Bypass -File scripts/validate_ota_manifest.ps1 `
  -ManifestPath build/ota/manifest.json `
  -PackagePath build/ota/QQCom-plus-<version>-win64.zip

New-Item -ItemType Directory -Force -Path build/releases | Out-Null
Copy-Item -LiteralPath build/ota/QQCom-plus-<version>-win64.zip, build/ota/更新记录.md -Destination build/releases

powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test_ota.ps1

# 用当前 Release 跑真实检查、下载、覆盖和重启。不访问 GitHub，也不改用户配置。
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/local_update_test.ps1 `
  -BinaryDir build/release-runtime/<version>
```

## 尚未实现

尚未实现的是代码签名、清单签名和错误日志上传。更新仍由用户确认，不做后台静默强制升级。错误日志不上传用户通信数据。
