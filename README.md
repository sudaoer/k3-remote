# K3 远程显示器

适用于 SpacemiT K3 Pico-ITX 和 Bianbu 4.0.9 的 labwc Wayland 桌面。板端使用 [K3 VPU 支持的五种编码](https://github.com/spacemit-com/docs-buildroot/blob/main/zh/k3_buildroot/media/mpp/03-VPU.md#12-编码规格4cores1ghz)。Windows 客户端优先使用 FFmpeg D3D11VA 硬解 H.264、H.265 和 VP9，由 D3D11 视频处理器直接将解码纹理转换、缩放到 DXGI 交换链。VP8、MJPEG 或设备不支持硬解时使用 FFmpeg 软件解码、libswscale 和 GDI。

## 使用

板端部署完成后，双击 `client\K3Remote.exe`，选择设备、分辨率、帧率和视频编码，按需勾选 **全屏启动**，点击 **连接**。分辨率和帧率也可直接输入。启动窗口跟随 Windows 应用的深浅色设置。

设备列表读取 `%USERPROFILE%\.ssh\config` 中明确列出的 Host 别名。其他别名可以手动输入。程序通过 Windows OpenSSH 解析板端 IPv4 地址并启停服务，需要先确认主机密钥并配置免交互登录。

连接过程中可点击 **取消**，失败时点击 **查看日志**。成功解码首帧后，程序按设备保存本次参数并进入远程画面。关闭远程画面会停止板端串流服务并退出整个程序。

也可以在项目目录用 PowerShell 7 直接连接。

```powershell
.\run.ps1
```

脚本读取 SSH 配置中 `k3` 的 IPv4 地址，启动临时服务并打开客户端。可用 `-Board 别名` 指定其他 SSH 配置。

用 `-Resolution 宽x高` 和 `-Fps 帧率` 指定串流模式，默认 `1280x720`、30 帧/秒。`-Codec` 可选 `h264`（默认）、`h265`（也可写 `hevc`）、`vp8`、`vp9` 或 `mjpeg`。更换模式或编码时关闭客户端后重新启动。

```powershell
.\run.ps1 -Resolution 1366x768 -Fps 47
.\run.ps1 -Codec vp9 -Resolution 2560x1440 -Fps 144
.\run.ps1 -Codec h265 -Resolution 3840x2160 -Fps 60
.\run.ps1 -Codec vp8 -Resolution 1920x1080 -Fps 60
.\run.ps1 -Codec mjpeg -Test
```

满足以下条件的尺寸和帧率可以自由组合，横屏、竖屏使用相同的限制。

- 宽、高各为 360～4096 的偶数。VP8 的宽和高各自不能超过 2048。
- 单帧像素数介于 640×360 和 4096×2160 之间。
- 帧率为 1～240 的整数，且 `宽 × 高 × 帧率 ≤ 4096 × 2160 × 60`。超过上限时脚本会提示当前尺寸的最高帧率。

这是本项目在 K3 的 PowerVR 合成、VKMS 采集和 VPU 编码链路上采用的范围。帧率是目标值，VKMS 自定义模式的像素时钟取整会影响实际刷新率，尤其是小尺寸、低帧率时。高负载下 GPU 重绘、编码和客户端显示也可能跟不上目标帧率。

窗口内容区默认使用远程分辨率，屏幕工作区放不下时等比例缩小。拖动边框或四角调整大小时，窗口内容区保持远程画面的宽高比。右键单击标题栏，选择 **恢复原始大小**，即可按启动时的规则调整窗口并在当前屏幕居中。

点击窗口的最大化按钮，或将窗口拖到屏幕顶端触发 Windows 最大化，即可进入无边框全屏。按 **Ctrl+Alt+F11** 也可在全屏和窗口模式之间切换。退出全屏时恢复之前的窗口位置和大小。全屏时画面保持宽高比，空白区域填充黑边。

全屏连接栏默认固定在顶部，右侧可最小化、还原窗口或关闭连接。拖动设备名可左右移动连接栏，向下拖动可切回窗口模式。点击左侧图钉取消固定后，移开鼠标会自动隐藏连接栏。将鼠标移到连接栏原位置的屏幕顶边即可唤出，捕获键鼠时移到对应的画面上沿会释放键鼠。

点击画面后，客户端捕获键鼠并将指针限制在画面内。按 **Ctrl+Alt** 释放键鼠，连接保持打开。切换全屏或切换到其他窗口也会释放键鼠，再次点击画面即可继续控制。

H.264、H.265、VP8 和 VP9 使用受限可变码率（CVBR）。默认局域网模式的目标码率以 1920×1080、60 帧/秒的 20 Mbps 为基准，按像素数和帧率计算，码率上限为目标的两倍。例如默认模式为 8/16 Mbps，3840×2160、60 帧/秒为 80/160 Mbps。H.264 和 H.265 的 QP 范围为 22～51，VP8 和 VP9 使用编码器默认量化范围。MJPEG 逐帧编码为独立的 JPEG 图像，使用硬件默认质量，带宽随画面内容变化，可能显著高于其他编码。

客户端连接后，板端直接采集 VKMS 显示器 `Virtual-1`。未登录时显示 SDDM 登录界面。已登录时，虚拟屏扩展当前桌面，可以在屏幕之间移动窗口。关闭客户端后，输入设备和串流服务停止，虚拟屏保持启用。若脚本被强制结束或网络中断，可在恢复连接后手动停止服务。

```powershell
ssh k3 'sudo systemctl stop k3-remote'
```

**仅在可信网络使用。** SSH 负责部署和启停。默认使用指定 IPv4 地址的 TCP 5733，启用视频纠错时还使用 UDP 5733。串流协议仅支持单客户端，自身无身份认证、无加密。能连接此端口的设备可能控制真实桌面，网络上的明文输入可能包含登录密码。不要将端口映射到公网。

## 通过 Tailscale 连接

在两端安装并连接 Tailscale，限制只有可信设备能访问板端 SSH 和 TCP 5733。在 Windows 的 `%USERPROFILE%\.ssh\config` 中为 K3 新增一个别名（例如 `k3-ts`），沿用原登录用户和密钥，`HostName` 填 K3 的 Tailscale 数字 IPv4。先用 `ssh k3-ts` 核实主机密钥和登录权限。程序将同一地址用于板端监听和客户端连接。用 `tailscale ping <板端的 Tailscale IPv4>` 检查直连或中继路径。

在启动窗口勾选**广域网自适应**，或用 PowerShell 7 连接。

```powershell
.\run.ps1 -Board k3-ts -Wan -Resolution 1920x1080 -Fps 60 -Codec h265
.\run.ps1 -Board k3-ts -Wan -Resolution 1920x1080 -Fps 30 -Codec h265 -TargetKbps 2400 -MaxKbps 3000
.\run.ps1 -Board k3-ts -Wan -Udp -Resolution 1920x1080 -Fps 60 -Codec h265
```

广域网模式支持 H.264、H.265、VP8 和 VP9。视频目标码率和上限可分别设置为 128～200000 kbps，0 表示自动。目标值按分辨率和帧率估算，1080p30 为 3000 kbps，1080p60 为 5000 kbps。只填上限时会相应限制自动目标，只填目标时上限默认为目标的 1.5 倍，最高 200000 kbps。上限用于编码器的码率控制，单个关键帧仍可能突发，需为音频和网络封装预留带宽。

广域网模式下，Windows 在解码后经音频连接反向回送该帧的采集时间戳。K3 用同一时钟测量采集到回执的时长，根据相对近期最低值的额外延迟、已确认字节和发送积压调整编码目标及上限。连续拥塞时降低码率，必要时减少提交给 VPU 的帧数，恢复后逐步升至设定目标。虚拟屏的分辨率和刷新率保持不变。超过发送预算时，在编码前跳过采样，已编码帧仍按顺序发送。

默认使用 TCP。Tailscale 直连且发生丢包时，可在广域网模式下勾选 **UDP 视频纠错**，或加 `-Udp`。仅支持 H.264 和 H.265，需同时允许可信客户端访问 UDP 5733。视频增加冗余包，键鼠与音频继续使用两条 TCP 连接。满组额外发送 25% 的校验数据，短组占比更高。带宽紧张或 UDP 不通时，请取消勾选。

广域网临时服务在等待首条连接 20 秒超时、会话断开或连续 12 秒收不到有效解码回执时自行退出，释放按键并恢复音频。关闭窗口后无需再次通过 SSH 停止广域网服务。网络中断后待服务退出，再用原参数连接即可。

广域网图形桌面连续多次采样没有观察到主平面切换时，按约 250 ms 的间隔保留刷新，用于原地修改的内容和音画校时。检测到主平面切换或收到键鼠输入后恢复活动采样。TTY 沿用原有采集节奏。

### 可选的本地光标

默认由 K3 把光标画进视频。若希望广域网下的鼠标移动立即跟手，可在已构建新版本后运行 `.\deploy.ps1 -Board k3-ts -LocalCursor`，保存桌面工作并重新登录 LXQt。此选项仅允许用户桌面使用独立光标平面，SDDM 仍保持软件光标。运行不带 `-LocalCursor` 的部署命令并重新登录即可恢复默认。

当 wlroots 提供独立光标时，板端通过 Wayland 图像复制协议读取图形、热点和位置。捕获键鼠时由 Windows 在本地移动指针，释放后在视频区域内显示板端报告的位置。点击和应用响应仍要经过网络。软件光标、隐藏的指针和 TTY 不额外绘制本地形状。局域网连接会请求合成器把光标画进主平面。与其他采集程序争用光标时，若无法建立软件光标锁，连接可能中断。

独立光标已在 K3 隔离的无头和嵌套 Wayland 会话中验证。当前实际 VKMS 桌面仍使用软件光标，硬件平面能否启用取决于登录后的驱动与合成器状态。

## 声音

连接后，板端在 SSH 用户的 PipeWire 会话中创建虚拟声卡 `k3_remote`，将它设为默认输出，迁移已有播放流并静音其他输出。声音通过 Windows 默认播放设备输出。断开时恢复原来的默认输出、已有播放流的去向和静音状态，卸载虚拟声卡。未启动用户音频服务时只有画面。直接独占 ALSA 硬件、绕过 PipeWire 的程序不受此路由控制。

音频采样率为 48 kHz，双声道。局域网使用 16 位小端 PCM，每包 5 ms，净带宽 1.536 Mbps。广域网使用低延迟 Opus，每包 10 ms，目标 96 kbps，连续全零样本超过 100 ms 后暂停发送，声音恢复时重置编解码状态。

客户端以视频为主时钟。解码后立即请求绘制，成功提交新画面时，用该帧的采集时间戳和本机提交时刻更新音频播放基准。跳过的帧和重复重绘不参与校时。

音频按 WASAPI 队列估算下一个样本的播放时刻。30 帧/秒及以下在视频基准上预留 50 ms，60 帧/秒及以上预留 15 ms，中间按帧周期线性插值。广域网根据收发间隔的变化最多再预留 30 ms，抖动缓解后逐渐收回。音频过早时补静音，过晚时丢弃过期包。

广域网连接期间，如果 Windows 播放设备失效，客户端会继续接收和解码声音，在有新包时最多每秒重试一次默认输出，恢复后按视频时钟跳过过期的音频。

## 切换 Linux 虚拟终端

按 **Ctrl+Alt** 释放键鼠，右键单击窗口标题栏，选择 **切换虚拟终端 → TTY 3**。点击画面后即可使用键盘操作。用同一菜单切回图形界面，SDDM 通常位于 TTY 1，已登录的桌面可能在 TTY 2。可以通过 SSH 运行 `loginctl list-sessions` 查看实际分配。切换会影响板端当前活动终端。

可以在 TTY 已激活时直接连接。板端按内核 fbcon 的原始分辨率编码 TTY 画面。连接期间切回桌面时，板端会向 `Virtual-1` 重新应用本次连接的分辨率和刷新率。Windows 客户端保持窗口大小，按比例缩放并居中显示，宽高比不同时填充黑边。引导程序和固件界面不可见。

## VKMS 内核虚拟显示器

`deploy.ps1` 将板端程序、模块和脚本部署到 `~/k3-remote/`，将两个内核模块和加载脚本安装到 root 管理的 `/usr/local/lib/k3-remote/`，并启用 `k3-vkms.service`。该服务等待 `card2` 就绪，在 SDDM 启动前加载 VKMS 并检查 `card3-Virtual-1`。如果等到首次连接时才加载模块，已经启动的登录界面可能无法识别虚拟屏。

脚本通过当前用户的 `~/.config/labwc/environment.d/90-k3-remote.env` 让 `labwc -S lxqt-session` 先运行登录脚本。远程连接期间，采集进程在 `$XDG_RUNTIME_DIR/k3-remote.mode` 中保存并锁定目标模式。登录脚本先设置 `Virtual-1`，回读确认分辨率和刷新率，再启动系统的 `/usr/bin/lxqt-session`，让桌面按目标尺寸绘制壁纸。

连接期间可以在 K3 的显示器设置中调整 `Virtual-1` 的缩放比例。以 4K、2 倍缩放为例，桌面逻辑尺寸为 1920×1080，视频仍按 3840×2160 编码。鼠标按逻辑布局映射，重新连接时保留当前缩放比例。

未连接时直接启动 LXQt。若显示配置失败或超时，登录脚本会在 `~/.local/state/labwc.log` 中记录错误并继续启动桌面。已登录后建立连接时，由采集进程设置显示模式。

**请勿在有未保存工作时关闭再启用 Virtual-1。** 当前 Bianbu 版本的 wlroots 在此操作中可能触发断言，导致桌面会话退出。

当前板子的 `card1`、`card2` 为 SpacemiT 显示控制器，`card3` 为 VKMS。其他设备需先核对 DRM 编号。部署脚本将以下设置写入 `90-k3-remote.env` 指向的 `labwc.env`，让 labwc 和 Wayland 客户端使用 PowerVR。

```ini
WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card2:/dev/dri/card3
WLR_WL_DRM_DEVICE=/dev/dri/card1
WLR_NO_HARDWARE_CURSORS=1
```

部署脚本同时创建 `/etc/sddm.conf.d/zz-k3-remote.conf`，保留 Bianbu 默认的登录界面环境变量。若同名文件内容与项目配置不符，部署会停止。登录界面配置在下次启动 SDDM 时生效，用户桌面配置在下次登录时生效。

```ini
[General]
GreeterEnvironment=QT_WAYLAND_SHELL_INTEGRATION=xdg-shell, QT_DISABLE_SHADER_DISK_CACHE=1, WLR_LIBINPUT_NO_DEVICES=1, WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card2:/dev/dri/card3, WLR_WL_DRM_DEVICE=/dev/dri/card1, WLR_NO_HARDWARE_CURSORS=1
```

模块仅适用于本机的 Bianbu 内核 `6.18.3-generic #1.0.11.4`。首次部署到相同版本或重新构建时，在项目根目录执行以下命令。

```powershell
.\build.ps1
.\kernel\build.ps1
.\deploy.ps1
# 保存板端工作后重启，等待 SSH 和登录界面就绪
ssh k3 'sudo systemctl reboot'
ssh k3 'systemctl is-active k3-vkms sddm'
.\run.ps1 -Test
```

已有构建产物时，可直接运行 `.\deploy.ps1`。脚本优先使用本地 `out/` 中的板端程序和模块，缺少的文件沿用板端 `~/k3-remote/` 中的版本。更新模块后需重新部署并重启。

运行 `.\uninstall.ps1` 会停止串流、禁用并移除开机服务、删除项目的登录配置和两个安装目录中的项目文件。旧版手工写入 `~/.config/labwc/environment` 的三项显示设置与上文完全一致时，脚本会将这三项恢复为 LXQt 模板的原状。其他用户文件、自定义 SDDM 配置及系统依赖包保留。已加载的模块保留至重启。部署和卸载均支持 `-Board`，不会自动重启板子或 SDDM。

模块构建脚本下载[进迭时空官方内核源码](https://github.com/spacemit-com/linux-6.18/commit/010bb57f2d13304633364d4e99418d64ac502743)与[同版内核头文件包](https://archive.spacemit.com/bianbu4/pool/main/l/linux-riscv-spacemit-generic/)，读取板上内核配置并缓存到 `kernel/cache/`。Docker 校验源码、配置和符号版本表后交叉编译，输出至 `out/`，再将两个模块及加载脚本上传至板端 `~/k3-remote/`。加载外部模块会设置内核的 out-of-tree 标记。

## 工作方式

局域网串流协议为 `K3R4`，广域网 TCP 为 `K3R5`，广域网 UDP 视频为 `K3R6`。升级时运行 `.\build.ps1` 同时更新 Windows 客户端、板端程序和采集脚本。客户端向同一端口依次建立两条 TCP 连接。第一条承载握手、键鼠和 TCP 模式的视频，第二条承载音频和广域网回执。时间戳均为板端单调时钟微秒数，协议整数均为大端。

- 第一条连接的 18 字节握手头依次包含协议标识、宽高（各 16 位）、帧率（8 位）、编码编号（8 位，1～5 依次为 H.264、H.265、VP8、VP9、MJPEG）和 64 位握手时间戳。每个完整编码帧前有 64 位采集时间戳和 32 位字节长度。板端按同一时间戳合并 VP8、VP9 的分片，客户端收齐整帧后直接提交给 libavcodec。
- GPU 呈现使用双缓冲 Flip Discard 交换链，最大排队帧数为 1。队列满时跳过本次呈现，下一次重绘选取最新解码帧。
- `K3R6` 握手头后附 64 位随机数，客户端从 UDP 套接字回送，服务端校验随机数和对端 IPv4 后确定视频目的端口。每个视频数据报含会话随机数、64 位采集时间戳、32 位帧长度、32 位帧号、16 位组号、8 位片号和 8 位关键帧标志。每组最多 8 个 1152 字节的数据片，附加 P、Q 两个校验片，可恢复任意两个缺片。单片组仅附一份副本。客户端最多同时重组三帧，无法恢复时丢弃依赖帧并请求关键帧。
- 第二条连接每包以 64 位首样本时间戳估值和 64 位发送时间戳开头。`K3R4` 随后为 960 字节 PCM，广域网随后为 16 位负载长度和对应的 Opus 数据。Opus 首样本时间戳已扣除编码器预读时长。
- `K3R5` 回执为 64 位采集时间戳，每 50 ms 最多一次。`K3R6` 回执另附 64 位累计有效视频字节数，每 15 ms 最多一次，额外用时间戳 0 请求关键帧。
- 图形会话通过 `wlr-randr --custom-mode` 设置显示模式，并通过 `wlr-randr --json` 获取鼠标映射。默认 `WLR_NO_HARDWARE_CURSORS=1` 让 wlroots 把光标合成到主平面。可选的独立光标消息复用广域网第二条连接，首时间戳和 Opus 长度均为 0，中间 64 位字段为消息字节数。类型 0 隐藏，类型 1 为宽、高、热点 X 和 Y（各 16 位）及预乘 Alpha 的 BGRA 像素，类型 2 为位置 X 和 Y（各有符号 32 位）。
- `k3-drm` 通过 DRM GETFB2 获取 VKMS 主平面，用 PRIME 导出线性 XR24 或 AR24 帧缓冲。它通过 Unix 套接字把 DMA-BUF 描述符交给普通用户进程 `k3-venc`，由 MPP 直接提交给 VPU，CPU 无需复制原始图像。仅 `k3-drm` 获得 CAP_SYS_ADMIN。
- 图形会话与 TTY 共用 DMA-BUF 零拷贝路径。MPP 按每行 `宽 × 4` 字节读取 BGRA，提交帧与提取码流并行，采集时间戳由 VPU 随码流返回。切换终端时保持网络连接，按新尺寸重建编码通道。握手尺寸用于窗口和桌面输入映射，客户端按解码帧的实际尺寸绘制。
- systemd 打开两个 /dev/uinput 文件描述符，交给普通用户运行的板端程序。K3 Remote Keyboard 和 K3 Remote Mouse 通过 Linux 输入子系统进入当前座席。键盘按物理键位映射，鼠标按桌面布局进行绝对定位。物理键鼠和远端共享焦点和指针。

## 构建与部署

Windows 需要 Docker Desktop（Linux 容器）、LLVM-MinGW 的 clang++、OpenSSH 和支持 7z 的 tar.exe。客户端构建脚本首次运行时下载并校验 FFmpeg 9.1 共享开发包，将运行所需的 DLL 复制到 `K3Remote.exe` 同目录。板端需要 Bianbu 自带的 labwc、Python 3、MPP、WirePlumber、PipeWire 工具及其 PulseAudio 兼容服务、 `pulseaudio-utils`。SSH 用户需要能通过 sudo -n 启停临时服务，并在登录界面以 sddm 身份运行采集程序。本次使用的板子已装好依赖。

首次安装按上方 [VKMS 内核虚拟显示器](#vkms-内核虚拟显示器) 中的步骤操作。广域网音频还需要板端 `libopus.so.0`。缺少 `wlr-randr`、`pactl`、`parec` 或 Opus 库时，部署脚本会通过 APT 安装 `wlr-randr`、`pulseaudio-utils` 和 `libopus0`。

构建脚本在本地编译 Windows 客户端，在 Docker 中下载并校验 Bianbu 的 MPP 1.0.1 包，使用 riscv64-linux-gnu-gcc 交叉编译板端程序，并将程序和会话脚本上传到板端 ~/k3-remote/。板端需要对应的 MPP 运行库。测试模式解码首帧后退出。查看板端日志可运行 `ssh k3 'sudo journalctl -u k3-remote -n 80'`。
