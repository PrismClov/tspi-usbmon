# Windows 主机端（IDD 驱动）

Windows 使用乐鑫 esp-iot-solution 里的签名版 IDD 驱动，设备和它之间的协议与
ESP32-P4 官方示例完全一致（VID/PID `303a:2986`、16 字节帧头、JPEG 负载、5 点触摸 HID）。
泰山派定制驱动支持 H.264 和 H.265。v0.1.0 提供实测的 Windows x64 安装包，驱动版本为 1.2.25.18。使用测试签名包时请先阅读[下载与安装说明](../../README.md#v010-下载与安装)。编译方法和编码选项见第 8 节。

## 1. 安装上游 JPEG 驱动

下载并安装官方签名版：

<https://dl.espressif.com/AE/esp-iot-solution/xfz1986_usb_graphic_250224_rc_sign.exe>

安装后建议重启一次。设备管理器里应出现：

* `显示适配器` 下多一个 USB 显示设备；
* `人体学输入设备` 下多一个 HID 兼容触摸屏。

> 驱动只支持 Windows 10 / 11。自己编译驱动需要开测试模式，参考
> [windows_driver/README_cn.md](https://github.com/espressif/esp-iot-solution/blob/master/examples/usb/device/usb_extend_screen/windows_driver/README_cn.md)。

## 2. 横屏 / 竖屏

Windows 驱动不做旋转：它把 `R<宽>x<高>` 当成显示器分辨率，画面原样发下来。
天马这块面板原生是 **1080×2160 竖屏**，所以有两种用法：

### 横着摆（推荐，2160×1080 桌面）

板子上改 `/etc/tspi-usbmon.conf`：

```ini
stream = 2160x1080
rotate = 90
host_rotate = 0
```

设备会先声明 2160×1080 的横向显示器，收到画面后在设备端顺时针旋转 90° 送屏。
改完 `sudo systemctl restart tspi-usbmon`，再在 Windows 里重新插拔一次 USB。

### 竖着摆（1080×2160 桌面）

```ini
stream = 1080x2160
rotate = 0
host_rotate = 0
```

这时设备端零旋转，CPU 占用最低。

### 非 18:9 的分辨率

比如想用 1920×1080：

```ini
stream = 1920x1080
rotate = 90
host_rotate = 0
```

设备端旋转后是 1080×1920，面板上下各留 120 像素黑边（等比缩放、居中，不会拉伸）。

## 3. 显示设置

`设置 → 系统 → 显示`：

1. 选中新出现的显示器，选择 **扩展这些显示器**；
2. 拖动图标到主屏的右侧/左侧，与实际摆放一致；
3. 6 寸 1080p 面板约 403 ppi，建议缩放 **150% ~ 200%**；
4. 若想让副屏成为主屏，勾选“使之成为我的主显示器”。

## 4. 触摸

Windows 10/11 会自动把 HID 数字转换器当作触摸屏。第一次使用建议校准映射：

1. 控制面板 → **平板电脑设置** → *配置* → **设置**；
2. 提示“触摸此屏幕”时，点一下 USB 副屏；
3. 如果触摸落到了主屏，重复一次并注意点的是副屏。

> 固件必须正确返回 HID Feature Report 2（Contact Count Maximum = 5），
> 否则 Windows 不会启用触摸。本项目已按官方固件返回 `{0x02, 0x05}`。

## 5. 常见问题

| 现象 | 处理 |
| --- | --- |
| 设备管理器里是“未知 USB 设备 (设备描述符请求失败)” | 多半是供电不足或线材问题，见根目录 README 的供电章节；换 USB3 口 / 带电源 HUB |
| 装了驱动但没有第二个显示器 | 设备端 `journalctl -u tspi-usbmon` 看是否 `usb=1` 且 `frames` 在涨；主机 `设备管理器 → 显示适配器` 是否报错 |
| 画面卡顿 / 撕裂 | 降低 `jpeg_quality`（如 4）、把 `fps` 降到 24、确认走的是 USB3 口 |
| 画面糊 | 提高 `jpeg_quality` 到 8；确认 `stream` 与面板比例一致 |
| 触摸没反应 | 设备端日志有没有 `USB enabled`；`dmesg` 是否有 HID 枚举；重新执行第 4 步 |
| 插上后板子反复重启 | 供电不足（PC 口 500mA 不够），必须外接 5V |

## 6. 多屏

驱动支持多个同类设备，但每个设备需要独立的 USB 口和供电；多块屏之间不能拼接成一个大桌面。

## 7. 1080p 提前通知驱动

在上游源码 chuanjinpang/win10_idd_xfz1986_usb_graphic_driver_display 的提交
`c2de0f56f778904d663d8e2dc5a71b4a6b270ecc` 上应用本目录的
`early-notify.patch`（在上游仓库根目录执行 `git apply <补丁路径>`）。
补丁复用 staging 纹理，在提交 GPU 复制后通知 IddCx，再回读和编码。
诊断级别 4 的 FRAME 日志关联 Windows 帧号和协议中的 10 位帧号。

## 8. 泰山派的 1080p H.264 和 H.265 模式

在上一节的驱动源码上应用 `h264/idd-avc.patch`，将 `h264/enc_avc.h`、`h264/desktop_compare.h`、`h264/desktop-diff.hlsl` 和
[NVENC 12.2 的 nvEncodeAPI.h](https://github.com/FFmpeg/nv-codec-headers/blob/n12.2.72.0/include/ffnvcodec/nvEncodeAPI.h)
放进驱动的 `Driver.cpp` 所在目录。在该目录用 Windows SDK 生成比较着色器头文件，然后按原方式编译和签名。

```powershell
fxc /O3 /T cs_5_0 /E main /Fh desktop-diff.h /Vn desktopDiffShader desktop-diff.hlsl
```

驱动使用 NVIDIA NVENC。H.264 High 和 H.265 Main 均采用 8-bit 4:2:0，关闭 B 帧和前瞻。
视频采集和编码支持 1920×1080 和 2160×1080。天马屏横放时，2160×1080 的码流经 RGA 旋转 90° 后直接对应 1080×2160 个面板像素。
Windows 复制 2560×1600 主屏并保持比例时，桌面占副屏中间的 1728×1080，左右各留 216 像素。
H.264 使用固定 QP34。H.265 从 USB 产品名的 `_HevcNN` 字段读取固定 QP，范围为 0 至 51。
基础配置使用 P4 和 60 帧 GOP。`_Gpu` 请求在同一 NVIDIA 适配器上采集并编码，`_P1` 选择快速预设，
`_G600` 将固定 IDR 间隔改为 600 个编码帧。`_Sample120` 让 Windows 以 120 Hz 调度虚拟副屏，
编码发送持续上限为 60 fps。板端 DSI 保持自身的刷新率。`_Repeat1` 启用重复图像标记。
2160×1080 模式同时启用 `_Gpu`、`_Sample120` 和 `_Repeat1` 时，驱动在编码前逐像素比较 GPU 纹理。
重复桌面直接跳过，下一次虚拟刷新仍可采集变化的画面。1920×1080 模式在编码后比较不超过 32 KiB 的帧，
像素完全相同时在码流上标记重复，板端解码后跳过翻页。大帧直接更新参考纹理。

板端构建启用 `WITH_MPP=1` 和 `WITH_RGA=1`，使用 `deploy/1080p60` 的配置。
配置文件 `/etc/tspi-usbmon.conf` 的 `interface` 中使用 `_Avc34` 或带 QP 数值的 H.265 字段（例如 `_Hevc28`），后者可接上述选项。
`S51usbdisplay` 把这个后缀同步到 USB 产品名。Windows 驱动按后缀选择编码，
NVENC 不可用时回退到 JPEG。设备端用 Rockchip MPP 硬解，经 RGA 合成和 DRM 翻页显示。
`hevc_buffer_frames` 可设 0 至 8。0 开启同步显示。正值启用独立显示线程，
空闲超过 250 毫秒后的第一帧直接显示，连续画面开始时再积累设定数量的解码帧。
队列最多保留设定值加两帧，满时丢弃最早的已解码帧。短暂缺帧后收到下一帧就继续显示。

`deploy/1080p60/tspi-video-codec` 安装到这台 Buildroot 板子的 `/usr/bin` 后，可以在
Windows 上执行下列命令。切换会短暂重新连接副屏和 ADB，重连后生效，重启后保留。

```powershell
adb shell tspi-video-codec status
adb shell tspi-video-codec h264
adb shell tspi-video-codec h265
adb shell tspi-video-codec h265 28
adb shell tspi-video-codec h265 34
```

指定数值会保存新的 H.265 QP。切换回 H.265 时省略数值，会沿用上次设置。
诊断模式可以在 `profile-usb-video.py` 输出的 `nvenc_frame_avg_qp_histogram` 中核对 NVENC 对各帧实际报告的平均 QP。

每个 USB 帧携带一个 Annex B 访问单元。H.264 使用类型 4、命令 0xa1，
每个 IDR 都携带 SPS/PPS。H.265 使用类型 5、命令 0xa2，IDR 携带 VPS/SPS/PPS。
接收端按序解码，帧号断开或编码改变时从带参数集的 IDR 重新开始。
协商 `_Repeat1` 后，0xa4 表示内容重复的 H.265 访问单元，带诊断时间戳时对应 0xa5。

测量时先在板端创建空文件 `/tmp/tspi-h264-present.csv` 或 `/tmp/tspi-hevc-present.csv`，
再重新建立编码会话。`tools/windows-avc-probe.py` 的 `--codec avc` 或 `--codec hevc` 选择对应记录。
`tools/windows-avc-probe.py` 在扩展桌面上绘制固定随机纹理，并给每个源帧加上可从
解码图像读取的编号。CSV 同时记录 USB 访问单元的到达时间与 DRM 翻页完成时间。
在已经复制的桌面上使用 `--clone` 会在主屏与副屏同时显示测试纹理，Esc 可提前结束。
复制测试将 32 位编号放在画面中央。接收器打开诊断记录前，从可选文件 `/tmp/tspi-hevc-marker-roi` 读取三个整数，依次为编号左边缘横坐标、采样行和整段宽度，单位为旋转前的码流像素。
上述 2560×1600 等比例复制到 2160×1080 的布局对应 `864 540 432`。测完一起移除该文件和诊断记录。
测完移除该文件并重新建立会话即可停止记录。
`tools/compare-usb-video.py --output summary.json <各次采集的 JSON 文件>` 汇总每轮中间
60 秒的 USB 有效载荷、面板不同源帧数、每 5 秒帧率和实测垂直刷新频率。

需要逐段计时，可在 H.265 的接口后缀追加 `_Time1` 并重新连接。驱动用命令 0xa3 携带六个 64 位字段，
包括采集、纹理处理、编码结束、USB 提交、Windows 目标显示时间和 Windows 帧号及处理标志。
在板端编译运行 `tools/usb-profile-clock.c`，用 ADB 将它打印的回环端口转发到电脑。

```powershell
adb forward tcp:47001 tcp:<板端打印的端口>
python tools/windows-avc-probe.py --serial <设备序列号> --codec hevc --seconds 70 --base 5000 --out run.json --clock-port 47001
python tools/profile-usb-video.py run.json
adb forward --remove tcp:47001
```

程序在测试前后采样时钟偏移，在中间 60 秒按面板时钟计数。统计的终点是 DRM 翻页中断，
对应新帧开始扫描。QPC 与板端单调时钟之间的估计误差可在报告的 `clock_calibration` 中查看。
