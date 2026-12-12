# IMX585M 黑白传感器驱动

这个独立的 V4L2 I²C 子设备驱动以线性 SDR RAW12 启动，适合需要保留原始 DN 的采集。模块名为 `imx585m`，只绑定 `rawcam,imx585m`。探测同时检查芯片 ID 和黑白标志。默认关闭 CCMP。摄像头的 CSI-2 接收、DMA 和文件保存由 SoC 和用户空间负责。

## 读出模式

| 模式码 | 输出 | 可调项目 |
| --- | --- | --- |
| 0，SDR12，默认 | 3856×2180，Y12 | 全幅或硬件裁剪，LCG/HCG |
| 1，SDR10 | 3856×2180，Y10 | 全幅或硬件裁剪，LCG/HCG |
| 2，2×2 合并 | 1920×1080，Y12 | 黑白合并，10 位 ADC，12 位输出 |
| 3，ClearHDR | 3840×2200，Y16 | 芯片内部双增益合成，含光学黑行，压缩关闭 |
| 4，ClearHDR + CCMP | 3840×2160，Y12 | 合成后进行分段灰度压缩，输出为非线性码值 |

HDR 可用于读出实验。弱荧光定量优先使用模式 0。更换黑电平、转换增益、数字钳位、合并或读出模式时，应重新采集匹配的暗场和参考图。

## 曝光、增益之外的控制

| 项目 | 语义 |
| --- | --- |
| 转换增益和黑电平 | SDR 可选 LCG/HCG，启用 HCG 需要增益码 ≥34。黑电平码 0–1023，默认 50，RAW12 下每码 4 DN。SDR 的总增益高于 30 dB 时含数字增益。 |
| 数字钳位 | 默认 1（关闭，避免未隔离 3.3 V 模拟供电纹波经顶部 OB 行反馈锁存为整帧闪烁）。设 0 为自动（SDR 开、HDR 关），设 2 强制开。它和固定黑电平码独立。 |
| 裁剪和翻转 | 使用标准 V4L2 selection 和水平／垂直翻转。SDR 裁剪最小 1024×956，x/y 和宽/高步长分别为 2/4 和 16/4。子设备坐标的有效区从 y=20 开始，rawcam 界面从 y=0 开始。 |
| 行时序和帧时序 | HBLANK 使用像素时钟单位，VBLANK、曝光使用行。曝光和 VMAX 使用偶数行。改变帧长时一起更新 SHR，缩短帧长会限制最长曝光。 |
| HDR 双增益合成 | 增益附加码对应 0、6、12、18、24、29.1 dB。驱动约束总和在 9.6–29.1 dB 内。可调高低阈值和混合比。 |
| 灰度压缩 | 仅模式 4 激活两个折点及中高段斜率。折点必须递增，中段斜率码 6–11，高段 0–5，各自对应 1/2 的码值次方。 |
| 测试图 | 关闭或选 12 种测试图，条纹宽度码 0–3 对应 80、160、320、640 像素。 |
| CSI-2 链路 | DT endpoint 选择 2 或 4 条数据通道及允许的 link-frequencies。多频率时可在停流后从板级允许的频率中选择。输入时钟来自模组实际接线。 |
| 同步 | DT 字符串 `sony,sync-mode` 可取 `internal-leader`（默认）、`internal-follower`、`external`。外部同步需要对应 XMASTER 接线和 XVS/XHS 信号。本次只测了内部主机。 |

## 在 Pi 5 CAM/DISP1 上运行

需要与正在运行的内核配套的 headers、编译工具、dtc、v4l-utils 和树莓派 dtoverlay。以下命令从本仓库根目录运行，适用于 CAM1 空闲且 PWM1 可用的 TC 转接线。

```bash
make W=1
sudo make install
sudo boards/rpi5/prepare-imx585.sh
media-ctl --print-topology -d /dev/media3
```

媒体设备编号会随启动顺序变化，可用 `v4l2-ctl --list-devices` 定位 rp1-cfe。如果需要在空闲接口上以两条通道启动，使用 `sudo env IMX585_LANES=2 boards/rpi5/prepare-imx585.sh`。脚本不更改启动配置。Pi 5 的板级脚本负责 CAM1 GPIO48 和 PWM1，已加载的 PWM overlay 应保留至重启，6.18.65 运行时卸载它曾触发内核异常。

配合更新的 rpi-rawcam，建议把两个仓库放在同一父目录。运行 `./deploy.sh --imx585 --no-service` 后启动 `server/start.sh`。在电脑上从 rpi-rawcam 的 viewer 目录操作。

```bash
uv run rawcam-viewer
uv run rawcam -H rpi5tim.local sensor
uv run rawcam -H rpi5tim.local sensor readout_mode 0
uv run rawcam -H rpi5tim.local set --roi 1280x960+64+40 --bit-depth 12
uv run rawcam -H rpi5tim.local snap -o fluorescence.tiff
```

## 代码阅读和移植

1. 从 `imx585_identify_model()`、`imx585_check_hwcfg()` 开始看芯片识别和板级资源。在 `imx585_set_layout()` 和 `imx585_frame_limits()` 看裁剪、输出格式与曝光边界的关系。
2. `imx585_enable_streams()` 依次恢复电源、写工作模式、回放缓存控件和开流。`imx585m-tables.h` 集中存放模拟调谐表。寄存器的位宽、端序由 CCI 描述。
3. `include/imx585m-controls.h` 定义扩展控制 ID。读出模式影响总线格式，必须停流、设置模式、重新协商 CSI 接收端和视频节点后再开流。Viewer 的服务端负责整个过程。
4. Rockchip 移植应先适配板级电源、XCLK、复位、CSI endpoint 和接收格式，再验证打包方式与行步长。老 BSP 缺少 CCI 或新 pad/streams API 时需要兼容移植。请勿照搬 Pi 的 GPIO48/PWM 设置。
5. 通过 `python3 tools/pi5-modes.py --media /dev/mediaN` 在空闲 Pi 图上直接验证图案和场景。测试最后恢复全幅 SDR12 和实拍，其他用户参数应由上层保存恢复。

6.18.65+rpt-rpi-2712 上 PWM1 的 48 MHz 父时钟以硬件 RANGE=1、DUTY=1 输出约 24 MHz。板级脚本针对该版内核补偿了一个计数。

停流后，用户空间可触发一次 `IMX585M_CID_REINITIALIZE`。驱动重新确认芯片 ID 和黑白标志，有硬件复位线时也会切换它。I²C 短暂失联不会阻止后续重新开流时再次写配置。该控件不重启主机，也不会卸载 PWM。

更多细节见 [实现来源](docs/sources.md) 和 [实板结果](docs/validation.md)。尚未实现 DOL 多曝光输出、独立 RAW14、8-lane、分拆双链路及嵌入式数据流。它们需要相应的寄存器配方、接收端与验证条件。
