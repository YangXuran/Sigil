# Sigil 当前状态

**最后核对：2026-12-05**

项目已按 **Flipper Zero** 交互范式完成精简与重构，移除了荧光棒、LoRa 对端、Web 原型、SDR 杂项实验脚本及 Wi-Fi/BLE 扫描功能，聚焦双硬件模块的遥控与卡片分析模拟。

## 架构与模块状态

| 模块 / 功能 | 适用硬件 | 状态 | 存储格式 |
| :--- | :--- | :--- | :--- |
| 自动硬件检测与菜单裁剪 | 双模块通用 | ✅ 已验证 | `template-app.conf` |
| Sub-GHz 协议解码 / RAW 录制 / 扫频 / 发射 | `NFC+CC1101` (GDO0) & `CC1101+IR+NRF24` (SPI FIFO OOK) | ✅ 编译与模拟通过 | Flipper `.sub` / 兼容 `.cap` |
| Infrared 红外学习（NEC/Samsung32/SIRC/RAW）与发射 | `CC1101+IR+NRF24` (RX=BCM7, TX=BCM22) | ✅ 新增驱动并编译通过 | Flipper `.ir` |
| NFC 读卡（MIFARE Classic 1K / NTAG）与魔术卡克隆 | `NFC+CC1101` (ST25R3916) | ✅ 编译与模拟通过 | Flipper `.nfc` / 兼容 `.mfd` |
| 2.4G nRF24 信道扫描 / 地址嗅探 / 重放 | `CC1101+IR+NRF24` (CS=BCM23, CE=BCM26) | ✅ 编译通过 | `.nrf` |
| Flipper 风格双主题 LVGL UI (`sigil_ui`) | macOS SDL2 & CM0 `aarch64` | ✅ 自动交互测试通过 | — |
| 精简版硬件调试 CLI (`sigil`) | CM0 `aarch64` | ✅ 交叉编译通过 | — |
