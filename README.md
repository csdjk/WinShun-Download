# Win顺下载管理

[下载插件 1.9.4](https://github.com/csdjk/WinShun-Download/releases/download/v1.9.4/csdjk.download-1.9.4.wsplugin) · [浏览器扩展 1.3.1](https://github.com/csdjk/WinShun-Download/releases/download/v1.9.4/WinShun-Download-Browser-1.3.1.zip) · [更新说明](https://github.com/csdjk/WinShun-Download/releases/tag/v1.9.4) · [所有版本](https://github.com/csdjk/WinShun-Download/releases)

`csdjk.download` 是由 [csdjk](https://github.com/csdjk) 维护的 Win顺社区原生插件。支持下载公开 GitHub 文件夹、多任务排队、分段下载、断点续传、独立代理和按域名分流。可选的浏览器扩展支持接管下载和查找当前页面的视频。

WinShun Downloads is a community plugin for Windows x64. Paste a public GitHub folder URL into WinShun, select **Download GitHub folder** and press Enter. You can also type `dm` followed by a space and the URL. Files keep their subfolders. A GitHub folder appears as one grouped task; open Details to view, pause, resume or retry individual files. Completed files can be opened directly from the popup or download history, or revealed in File Explorer.

在 Win顺 里输入 `dm ` 或 `下载 `，按回车打开任务窗口。也可以直接输入 `dm https://example.org/archive.zip`，把示例换成你的文件直链，按回车开始下载。输入时不会联网。

## 下载 GitHub 文件夹

复制公开仓库的文件夹地址，粘贴到 Win顺 搜索框，选中「下载 GitHub 文件夹」并按回车。也可以在「下载管理」里粘贴链接、选好保存位置，点「开始下载」，或直接输入下面的命令。

```text
dm https://github.com/zeroruka/GI-Assets/tree/main/Models/Characters/Ganyu
```

插件会在保存位置创建 `Ganyu` 文件夹，保留 `Default`、`Yu` 和它们的子目录。只下载所选目录中的普通文件，跳过符号链接和子模块。只要一个文件时，把 GitHub 的 `/blob/` 文件地址粘贴到 `dm ` 后面即可。

从 1.9.4 起，一个 GitHub 文件夹在 `dm`、下载任务和浮窗中各占一行。选中目录按回车或点击「详情」，可按文件名或子目录查找文件，查看进度，单独暂停、继续或重试。也可以整组暂停、继续和取消。取消时保留已下载好的文件。整组完成后，下载历史只显示一条目录记录。

每次最多添加 1000 个文件。遇到 GitHub 接口限流或仓库清单被截断，插件会改为逐个读取公开目录，最多读取 1000 个目录。清单不完整或下载列表空间不足时，这一批不会开始下载。可以改选较小的子目录，或先清理已完成的记录。

公开仓库无需令牌。开始下载后，插件向 `api.github.com` 请求仓库文件清单，必要时向 `github.com` 请求目录及子目录的清单，文件从 `raw.githubusercontent.com` 下载。可在插件设置中填写 GitHub 访问令牌提高接口限额。令牌只发往 `api.github.com`，不会写入任务记录。

## 安装和使用

需要 Windows x64 和 Win顺 0.89.0 或更高版本，宿主需提供 Qt 6.12.0 Core、Network。下载 `.wsplugin` 后，在 Win顺 的「设置 → 插件 → 添加插件」选择安装包，核对来源和权限后确认。社区原生插件未经官方代码审核，会以当前用户权限运行。

如果已安装试用版 `winshun.download`，请先完成原有任务，再停用试用版和对应扩展。两版使用独立数据目录，下载记录、未完成任务和代理配置不会自动迁移。

- **新建任务**　窗口内可选保存位置，或在插件设置里改默认位置。默认使用 Windows 的「下载」文件夹。同名文件自动加序号。
- **任务栏托盘**　开始下载后，单击右下角的蓝色下载图标可收起或显示浮窗。找不到图标时，点任务栏的「∧」展开隐藏图标。悬停可查看任务数、总进度和速度，大小未知时显示已下载的数据量。右键可打开「下载管理」「下载历史」，也能全部暂停或继续。这批任务结束后，图标自动消失。
- **查看进度**　右下角浮窗一次最多显示 3 个任务。用滚轮或拖动右侧滚动条查看更多任务。点「收起」后下载会在后台继续。也可以输入 `dm` 打开「下载管理」，点「显示浮窗」。任务完成后短暂保留，列表空了浮窗会自动收起。
- **管理下载**　每个文件都可以单独暂停和继续，排队时也可以暂停。点「取消」再点「确认取消」会停止该任务并移除临时文件。「全部暂停」和「全部继续」对浮窗列表中的任务生效，包括滚动后才能看到的任务。
- **查找文件**　在浮窗或 `dm` 任务窗口点「下载历史」，输入文件名筛选已完成的下载。下载完成后的浮窗和下载历史均可点「打开文件」，使用系统默认程序打开；「打开所在目录」仍可在资源管理器中选中文件。不会自动打开下载文件。
- **控制队列**　默认同时下载两个文件，可设为 1–4 个。每个文件的连接上限可选 1、2、4、8、16、32，默认 32。浮窗的「连接」显示当前请求数。关闭窗口后继续下载。
- **键盘操作**　在 `dm ` 的搜索结果里选择任务，按回车暂停、继续、重试或打开已下载文件。Win顺 退出后，未完成任务会在下次启动时显示为暂停，点「全部继续」可恢复。
- **清理记录**　下载列表最多容纳 2000 条任务。清除完成记录会保留下载的文件。在任务窗口移除未完成任务时，先暂停，再确认删除该任务的临时文件。卸载前建议先处理未完成任务。

## 网络代理

打开 `dm`，点「网络代理」。默认跟随系统。要让下载走独立代理，选择「使用代理」，选 HTTP 或 SOCKS5，填写代理地址和端口。需要认证时再填用户名和密码。密码随配置保存在当前 Windows 账户加密的 `proxy.dat` 中。

- 仅让部分网站走代理时，默认选「直接连接」，在「使用代理的域名」填 `github.com, *.githubusercontent.com`。仅让部分网站直连时，默认选「使用代理」，在「直连域名」填 `*.aliyuncs.com`。
- 多个域名用逗号或空格分隔。`*.example.com` 匹配各级子域名，根域名需单独填写。完整域名优先，其次匹配最长的通配后缀。跳转到新网址时重新匹配。
- 在「测试网址」填入要检查的 HTTP(S) 链接，留空时访问 `https://example.com/`。点「测试连接」可查看最终连接方式及响应时间。点「保存」后，新建或继续下载的任务使用新设置。
- 规则只用于下载管理。浏览器发起的原始请求仍按浏览器设置连接。插件无法接管时由浏览器按原设置继续下载。

## 首次连接浏览器

1. 在 Win顺 启用「连接浏览器」。在下载任务窗口点「连接浏览器 → 复制扩展目录」。也可从 Release 下载浏览器扩展 ZIP，解压到固定位置。
2. 用 Chrome、Edge 或 Ego 打开 `chrome://extensions/`（Edge 可用 `edge://extensions/`），打开开发者模式，点「加载已解压的扩展程序」，选择包含 `manifest.json` 的目录。扩展需要 Chromium 120 或更高版本。
3. 点扩展图标，显示「已连接 Win顺」后即可使用。自动接管和视频嗅探默认开启，可分别关闭。更新扩展文件后，请在扩展管理页点「重新加载」。

**断开与重连** 在扩展面板点连接状态 →「断开此浏览器」后不会自动重连，点「重新连接」恢复。只想手动下载时，在插件设置关闭「连接浏览器」。

### 自动接管下载

扩展会检查新的 HTTP(S) 文件下载。Win顺 在线时才尝试暂停原任务，用独立请求检查地址、响应类型及已知长度。插件保存任务并确认后，扩展会取消浏览器副本并移除对应的取消记录。在 Win顺 输入 `dm ` 查看下载进度和历史。文件存在插件设置的默认目录。未连接、探测超时、返回登录页或拒绝入队时，浏览器保留原任务或尝试恢复。接管后遇到下载错误，请在 Win顺 中重试。

已完成的小文件、已暂停或有风险的下载、无痕窗口、其他扩展创建的下载、检测到的表单提交和 `blob:`、`data:` 链接不接管。一次性链接或需要站点登录的下载，建议先在扩展关闭「自动接管下载」。

### 视频嗅探

打开「视频嗅探」，播放视频，点击扩展查看当前标签页的资源。网络响应按链接去重，角标显示捕获数量。打开面板时还会检查播放器里的直链、分辨率。没看到时请确认扩展有该站点的访问权限，刷新并重新播放。

- MP4、WebM 等直链点「下载」即可提交给 Win顺。未连接 Win顺 或站点拒绝独立访问时，可试「浏览器保存」。
- HLS（M3U8）和 DASH（MPD）显示为流媒体清单，可复制地址。暂不合并分片、录制直播、下载仅存在于网页内存中的视频或处理 DRM。请只下载有权保存的内容。
- 关闭嗅探会清空当前会话的媒体记录，不影响已提交的下载。「清空列表」只清当前页面，继续播放或重新打开面板时可再次发现资源。

## 续传和故障处理

手动任务支持 HTTP 和 HTTPS 文件直链以及 GitHub 公开目录和文件链接。需要登录的链接可能返回登录页。请只下载你信任的内容，带访问令牌的链接建议在任务窗口内粘贴，避免进入搜索历史。连接失败时确认插件已开启、端口 41688 没被其他程序占用，点「连接浏览器」重试。

支持字节范围且提供强 ETag 或 Last-Modified 的服务器可分段下载。小文件会减少连接数。续传会核对文件版本、长度及每段范围。文件版本变化、服务器忽略 Range 或无法确认版本时，从头以新内容下载。没有文件长度时只显示已收字节和速度。

分段下载从最多 4 条连接开始，提速明显时逐步增加。速度趋稳或服务器返回限流响应时会降低并发。空闲连接可以接手其他分段的后半部分。连接持续明显偏慢或停滞时，插件会尝试从该段已写入的位置重连。若站点限制连接数，可在插件设置里调低上限。

网络中断或部分临时 HTTP 错误会自动重试两次。遇到 403 或 404 请检查链接是否已过期，换新链接时移除旧任务后再添加。磁盘写入失败时检查目录权限和剩余空间。插件不会自动运行下载文件。

## 权限和数据

- `network` 用于访问你提交的链接及其重定向地址。`ui` 使用 Win顺 的原生窗口，`notifications` 用于完成或失败提醒。
- `files:read`、`files:write` 用于检查任务临时文件并写入目标目录。`winshun:open` 用于打开下载文件所在目录及定位随包的扩展目录。
- `system:settings` 仅在当前用户的 Chrome 和 Edge NativeMessagingHosts 下登记 `com.csdjk.winshun.download`，不设置强制安装策略。关闭浏览器连接或正常退出时撤销自己的登记。
- `nativeMessaging` 让浏览器启动 WinShunBrowser.exe。只接受指定扩展 ID 的连接请求。随机会话密钥通过 Windows 同一登录会话的受保护内存传递，不写入配置文件或剪贴板。
- `network:listen` 仅监听 `127.0.0.1:41688`。请求与回执采用 AES-256-GCM 加密并校验。关闭「连接浏览器」会停止监听。
- 扩展使用 `downloads`、`alarms` 管理接管和异常恢复，使用 HTTP(S) 站点访问权限和 `webRequest` 检查媒体响应，使用 `webNavigation` 在标签页切换到新页面时清理旧视频列表，使用 `activeTab`、`scripting` 在打开面板时读取视频元素。使用 `storage` 在本机保存开关和待恢复任务标识，媒体地址仅在会话中按标签页保留，最多各 40 条。不会将浏览器 Cookie、请求头或表单内容交给 Win顺。
- 任务记录保存在 `WS_DATA_DIR/downloads.dat`，使用 Windows 当前账户的 DPAPI 加密。完成后不再保存链接。临时文件为目标目录内的 `.winshun-<任务 ID>.part`，请勿编辑或移动。

## 源码、构建和验证

下载管理 1.9.4 对应源码标签 [v1.9.4](https://github.com/csdjk/WinShun-Download/tree/v1.9.4)，内含浏览器扩展 1.3.1。采用 MIT 许可证，详见 [LICENSE](LICENSE) 和 [第三方组件说明](THIRD-PARTY.md)。

准备 Windows x64、Visual Studio 2022 的 C++ 桌面开发工具及 Windows SDK、CMake 3.22+、Qt 6.12.0 MSVC 2022 x64（含 Network、Test 与 Schannel）和 Node.js 22.7+。在 x64 Developer PowerShell 中运行，将第一行改为本机的 Qt 安装目录。

```powershell
$qt = "C:/Qt/6.12.0/msvc2022_64"
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$qt" -DBUILD_TESTING=ON
if ($LASTEXITCODE) { throw "Configure failed" }
cmake --build build --target tst_downloadplugin tst_github
if ($LASTEXITCODE) { throw "Build failed" }
ctest --test-dir build -R "^download_(plugin|connect|github)$" --output-on-failure
if ($LASTEXITCODE) { throw "Tests failed" }
cmake --build build --target pack
Get-FileHash dist/* -Algorithm SHA256
```

测试会开启本地 HTTP 服务、创建临时下载文件、显示测试浮窗并短暂注册浏览器连接程序。请在独立的 Windows 测试账户中运行，确保端口 41688 空闲。构建输出位于 `dist/`，其中 `.wsplugin` 包含插件和浏览器扩展，单独的 ZIP 仅包含浏览器扩展。
