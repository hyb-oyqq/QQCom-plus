# QQCom-plus 项目规则

## 工程与文档

- 所有编译、运行暂存、日志和截图放在 `build/` 下，不在源码根目录运行 qmake 或创建 `debug/`、`release/`。
- `build/release/release/` 是主程序构建输出，`build/release-runtime/<version>/` 是打包输入，`build/releases/` 是最终交付，`build/release-verification/<version>/` 保存发布校验与测试记录。旧探针、对照源码和重复运行库验证结束后删除；清理前检查运行进程，保留正在使用的程序目录。
- README 作为入口；架构、使用约定、开发与贡献、CLI、OTA 分别维护在 `docs/` 对应文档中。有效结论合并进现行文档，不另留一次性审查报告、重复发布规则或过时的 AI 工具规则。发布包使用的 `AI_ACCESS.md` 保留为独立接入速查。

## CLI 接入与实例恢复

- 首次接入使用用户提供的程序入口和 instance ID，读取 `describe` 和 `state --instance <ID> --no-start`，记住程序路径、A/B 端点类型及设备参数，后续操作显式指定已确认的实例。
- 窗口关闭、重启或返回 `no_instance` 时，先通过同一入口执行 `instances`，不带旧的 `--instance` 筛选；用 `state --instance <候选 ID> --no-start` 只读查询候选窗口，按程序路径、端点类型和设备参数与已知目标及任务要求核对。能够唯一确认目标时，自动更新 instance ID 并继续；不能仅凭只有一个在线实例就认定是原目标。
- 没有在线实例时，先检查 QQCom 进程及 `describe` 返回的发现目录，仍未找到时请用户打开目标窗口。只有无法唯一确认目标时才请用户选择窗口，必要时从目标窗口重新复制说明，不能把重新复制作为 `no_instance` 的默认处理。
- 重新确认目标前仅执行发现和只读查询。发送或其他写操作超时后，先检查状态与历史记录，再决定是否重试。

## 发布交付

以下规则来自用户于 2026-11-06 手工整理的 `build/releases`，后续发布沿用。包内与交付目录的更新记录自 2026-12-15 起统一叫 `更新记录.md`，与仓库根目录的源文件同名；2.1.0 及更早的包里它叫 `固件更新记录.md`（那是别的项目的叫法），核对旧包时按旧名找。

- 最终交付文件直接平铺在仓库根目录下的 `build/releases/`：`QQCom-plus-<version>-win64.zip` 和 `更新记录.md`，例如 `QQCom-plus-1.2.4-win64.zip`。改名 QQCom-plus 之前的版本沿用 `QQCom-<version>-win64.zip`。不再套版本号子目录。
- `build/releases/` 只放最终交付文件。解压后的程序目录、打包暂存目录、`manifest.json`、测试日志、截图和编译中间产物放在其他 `build/` 子目录。打包脚本可先输出到 `build/ota/`，验证后只把 ZIP 和更新记录复制到 `build/releases/`。
- 更新记录最新一节的一级标题与 ZIP 文件名去掉 `.zip` 后一致：`# QQCom-plus-<version>-win64`，例如 `# QQCom-plus-1.2.4-win64`。不再使用 `# V<version>（日期）` 形式。
- 最新版本记录放在文首，保留完整历史。条目沿用 `1.内容`、`2.内容` 的格式，条目之间空一行；既有历史标题保持原样。
- 仓库根目录的 `更新记录.md` 是打包来源。用户在交付目录修订的更新记录优先，先把修订同步到源文件，再进行后续打包，避免旧内容覆盖用户定稿。
- 生成 ZIP 时，包内根目录的 `更新记录.md` 与交付目录外置记录使用同一份定稿。ZIP 根目录直接包含 `QQCom-plus.exe`、Qt/MSVC 运行库、插件目录、更新器和 CLI 入口及说明，不套一层程序目录，不包含 obj/moc 等构建文件。
- ZIP 校验通过后记录大小和 SHA-256。线上发布按 `docs/OTA.md` 执行，附件上传并验证后再更新稳定清单。

## 推送与线上发布

- 本项目远端为 `origin`（`https://github.com/hyb-oyqq/QQCom-plus.git`），发布分支为 `master`。推送前检查工作区、拉取远端引用并核对分支差异，保留用户已有修改；不强制推送。项目已与 Gitee 原仓库脱离，不再向 Gitee 推送、发布或读取清单。
- 引入原版 QQCom 的新版本时只读拉取，不添加远端，也不把原版标签放进 `refs/tags`：`git fetch --no-tags https://gitee.com/qinjmin/qqcom.git '+refs/heads/master:refs/gitee/master' '+refs/tags/*:refs/gitee/tags/*'`。在独立分支上合并 `refs/gitee/master`；`ota/stable.json`、`version/version.h` 和根目录 `更新记录.md` 保留本项目的内容，原版带来的程序名、更新器名、包名和下载地址换回 QQCom-plus 的，样式表模板有改动时同步 `tests/ui/fixtures/`。合并结果照常构建、测试后再并入 `master`，原版的改动写进本项目下一个版本的更新记录。
- 源码、规则、文档、根目录更新记录及 `ota/stable.json` 入 Git；`build/` 下的 ZIP、运行目录、校验记录和日志不入 Git。
- 新版先完成版本号、更新记录、构建和测试，提交对应源码，创建并推送 `v<version>` 标签。推送标签后 GitHub Actions 自动构建并创建同名 Release（标题与附件为 `QQCom-plus-<version>-win64`），工作流约定见 `docs/DEVELOPMENT.md`。标签固定发布源码；已经存在的发布标签不移动、不重建。后续规则、文档及稳定清单修订提交到 `master`。
- Release 由工作流生成，不手工重复上传。需要为已有标签补发时手动运行工作流并填写标签；同名 Release 已存在时工作流只补传缺少的附件；已发布的附件不覆盖，避免稳定清单里的 SHA-256 失效。
- 以 GitHub Release 的实际附件为准：下载附件核对大小、SHA-256 与 Release 说明一致，并检查 ZIP 完整性及程序和运行库。若附件被用户替换过，先查明定稿，不用旧包或旧清单覆盖。
- `ota/stable.json` 使用实际已发布附件的 HTTPS 下载地址、字节数、SHA-256、版本、Release 日期和说明页地址；不得仅凭本地已打包就切换稳定版。更新验证完成后提交并推送清单，让客户端发现新版本。
- 推送完成后核对远端分支提交、标签和客户端使用的 GitHub Contents API 清单（`https://api.github.com/repos/hyb-oyqq/QQCom-plus/contents/ota/stable.json?ref=master`），确认产品名、版本、链接、大小和哈希均正确。交付时说明源码推送与稳定版发布的实际结果。
