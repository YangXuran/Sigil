# NFC 卡片复制（Cap CC1101 的 ST25R3916）

> **状态更新（2026-11-18）：** 原 Cap 上的 MIFARE Classic 认证/读取/64 块保存已实测通过；
> 本文“下一步”1–3 是当时的计划记录，已由后续实现覆盖。COPY/写魔术卡仍未验证。
> 当前状态以 [STATUS.md](STATUS.md) 为准。

## 现状（2026-11-15）

`sigil nfc scan` 已经能在设备上跑通完整的上电→建场→轮询链路，实测读到卡：

```
ST25R3916 identity=0x2A type=0x05 rev=2 supply=0xE3
polling NFC-A for 6 s - put the card on the Cap's antenna
tag #1  UID 01B4BEA1  ATQA 0400  SAK 0x08  MIFARE Classic 1K-compatible
```

## 实现方式

驱动是**移植**自 M5 官方 `Cap-CC1101-NFC`（MIT）的 ST25R3916 驱动，不是我重写的——那份代码已经在这块板上跑通过，包含 ST 的 errata 处理（Set Default 后的 overheat-protection 测试帧、MISO 上下拉、场建立守卫计时器）。移植时只做了三件事：

1. namespace `cap_nfc::nfc` → `sigil::nfc`
2. 用一个 printf 版的 `spdlog` 垫片替掉日志依赖（`src/compat/spdlog/spdlog.h`，支持 `{}` / `{:02X}`）
3. 自己写了 `CapNfcTransport`：`/dev/spidev0.2`、**SPI mode 1**、500 kHz、IRQ 走 GPIO23

```bash
sigil nfc scan --secs 15        # 轮询 ISO14443A，打印 UID/ATQA/SAK
```

## Crypto1（已实现并验证）

`src/nfc/crypto1.{h,cpp}` 按公开算法（Garcia 等《Dismantling MIFARE Classic》）独立实现：
48 位 LFSR 拆成 odd/even 两半、反馈多项式 `0x29CE5C` / `0x870804`、五表非线性滤波。

```bash
sigil nfc crypto1test
```

设备实测全部通过（向量由独立转写的 Python 实现 `workbench/crypto1_oracle.py` 生成）：

```
PASS key FFFFFFFFFFFF nonce 01020304  lfsr FFFFFFFFFFFF ks FF7F02DF B9524F94 72DF3155
PASS key A0A1A2A3A4A5 nonce DEADBEEF  lfsr A0A1A2A3A4A5 ks 1021C31B 975F2343 63DBC546
PASS key 000000000001 nonce 00000000  lfsr 000000000001 ks 5032C000 1A06E8A7 0767494F
PASS key 123456789ABC nonce CAFEBABE  lfsr 123456789ABC ks E28E3966 9EDD129B F1F700B6
PASS byte keystream
0 failure(s)
```

已修的一个坑：`init()` 最初经 32 位 helper 取密钥位，把 48 位密钥的高 16 位截掉了，四个向量的 LFSR 全错。

## 复制还差什么：位流成帧（原方案已作废）

**先前判断的"必须用透明模式"是错的。** 重新查手册后找到官方给的钩子（Table 27，ISO14443A 106 kb/s settings）：

| 位 | 名称 | 作用 |
|---|---|---|
| 7 | `no_tx_par` | 发送时不生成 parity 位，数据流完全取自 FIFO（配 `Transmit Without CRC` 命令） |
| 6 | `no_rx_par` | 接收时把 parity 位也放进 FIFO，不做 parity/CRC 检测（仅 106 kb/s） |

配合 `Number of transmitted bytes register 2` 里的 **`nbtx<2:0>`（末字节有效位数）**，可以发出**非字节对齐的任意位数**：
例如认证第 2 帧是 4 字节 = 36 位，就送 5 字节 + `nbtx=4`。

于是 MIFARE 的加密帧可以这样发：把「8 数据位 + 1 加密 parity 位」按 9 位一组自行拼成位流塞进 FIFO，
芯片只负责 SOF 和 ASK 调制；接收方向打开 `no_rx_par`，拿回带 parity 的原始位流自己解密校验。
**不需要透明模式**，也不需要在用户态做位级时序——那才是真正会失败的地方。

### 剩余的三个真实难点

1. TX/RX 之间的模式与超时切换（发送完成后立刻转收，卡的响应窗口不是固定值）
2. 认证后 keystream 与时钟位的严格同步（差一位后面全废）
3. `nbtx` 与位序的实测校准（手册只说"末字节有效位数"，没给位序示例，必须用真卡对拍）

## 下一步（按顺序）

1. 原始位流收发原语：`no_tx_par` + `nbtx` 发任意位数，`no_rx_par` 收 9 位一组。
2. **验证**：用它发认证第 1 帧（`0x60` + block，16 位，明文），期望卡回 4 字节 Nt + 4 个 parity 位。
   收到且 parity 校验通过 = 位级成帧双向正确。这一步不需要新硬件，现有卡就能做。
3. 认证（默认密钥 `FF FF FF FF FF FF`）；失败再谈密钥恢复（mfkey32 / hardnested，跑在主机侧，不上设备）。
4. 读块 0–63 → dump；再写魔术卡（Gen2/CUID）。

## 已知的坑

- `/dev/spidev0.2` 依赖 `spi0-spidev2-gpio22-overlay`，重启后会消失；`cap_spi_overlay.cpp` 会在需要时运行时加载。
- SPI 必须是 mode 1；mode 0 读 identity 会得到位平移后的 0x15。
- 编译要带 `-DGPIOD_V2=1`，否则 HAL 会走 libgpiod v1 路径（BSP 里是 2.2.1）。
