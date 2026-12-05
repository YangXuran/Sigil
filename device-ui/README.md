# Sigil Flipper UI (`device-ui`)

基于 LVGL 9.5 的 **320 × 170** 类 Flipper Zero 原生图形界面，支持 CardputerZero 真机（`/dev/fb0` + `evdev` 键盘）与 macOS SDL2 桌面模拟器。

## 键盘操作

| 按键 | 功能 |
| :--- | :--- |
| `↑` / `↓`（或数字 `1..4`） | 上下移动菜单 / 已保存文件光标 |
| `Enter` / `9` | 进入子菜单 / 发射当前或已保存信号 |
| `←` / `→`（或 `Z` / `C`） | 切换频点、2.4G 频道或修改设置项 |
| `S` | 将刚捕获的信号保存为 Flipper 兼容文件（`.sub` / `.ir` / `.nfc` / `.nrf`） |
| `W` | NFC 写魔术卡（需按两次进行安全确认） |
| `D` / `Backspace` | 在 `Saved` 列表中删除当前选中的信号文件 |
| `Esc` | 返回上一级菜单；在主菜单长按或双击退出程序 |
| `Fn + H` / `Fn + J` | 打开按键帮助弹窗 / 屏幕截图 |

## 主题与硬件切换

在 `Settings` 中可实时切换：
- **Hardware Module**：`AUTO`（启动前自动在 SPI0 空闲窗口探测硬件）/ `NFC+CC1101` / `CC+IR+NRF24`
- **Display Theme**：`Dark OLED`（黑底 Flipper 橙高亮）与 `Orange LCD`（经典 Flipper 橙色背光液晶风格）
