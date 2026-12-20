# LCD349_V2_LVGL_Test — 3.49″ 横屏 LVGL 应用

**硬件**：ESP32-S3-WROOM-1 **N16R8**（16 MB Flash + 8 MB Octal PSRAM）
**屏**：华夏彩光电 H0349S001T001，驱动 IC **AXS15231B**，原生 172×640，QSPI 4 线
**软件**：ESP-IDF 5.5 + LVGL 9.5

一句话说明这个工程在做什么：把面板转 90° 当 **640×172 横屏**用，主界面按 `3.49.png` 复刻，
**长按屏幕中央 5 秒 → 输入密码 `hjh123` → 进入设置页**。

---

## 1. 烧录前必须先确认的硬件前提

这三项错了会白忙一晚上。

| 项目 | 本板实际贴的 | 对应宏 | 贴错的现象 |
|---|---|---|---|
| D0/D1 位序 | **R47 + R48**（出厂默认） | `BSP_LCD_SWAP_D0_D1 = 1` | 一直花屏、命令全无反应，但触摸正常 |
| | R52 + R70 | `BSP_LCD_SWAP_D0_D1 = 0` | 同上 |
| D2/D3 位序 | **R71 + R72**（直连） | `BSP_LCD_SWAP_D2_D3 = 0` | 偏色 / 噪点 |
| IM 模式 | **IM3=1 IM2=0 IM1=1 IM0=0** | 硬件 0Ω，无软件开关 | 全黑，但触摸可能正常 |

IM 的正确贴法（V2.0 位号）：

```
IM3 (J1.4)  → 贴 R15 (0Ω→3V3)，不贴 R32      100K R33 贴
IM2 (J1.5)  → 贴 R41 (0Ω→GND)，不贴 R34      100K R42 贴
IM1 (J1.51) → 贴 R16 (0Ω→3V3)，不贴 R17      100K R18 贴
IM0 (J1.47) → 贴 R45 (0Ω→GND)，不贴 R44      100K R46 贴
```

上电后用万用表量 J1.4 / J1.5 / J1.51 / J1.47，应是 **3.3V / 0V / 3.3V / 0V**。

⚠ **规格书对 FPC 29/30 脚的命名与实物不符，以下是实测定案**：同一块屏插到微雪
ESP32-S3-Touch-LCD-3.49 V2 模块上能点亮，其接法是
`27=D2(IO13) 28=D3(IO14) 29=D1(IO12) 30=D0(IO11)`，即面板 QSPI **命令通道实际在第 30 脚**。

因为 `quad_mode` 只对数据阶段开 4 线，**命令阶段始终是单线、只走 data0**。
data0 落错脚 → 命令一条都进不去 → 屏有电、有噪点、`0x28/0x29` 毫无反应、触摸却正常。
所以本板 data0 必须落在 J1.30，即 `BSP_LCD_SWAP_D0_D1 = 1`（data0→IO12→J1.30）。

---

## 2. 目录结构

```
LCD349_V2_LVGL_Test/
├── 3.49.png                    界面设计基准图（640×172）
├── CMakeLists.txt
├── partitions.csv              app 8 MB
├── sdkconfig / sdkconfig.defaults
├── dependencies.lock           依赖锁定，可离线 build
├── managed_components/         LVGL 9.5 + esp_lcd_axs15231b
└── main/
    ├── user_config.h     160 行  ★ 唯一改板参数的入口
    ├── main.c            116 行  上电流程 + 心跳
    ├── bsp_lcd.c         520 行  QSPI + 背光 + LVGL 端口 + 90° 旋转 + TE
    ├── bsp_lcd.h          30 行
    ├── bsp_touch.c       281 行  触摸驱动（4 种读法自动探测）
    ├── bsp_touch.h        17 行
    ├── bsp_i2c.c          65 行  I²C 总线 + 2 个地址探测
    ├── bsp_i2c.h          16 行
    ├── app_ui.c          380 行  界面：主屏 / 密码弹窗 / 设置页
    ├── app_ui.h            8 行
    ├── fonts/                    zh16 / zh20 / zh24 汉字子集（bpp4，无压缩）
    └── CMakeLists.txt
```

分层关系：

```
main.c  ── 只负责「按什么顺序初始化」
   │
   ├── bsp_i2c    ← 总线 + 探测 0x3B(触摸) / 0x70(拨码)
   ├── bsp_lcd    ← QSPI 面板、背光、LVGL 端口、旋转、TE
   ├── bsp_touch  ← 触摸读法探测、坐标映射、LVGL 输入设备
   └── app_ui     ← 纯界面逻辑，不碰任何寄存器
```

---

## 3. 上电流程（main.c）

1. `bsp_lcd_backlight_init()` 关闭背光，`bsp_lcd_init()` 拉低 GPIO15 并建立 QSPI。
2. 保持复位 100 ms，释放后等 250 ms；精简初始化表在 0x11、0x29 后分别等 200、100 ms。
3. 开启 TE 同步时检查两个上升沿。首次缺失会重试，再次缺失则告警并关闭同步，避免 R82 未贴时无法使用。随后分段发送黑屏。
4. 初始化并扫描 I²C，创建 LVGL 显示器、触摸和 UI，此时后台刷新尚未启动。
5. `bsp_lcd_lvgl_start()` 同步发送 UI 首帧，成功后启动刷新任务，再渐亮背光。

面板初始化、清屏和首帧共用最多 4 次尝试（首次 + 3 次重试）。失败时保持背光关闭，查看串口日志。
DMA 超时后必须等原回调才能复用缓冲。发送完成仅证明主控侧传输完成，不能证明面板显示正确。

---

## 4. 显示链路

### 4.1 为什么必须 FULL 渲染模式

`esp_lcd_axs15231b` 在 QSPI 模式下 `draw_bitmap` **只发 CASET（列窗口），不发 RASET（行窗口）**，
行地址靠面板内部指针顺序推进。所以必须：

- 整宽写入（172 列全宽）
- 从第 0 行开始按顺序往下
- LVGL 用 `LV_DISPLAY_RENDER_MODE_FULL`

`bsp_lcd.c` 里的 `lcd_send_chunk()` 会手动补发 `0x2B` RASET，把行指针复位到期望位置。

### 4.2 90° 旋转的两步

```
面板原生 GRAM 172 列 × 640 行  ←(物理玻璃是 640×172 的横条，所以原生是「躺着」的)
        │
        │  LVGL: lv_display_set_rotation(disp, LV_DISPLAY_ROTATION_90)
        ▼
LVGL 逻辑分辨率 640 × 172      ← 界面按这个尺寸写
        │
        │  flush_cb 里再转回去：rot90_swap_strip()
        ▼
按 172 列 × 640 行的顺序推给面板
```

### 4.3 flush_cb 实际做的事

```c
(void)area;                                                   // 只当「哪里脏了」的信息
src_w = lv_display_get_horizontal_resolution(disp);            // 恒为 640
src_h = lv_display_get_vertical_resolution(disp);              // 恒为 172
```

⚠ **这里不能从 `area` 取宽高**。FULL 模式下 LVGL 传给 flush 的 `area` 是**脏矩形**
（`lv_refr.c` 里 `refr_area(&disp_refr->inv_areas[i], 0)`），局部重绘时可能只有 100 多像素宽，
按它算几何会导致指针越界、读回垃圾 → 花屏。这个坑实际踩过。

随后每 64 行做一次旋转：

```
源（PSRAM，LVGL 双缓冲之一，按行排列）
   └─ rot90_swap_strip()：按源行顺序读、内层连续 64 像素、同时做 RGB565 字节交换
        └─ 目标：内部 DMA RAM s_dma_buf（22016 B）
             └─ lcd_send_chunk() 设置行窗口、发送像素、等待 DMA
```

**为什么自己写旋转而不用 `lv_draw_sw_rotate`**：后者是列优先循环，源缓冲在 PSRAM、
缓存行 32 B，每读 2 字节就跨一整条缓存行 → 一帧实际访存约 3.5 MB，而有效数据只有 220 KB。
自带版本按行读，访存少约 16 倍，这是"卡顿"的主要修复点。
`BSP_LCD_ROT_CUSTOM = 0` 可切回 LVGL 版本做二分排查。

### 4.4 带宽账（决定能不能无撕裂）

```
220160 B × 8 bit ÷ (20 MHz × 4 线) ≈ 22.0 ms   写一帧
面板自身 60 Hz                     ≈ 16.7 ms   显示一帧
```

22 > 16.7，所以**整帧写入必然跨两个扫描周期**。TE 同步（`BSP_LCD_TE_SYNC`）只能把撕裂线的位置
固定下来、不再乱跳，不能完全消除。要根治只有两条路：提高 QSPI 时钟（30 MHz → 14.7 ms 可塞进一帧），
或改局部刷新。

---

## 5. 触摸链路

触摸 IC 与拨码扩展器共用 I²C 总线（SCL=IO18 / SDA=IO17），地址 0x3B。

### 5.1 4 种读法自动探测

上电时依次尝试，**每种要求连续 3 次成功**才算可用：

| 顺序 | 速率 | 读法 | 实测 |
|---|---|---|---|
| 1 | 400 kHz | 重复起始（`i2c_master_transmit_receive`） | 失败 |
| 2 | 400 kHz | 分开发（写 → 等 2 ms → 单独读） | **只成功一次，之后全 NAK** |
| 3 | 100 kHz | 重复起始 | 备用 |
| 4 | 100 kHz | 分开发 | 备用 |

只要求"成功一次"是不够的——实测 400 kHz + 分开发 就是第一次侥幸通过、200 ms 内连续 5 次失败。
所以必须连读验证。串口会打印最终选中哪一种：

```
I bsp_touch: 触摸读法可用：100 kHz + 重复起始（连续 3 次成功）
```

### 5.2 离线与自愈

- 连续 5 次失败 → 判离线，停止每 10 ms 的轮询（否则 I²C 超时会把 LVGL 任务 CPU 打满）
- 离线后每 500 ms 重试一次，**每 4 次（约 2 秒）重新探测读法**
- 读成功即自动恢复，不再"一次失败永久失效"

### 5.3 坐标映射（重要）

`tp_map()` 只负责把原始坐标换到**面板 GRAM 坐标系（竖屏 172×640）**：

```c
sx = raw_y;                        // BSP_TP_SWAP_XY = 1
sy = (BSP_LCD_V_RES - 1) - raw_x;
```

**横屏那 90° 由 LVGL 的 `lv_display_rotate_point()` 自动完成**（`lv_indev.c` 里无条件调用）。
⚠ 千万不要在 read_cb 里再手工转一次，否则会转两遍——微雪例程那样写是因为它没开
`lv_display_set_rotation`。

方向不对只改这三个开关，不要动逻辑：`BSP_TP_SWAP_XY` / `BSP_TP_FLIP_X` / `BSP_TP_FLIP_Y`。

---

## 6. 界面与交互（app_ui.c）

### 6.1 主界面（按 3.49.png 量取的坐标）

| 元素 | 位置 / 尺寸 | 颜色 |
|---|---|---|
| 整屏底色 | 640×172 | `#14191E` |
| 「前」/「后」 | (30,41) / (30,102)，zh20 | `#D6D6D7` |
| 描边小框「左四」/「右三」 | (58,36) / (58,97)，93×36，2px 描边 | 框 `#8B836C`，字白 |
| 启动 | (202,30) 112×112，圆角 20 | `#0884F8` 白字 |
| 同步 | (349,30) 115×112 | `#21272E` 字 `#B8C2CC` |
| 停止 | (496,30) 115×112 | `#21272E` 字 `#B8C2CC` |

「左四 / 右三」按需求**只显示、不可点击**（`LV_OBJ_FLAG_CLICKABLE` 已移除）。

### 6.2 长按进设置

- 全屏透明热区在**按钮之前创建**，因此叠在按钮下面：点按钮命中按钮，点空白才归热区
- 热区按下后启动 100 ms 轮询定时器，`lv_tick_elaps ≥ 5000` 判定长按（不用 LVGL 内建 long_press）
- 松手或提前进入设置都会取消计时
- 密码弹窗 `hjh123`（`APP_SETTINGS_PASSWORD`），输错留在框内，可返回
- 设置页三张卡片横排（屏只有 172 高，放不下参考工程的纵向排布），按「返回」回主界面
  - 固件版本：`V1.0` / 检查更新 → 静态显示「未检查」
  - 485 从站地址：1–9 数字键 + 保存 → 静态显示
  - WiFi：未连接 / 扫描网络 / 断开 → 静态显示

---

## 7. 配置入口（user_config.h）

所有板级参数只在这一个文件里改：

| 分区 | 关键宏 |
|---|---|
| 屏参数 | `BSP_LCD_H_RES` `BSP_LCD_V_RES` `BSP_LCD_ROTATE_90` `BSP_LCD_ROT_CUSTOM` |
| QSPI | `BSP_LCD_SWAP_D0_D1` `BSP_LCD_SWAP_D2_D3` `BSP_LCD_PCLK_HZ` `BSP_LCD_SPI_MODE` `BSP_LCD_RGB565_SWAP` |
| 分段 | `BSP_LCD_DMA_CHUNK_LINES` `BSP_LCD_CHUNK_TIMEOUT_MS` |
| TE | `BSP_PIN_LCD_TE` `BSP_LCD_TE_SYNC` |
| 背光 | `BSP_BL_PWM_HZ` `BSP_BL_MAX_PERCENT` |
| I²C / 触摸 | `BSP_I2C_HZ` `BSP_TP_ADDR` `BSP_TP_SWAP_XY` `BSP_TP_FLIP_X/Y` `BSP_TP_READ_PERIOD_MS` |
| 应用 | `APP_LONGPRESS_MS` `APP_SETTINGS_PASSWORD` `APP_FW_VERSION` `APP_HEARTBEAT_MS` |

---

## 8. 故障排查

| 现象 | 最可能的原因 | 处理 |
|---|---|---|
| 拔插后偶发雪花屏 | 复位、供电或 QSPI 传输异常 | 对比正常与异常时 TE、`清屏数据发送完成`、`UI 首帧发送完成` 日志，记录按 SW1 后是否恢复 |
| 一直花屏、命令无反应、触摸正常 | data0 落错脚 | 查 `BSP_LCD_SWAP_D0_D1` 与 R47/R48 |
| 图像内容对但花屏 | 旋转实现有问题 | `BSP_LCD_ROT_CUSTOM` 改 0 做二分 |
| 偏色 / 红蓝互换 | RGB565 字节序 | 翻 `BSP_LCD_RGB565_SWAP` |
| 界面卡顿、刷新停顿 | 旋转访存过大 / 触摸 I²C 超时占满 CPU | 看心跳里 `触摸失败` 是否持续增长 |
| 串口 `I2C software timeout` 刷屏 | 触摸读法不对 | 看 `触摸读法可用` 那行，等自动重探 |
| 偶发一条横带位置错乱 | 某段传输失败后旧代码 `break` 导致后续段没写（已修） | 现改为 `continue`，下一帧 `0x2C` 重新对齐 |
| 撕裂线 | 带宽不足（22 ms > 16.7 ms） | 开 TE 固定位置，或提时钟 / 改局部刷新 |

串口心跳每 5 秒一行，是最快的体检入口：

```
I app: [心跳] 背光=60%  QSPI失败=0  触摸失败=0  内部RAM=103KB
```

`QSPI失败` 涨 → 屏的传输链路问题；`触摸失败` 持续涨 → 触摸没通。

### Windows 串口记录与手动上传

当前 `main/user_config.h` 中 `BSP_LCD_DIAGNOSTICS=1` 为诊断版。改成 `0` 并重新编译可关闭五色测试、信号采样及定时复位。触摸开关保持不变。

每次开机记录至少 30 秒：

1. 记录 `[DIAG]` 下的 RST 电平、TE 四个周期的估算频率、I²C 探测前后 SDA/SCL 电平及两个地址的返回码。电平是 GPIO 采样，不是电压波形。
2. 直接从内部 DMA 缓冲发送红、绿、蓝、白、黑各 1 秒，不经过 LVGL、旋转和 PSRAM 帧缓冲。最后一秒黑色是预期行为。五色按序正常按 N，雪花按 S，异常黑屏按 B。
3. 看到 `UI BEFORE RESET` 后再次按 N/S/B 记录界面。不要按 SW1 或拔电。
4. UI 亮起约 15 秒后背光短暂关闭，程序在 LVGL 锁内仅复位一次 LCD、重新初始化、重画 UI 和复查 I²C，不重启 ESP32。看到 `UI AFTER RESET` 后再按 N/S/B。若复位或重画报错，背光保持关闭。`ESP_OK` 仅表示主控侧调用成功。

在**连接开发板的电脑**上执行 `git pull --ff-only`，编译烧录后关闭 IDF Monitor 等占用串口的工具。在工程根目录的 PowerShell 终端运行：

```powershell
powershell.exe -NoProfile -File .\serial.ps1
```

按列表输入实际端口，例如 `COM26`。已知端口时可直接用 `powershell.exe -NoProfile -File .\serial.ps1 -Port COM26`，先启动记录器再给板子上电。记录器使用 115200、8N1，拔插后等待原端口重连。若端口号改变，按 Q 退出并重新选择。

看到画面后按 **N** 标记正常、**S** 标记雪花、**B** 标记黑屏；按 SW1 前按 **R** 做标记（不会操作硬件）。保留至少一次 5 秒心跳再拔电。按 **Q** 结束并显示上传命令。USB 重新枚举可能漏掉启动早期日志；需要完整记录时可使用独立的 3.3 V USB 转串口适配器，接 H1 的 UART0 TX 到适配器 RX 并共地，不接电源线。

`logs` 下的 UTF-8 日志默认不提交。先打开文件检查是否含敏感信息，确认可向仓库所有读者公开后，再运行脚本打印的命令（下面仅为文件名示例）：

```powershell
powershell.exe -NoProfile -File .\serial.ps1 -Upload lcd-20261220-123000-001-COM26.log
```

要求本地 `main` 与 `origin/main` 同步、暂存区为空。输入大写 `PUSH` 仅提交并推送指定日志，其他输入取消。若提交已成功但推送失败，先检查 `git status`，同步后用 `git push origin main` 重试。分析电脑执行 `git pull --ff-only` 后即可读取日志。

---

## 9. 编译与烧录（手动）

```bash
cd LCD349_V2_LVGL_Test
idf.py -p COM26 flash
```

改动 `sdkconfig`（例如 `CONFIG_LV_USE_PERF_MONITOR`、数据缓存大小）后必须：

```bash
idf.py fullclean
idf.py build
idf.py -p COM26 flash
```

> 本项目约定**不自动编译/烧录**，改完代码由使用者手动执行。

---

## 10. 中文字体（子集）

只包含界面实际用到的字，bpp 4、不压缩：

```
前后左四右三启动同步停设置返回固件版本检查更新未保存从站地址网络扫描断开连接
失败已是最新发现正在中密码错误确定输入加放
```

重新生成（以 zh20 为例）：

```bash
node C:\Users\Administrator\AppData\Roaming\npm\node_modules\lv_font_conv\lv_font_conv.js \
  --font C:\Windows\Fonts\simhei.ttf --size 20 --bpp 4 --format lvgl \
  --range 0x20-0x7E \
  --symbols "前后左四右三启动同步停设置返回固件版本检查更新未保存从站地址网络扫描断开连接失败已是最新发现正在中密码错误确定输入加放" \
  --no-compress --lv-include lvgl.h -o main/fonts/lv_font_zh20.c
```

两个必须加的参数：

- `--no-compress`：lv_font_conv 1.5.3 默认开启 RLE，会和本工程的 `bitmap_format` 不匹配
- `--lv-include lvgl.h`：默认输出 `#include "lvgl/lvgl.h"`，在本工程里编不过

---

## 11. 和微雪官方板的硬件差异（为什么代码不能直接照抄）

| 信号 | 微雪 V2 板 | 本板 V2.0 | 本工程怎么处理 |
|---|---|---|---|
| LCD_RST | TCA9554 P5 | **IO15 直连** | GPIO 手动复位，不用扩展器 |
| 背光 | TCA9554 P1 使能 + IO42 PWM | **IO8 单路 PWM** | 无使能脚，占空比即亮度 |
| 触摸中断 | TCA9554 P0 | **IO16 直连** | 只读电平做诊断，不依赖 INT |
| 扩展器 | TCA9554 @0x20 (48/47) | **TCA9538 @0x70 (18/17)** | 只探测，不参与显示链路 |
| 触摸 I²C | 独立 port1 (18/17) | **与扩展器共用 18/17** | 一条总线两个设备 |
| 触摸地址 | 0x3B | **0x3B** | 同一颗屏内触摸 IC |
| QSPI 位序 | DATA0=IO11 | **DATA0=IO12** | `BSP_LCD_SWAP_D0_D1=1`，落点同为第 30 脚 |

结论：**本板没有扩展器参与显示链路**，复位 / 背光 / 中断全是普通 GPIO，
上电时序比微雪板更确定，少一层 I²C 依赖。

⚠ I²C 引脚必须显式指定 18/17：ESP32-S3 的 I2C0 默认是 IO8/IO9，
而本板 IO8 是背光、IO9 是 LCD_CS，不显式指定就会把背光和片选抢走。

---

## 12. 已知限制

- 整帧 22 ms > 面板一帧 16.7 ms，**撕裂无法完全消除**（TE 只能固定位置）
- 设置页的版本检查 / WiFi 扫描 / 断开**只是静态显示**，没有接实际功能
- 5 个汉字字号只做了 16 / 20 / 24 三档，新增中文界面需要重新生成子集
