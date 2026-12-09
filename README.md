# tspi-usbmon

把 **立创泰山派 RK3566** + **天马 TL060FVXS07/08 6.0" 1080×2160 MIPI 屏** 做成一块
**USB 副屏**：一根 USB 线插到电脑上，Windows 或 Linux 就多出一块支持 5 点触摸的
扩展显示器，板子由这根线供电（建议外加 5V）。

Windows 定制 IDD 驱动用 NVIDIA NVENC 编码 H.265 或 H.264，通过 USB 2.0 High-Speed Bulk 把视频送到板端。RK3566 用 Rockchip MPP 硬解，RGA 旋转和缩放，最后通过 DRM/KMS 送到天马屏。设备也兼容乐鑫 udisp 的逐帧 JPEG 模式，可搭配上游 Windows 签名驱动或 Linux 的 `udisp_drm.ko`。两条路径都支持触摸回传。[协议上游](https://github.com/espressif/esp-iot-solution/tree/master/examples/usb/device/usb_extend_screen)

## v0.1.0 下载与安装

| 下载 | 适用环境与内容 |
| --- | --- |
| [Windows x64 驱动 ZIP](https://github.com/PrismClov/tspi-usbmon/releases/download/v0.1.0/tspi-usbmon-v0.1.0-windows-x64.zip) | 实测版本 **1.2.25.18**，含 INF、CAT、UMDF DLL、测试公钥证书和安装脚本。实测主机为 Windows 11 x64、RTX 4060 Laptop GPU。 |
| [泰山派板端程序 TAR.GZ](https://github.com/PrismClov/tspi-usbmon/releases/download/v0.1.0/tspi-usbmon-v0.1.0-rk3566-buildroot-aarch64.tar.gz) | 从实测板提取的 AArch64 可执行程序、编解码切换工具、配置、启动脚本、看门狗和待机图。适用于已点亮天马屏的 RK3566 Buildroot 系统。 |
| [SHA-256 校验文件](https://github.com/PrismClov/tspi-usbmon/releases/download/v0.1.0/SHA256SUMS.txt) | 在下载目录运行 `Get-FileHash .\*.zip, .\*.tar.gz -Algorithm SHA256`，按文件名与此文件比对。 |

### Windows 驱动

解压 ZIP，在解压目录打开**管理员 PowerShell**。随包驱动使用本地测试签名，安装和加载取决于这台电脑的驱动签名策略。签名证书有效至 **2026-12-23 19:18（UTC+8）**，签名未加时间戳。安装脚本会临时信任随包公钥证书，调用 `pnputil` 后移除本次新增的信任项。

```powershell
Unblock-File .\Install.ps1
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File .\Install.ps1
```

板子连接后，在设备管理器的「显示适配器」里打开 `xfz1986_usb_graphic(demo)`，在「驱动程序」页核对版本 **1.2.25.18**。需要微软签名驱动的电脑可选用上游 JPEG 驱动。[Windows 驱动说明](host/windows/README.md)

### 泰山派板端

实测镜像为 **Buildroot 2018.02-rc3、Linux 4.19.232、AArch64**，系统已有 ADB、DSI 面板、Rockchip USB gadget、DRM、MPP 和 RGA。板端包使用系统的 `libdrm.so.2`、`librockchip_mpp.so.1`、`librga.so.2` 和 glibc，安装前会检查加载依赖。板子需提供 root 权限的 ADB 和可写根文件系统。下列命令在电脑的下载目录执行。

```powershell
adb push tspi-usbmon-v0.1.0-rk3566-buildroot-aarch64.tar.gz /tmp/tspi-v0.1.0.tar.gz
adb shell "mkdir -p /tmp/tspi-v0.1.0 && gzip -dc /tmp/tspi-v0.1.0.tar.gz | tar -xf - -C /tmp/tspi-v0.1.0"
adb shell sh /tmp/tspi-v0.1.0/install.sh --check
adb shell sh /tmp/tspi-v0.1.0/install.sh --install
adb reboot
```

安装程序把已有文件（含 `/etc/tspi-usbmon.conf`）备份到它打印的 `/root/tspi-usbmon-backup.*` 目录。如果镜像带有 `/usr/bin/usbdevice` 热插拔脚本，安装程序会为它加上副屏接管判断，保留原有逻辑。重启后等 USB 副屏重新出现，运行 `adb shell tspi-video-codec status`，默认产品名含 `_Hevc20_`。可用 `adb shell tspi-video-codec h264` 切到 H.264，或用 `adb shell tspi-video-codec h265 20` 恢复 H.265 QP20。切换时 USB 会短暂重连。

### 四叶草开机动画（Buildroot）

四片叶子依次展开，横屏 2160×1080、30 fps，片长 3 秒。泰山派实机重启时，90 帧全部上屏，从开始解码到最后一帧显示共 3.024 秒，随后切回 H.265 副屏。板端沿用副屏的 MPP 硬解、RGA 旋转和 DRM 翻页路径。[预览动画](assets/boot-clover.webp) · [下载完整 MP4](assets/boot-clover.mp4?raw=1)

从源码安装时，在已配置 RK3566 交叉工具链及 MPP、RGA 头文件和库的环境执行 `make WITH_MPP=1 WITH_RGA=1 boot-player`。将 `build/tspi-boot-player` 安装到板端 `/usr/bin/`，将 `assets/boot-clover.h264` 安装到 `/usr/share/tspi-usbmon/`。将 `deploy/1080p60/` 下的 `S22tspi-boot` 与配套的 `S51usbdisplay` 以 0755 权限安装到 `/etc/init.d/`。替换前可把原启动脚本备份到 `/root/`。Buildroot 会执行 `/etc/init.d/S??*`，备份脚本也会匹配这个模式。

动画在后台播放一次，末帧保持到副屏服务接管显示。播放帧数和耗时记录在 `/run/tspi-boot-clover/play.log`。在电脑上运行 `python scripts/make-boot-clover.py --preview clover.mp4` 可同时生成板端码流和普通 MP4。[生成动画的源码](scripts/make-boot-clover.py)

## 特性

* 横放原生 2160×1080，面板实测约 59.416 Hz，支持 H.265、H.264 和 JPEG
* 设备端旋转（0/90/180/270）+ 等比缩放/黑边，适配横竖摆放
* 5 点电容触摸反向转发（HID digitizer，含 Windows 需要的 Feature Report 2）
* 无主机时显示待机图，插线自动切换
* Windows 可用定制 NVENC 驱动，JPEG 模式兼容 ESP32-P4 官方 IDD 和开源 Linux DRM 驱动
* 配置化：分辨率、旋转、帧率、JPEG 质量、背光、连接器都可调

~~~text
Windows NVENC (H.265/H.264) ─┐
Windows / Linux (JPEG) ──────┴─ USB Bulk → FunctionFS ep1 OUT → 解码 → RGA → DRM/KMS → 天马屏
Windows / Linux 触摸输入 ←────── USB HID  ← FunctionFS ep3 IN  ← 泰山派触摸坐标映射
~~~

## 硬件清单

| 部件 | 说明 |
| --- | --- |
| 立创泰山派 RK3566（2G/4G） | 预编译包使用 Buildroot 和 Linux 4.19.232。Ubuntu 22.04 / 内核 5.10.198 可走源码构建。[泰山派 SDK](https://github.com/CmST0us/tspi-linux-sdk) |
| 天马 TL060FVXS07 / TL060FVXS08 6.0" 1080×2160 MIPI 屏 | 4 lane DSI + incell 触摸 |
| [mipi-hub](https://gitee.com/opengisbook/mipi-hub-official) 泰山派转接板 | 31pin 0.3mm + 6pin 0.5mm 反向 FPC |
| USB 数据线 + **外接 5V** | 电脑 USB 口 500mA 不够点亮背光，见 [硬件说明](docs/02-hardware.md) |

## 从源码构建（Ubuntu SDK 路线）

```bash
# 0) 宿主机：准备 SDK
git clone --recursive https://github.com/CmST0us/tspi-linux-sdk.git
export SDK_DIR=$PWD/tspi-linux-sdk

# 1) 内核：面板 DTS + 触摸驱动 + 配置片段（可加 --build-dtb 顺手编 DTB）
./scripts/kernel-integrate.sh
cd $SDK_DIR && ./build.sh tspi-rk3566-ubuntu-panfrost_defconfig && ./build.sh
# 用 rkflash.sh 烧录 update.img，详见 docs/03-kernel.md

# 2) 应用：建议直接在板子上编译
scp -r . neons@<板子IP>:~/tspi-usbmon
ssh neons@<板子IP>
sudo apt install -y build-essential libdrm-dev libturbojpeg0-dev pkg-config
cd ~/tspi-usbmon && ./scripts/build.sh --test
sudo ./scripts/install-on-board.sh

# 3) 主机：Windows 装 IDD 驱动；Linux 编 udisp_drm.ko
#    见 host/windows/README.md / host/linux/README.md

# 4) 插上 USB，副屏出现
journalctl -u tspi-usbmon -f      # 设备端应有 usb=1 frames=... fps
```

## 文档

| 文档 | 内容 |
| --- | --- |
| [01 架构与协议](docs/01-architecture.md) | 数据流、16 字节帧头、接口字符串、线程模型 |
| [02 硬件与接线](docs/02-hardware.md) | 屏参、转接板、FPC 方向、供电预算 |
| [03 内核适配](docs/03-kernel.md) | DTS、触摸驱动、内核配置、编译烧录 |
| [04 编译与部署](docs/04-build-and-deploy.md) | 交叉编译、systemd、配置项全表 |
| [05 主机端使用](docs/05-usage.md) | Windows/Linux 预设、触摸校准、多屏 |
| [06 性能与调优](docs/06-performance.md) | 带宽/解码预算、参数怎么调 |
| [07 故障排查](docs/07-troubleshooting.md) | 黑屏、不枚举、触摸错位 |
| [08 备选方案](docs/08-alternatives.md) | USB 网卡 + 远程桌面、ESP32-P4 参考方案 |
| [09 Buildroot 实测](docs/09-buildroot-bringup.md) | 泰山派 Buildroot 镜像上的实测、android_usb 限制、attach 模式 |

## 目录结构

```
src/                设备端守护进程
  gadget.c          configfs + FunctionFS，收帧 / 发 HID
  proto.c           16 字节帧头解析与重同步
  jpegdec.c         MPP 硬解到 DMA-BUF，或 libjpeg-turbo 解码到 BGRX
  video.c           H.264 / H.265 的 MPP 解码与显示队列
  geom.c            旋转 / 缩放 / 黑边 / 触摸逆映射
  display.c         DRM/KMS 三缓冲 page flip
  touch.c           evdev 多点触摸 → HID 报告
kernel/dts/         天马屏 DTS（替换 SDK 的 dsi dtsi）
kernel/configs/     内核配置片段
scripts/            内核集成、编译、部署、待机图生成
deploy/             systemd 单元与默认配置
host/               Windows / Linux 主机端说明
tests/              协议、HID、几何、合成的单元测试
```

## 与参考项目的区别

| | 参考项目（oshwhub 6.2" USB 副屏） | 本项目 |
| --- | --- | --- |
| 主控 | RK3506G2 | 泰山派 RK3566 |
| 屏幕 | 1280×452 MIPI（2 lane） | 天马 1080×2160（4 lane） |
| 设备端渲染 | LVGL + DRM | MPP 解码 H.264 / H.265 / JPEG，RGA 合成，DRM 翻页 |
| 主机协议 | udisp（ESP32-P4 兼容） | 兼容 udisp JPEG，扩展 H.264 / H.265 帧类型 |
| 触摸 | axs15260 | Samsung sec_ts（incell） |
| 待机画面 | LVGL 页面 + 视频 | 单张 JPEG（可替换） |

## 状态说明

* 设备端程序 `make test` 的协议/HID/几何/合成单元测试全部通过；全部源码在
  `-Wall -Wextra` 下可编译。
* 内核 DTS 基于 [mipi-hub](https://gitee.com/opengisbook/mipi-hub-official) 中已被
  验证过的泰山派适配（作者 sigmenx），本项目修掉了其中 `brightness-levels`
  的语法错误并显式设置 `dr_mode = "peripheral"`。
* Windows 主机连接 RK3566 的 USB 副屏已在实机验证。首次点亮可参考[故障排查](docs/07-troubleshooting.md)。

## 解码规格与副屏实测

瑞芯微为 RK3566 标注的 **4K@60 fps 视频解码**适用于 H.265、H.264 和 VP9。
该项规格没有给出逐帧 JPEG 的帧率。[瑞芯微 RK3566 产品页](https://www.rock-chips.com/a/cn/product/RK35xilie/2021/0113/1273.html)

本版的 H.265 QP20 配置使用 6 帧解码缓存。主屏为 **2560×1600、165 Hz**，Windows 复制主屏到
2160×1080 的 USB 副屏并等比居中，天马屏中间的画面为 **1728×1080**，左右各留 216 像素。
在两轮各 60 秒的高细节滚动测试中，板端记录了 **7,130 次物理刷新和 7,130 个不同的源画面**，
平均 **59.42 fps**，USB 视频有效载荷 **11.35 MB/s**。从电脑测试程序提交画面（SDL_RenderPresent 返回）到面板开始扫描该帧，两轮的延迟中位数均约 **179 ms**。
这些数值对应上述画面、编码和缓存配置。[测量方法](host/windows/README.md)

逐帧 JPEG 也使用 USB 2.0 Bulk。在 Windows 提前通知驱动、1920×1080 输入、
JPEG 质量 70 的动态画面测试中，副屏在连续 60 秒内实际呈现了 3,323 张不同画面，
平均 **55.38 fps**，逐秒为 **46～60 fps**。这里按面板翻转完成计数，包含从主机供帧到显示的整条链路。[实测方法与结果](docs/06-performance.md)

## 已知限制

* 发布驱动支持 1920×1080 和 2160×1080 输入。横放天马屏使用 `stream=2160x1080`、`rotate=90` 和 `host_rotate=0`。[实测配置](deploy/1080p60/tspi-usbmon.conf)
* 预编译包沿用实测镜像已有的面板、触摸和 gadget 驱动。其他镜像需要先适配这些内核功能。[内核适配](docs/03-kernel.md)
* Buildroot 启动脚本在系统的 `rockchip` gadget 中同时配置副屏和 ADB。其他镜像的 UDC 管理方式见[实测接入说明](docs/09-buildroot-bringup.md)。
* **供电**：PC 单个 USB 口通常不够，强烈建议带电源 HUB / 外接 5V；
* 图形桌面会抢占 DRM master，作为副屏使用时建议关闭显示管理器。

## 参考

* 协议与主机驱动：<https://github.com/espressif/esp-iot-solution/tree/master/examples/usb/device/usb_extend_screen>
* Linux DRM 主机驱动：<https://github.com/panyihang/USB-DRM-udisp-driver>
* 屏幕适配与 DTS：<https://gitee.com/opengisbook/mipi-hub-official>
* 参考的 USB 副屏项目：<https://oshwhub.com/an_ye/project_wgtodlyq>
* 泰山派 Linux SDK：<https://github.com/CmST0us/tspi-linux-sdk>

## License

MIT（`src/`、`scripts/`、`docs/`）。内核 DTS 与触摸驱动沿用其上游 GPL-2.0 许可，
`kernel/dts/tspi-rk3566-dsi-v10-tianma.dtsi` 以 GPL-2.0 分发。
