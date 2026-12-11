# 资料和实现取舍

| 已核对的版本 | 本驱动采用的内容 |
| --- | --- |
| [Raspberry Pi 的 sony-starvis2.c](https://github.com/raspberrypi/linux/blob/5eafcb4f0fe5b158f2c91895d337cbe93bc55cdb/drivers/media/i2c/sony-starvis2.c) | 以发行版对应的 CCI、runtime PM、media pad、供电和 CSI-2 端点实现为基础。删除多型号探测，保留黑白 IMX585 专用的识别和增益地址。 |
| [Will Whang 的 IMX585 驱动](https://github.com/will127534/imx585-v4l2-driver/blob/70bdb26caf83401d033b7661d1f9cb17992ca73c/imx585.c) | 对照 SDR/HDR 的调谐序列、合并、光学黑行、压缩折点与斜率、增益总和及同步角色。曝光、行帧长和范围由每个设备独立管理。原 MIT 声明在 LICENSES 中。 |
| [INNO-MAKER 的发布包与模组说明](https://github.com/INNO-MAKER/CAM-IMX585/tree/2add0857e3316d75a6b9e150cd7c5563b9cf4084) | 参考其黑白模组工作流和说明书 §2.1 的 HDR16 雪花现象，测试原始字节顺序和自然场景。未嵌入厂商二进制模块。 |
| [Linux 主线 media I²C 驱动目录](https://github.com/torvalds/linux/tree/b3b75d4f18c4fe2f2be3cb718095483d46330808/drivers/media/i2c) | 2026-12-11 核对的 master 快照中没有 IMX585 驱动，对照了 [imx678.c](https://github.com/torvalds/linux/blob/b3b75d4f18c4fe2f2be3cb718095483d46330808/drivers/media/i2c/imx678.c) 的锁、pad 状态和 runtime PM。该文件的 OF 表只匹配 IMX678 系列。 |
| [Linux 邮件列表的 IMX585 v7 补丁](https://lists.openwall.net/linux-kernel/2026/10/29/1749) | 与发行版的寄存器表和驱动拆分方式对照。这份投稿尚未出现在上述主线快照。 |

用户提供的原始资料位于本机的 `/home/marco/documents/chips/imx585/`。仓库记录文件名和页码，未复制厂商 PDF。

- 《IMX585 Software Reference Manual》Rev 0.3，第 3–6 页给出各模式的 ADC 位数、合并和裁剪约束，第 10–16 页给出增益、黑电平和曝光时序。第 17–19 页明确画出两通道和四通道 RAW16 的高字节在前。第 25–27 页用于核对 ADC、输入时钟和链路速率。
- 《IMX585-AAQJ1-C Technical Datasheet》Rev 0.2 用于核对像元阵列与接口。该文件针对彩色料号，本机黑白类型另外通过寄存器识别。
- 《TC-IMX585-V1》用于核对模组接口和 XCLK。随板转接线由厂家确认适用于 Pi 5，运行中从 CAM1 提供外部时钟。
