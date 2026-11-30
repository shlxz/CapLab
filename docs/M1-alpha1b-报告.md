# M1 alpha1b 报告 —— ToF 打通 + 无源 Hub 验证

> 版本：`2.0.0-alpha1`（`firmware2/`）
> 日期：2026-11-30
> 前置：`docs/M1-alpha1-报告.md`（ENV III 与气压公式）

## 1. 本轮结论一览

| 项 | 结论 | 证据 |
|---|---|---|
| **Cap CC1101 已恢复** | `cc=1 ver=0x14 nfc=1` | 插紧 EXT 排针后 `stat` 直接读到芯片版本 |
| **无源 Hub 可直通** | ENV III + ToF **同时在线** | `I2C n=3 29 44 70`；仪表盘底部 `ENV ● ToF ●` 双绿 |
| **ToF 型号** | VL53L1X（4 m） | `0x010F = 0xEACC` |
| **ToF 实测** | 0.5 ~ 3.1 m 连续出数，重复性 ±50 mm | 独立固件 22 帧序列；App 显示 1910~1922 mm 稳定 |
| **ENV III 实测** | 24.5 ℃ / 52.2 %RH / 1022.7 hPa | 与上海实况一致 |
| **内存** | 50 次进出 ENV，heap 184692 → 184692 | 零泄漏 |

## 2. ToF 驱动踩的三个坑

### 2.1 连续模式在这块器件上不可用（最坑）

第一版用 `startContinuous(50)` + 非阻塞 `read(false)`，结果恒定：

```
TOF init=1 ok=0 mm=0 status=0 timeout=0
```

`status=0` 会被误读成「RangeValid 但距离为 0」，`timeout=0` 又排除了掉线，看起来像传感器坏了。
实际原因是**连续模式下 GPIO 中断恒为有效电平**：

```
model=0xEACC  gpio_tio=0x02 (bit0=0，无中断)  range_status=0x09  range_mm=0  sigma=2534
```

`dataReady()` 的返回值与 RESULT 寄存器不同步 —— 库以为有数据，读出来的还是全 0。

**改法**：不开连续模式，每次按需 `readRangeSingleMillimeters()`（内部自带 清中断→触发→轮询→取结果）。
代价是每次阻塞约 100 ms，用 App 层节流消化（见 2.3）。

### 2.2 init 后第一帧必然无效

`init()` 会做软复位 + 固件补丁 + SPAD 标定，紧接着的第一次测量读回 `mm=0`。
不丢弃的话，串口 `tof` 命令永远返回 0，而 `tof1` 循环第 3 次才有数 —— 这个现象一度让我以为是「要测三次才准」。

**改法**：`bringUp()` 末尾主动丢弃一帧（读一次、结果扔掉、清 timeout）。

### 2.3 `status == 0` 不能当唯一有效条件

独立固件跑出的真实序列：

```
#11 mm=2643 status=0   #15 mm=2504 status=0
#12 mm=2560 status=0   #20 mm=1425 status=2
#17 mm=46   status=0   #21 mm=431  status=2
```

`status=2`（SignalFail）和 `status=7` 的帧，`range_mm` 依然准确。
室内 `peak_signal_count_rate` 只有 0~2 MCPS，暗光/远距必然频繁报弱信号。

**改法**：有效性按 `!timeout && 30 <= mm <= 4200` 判，status 只用于 UI 提示质量。

## 3. UI 排版修的两个 bug

### 3.1 `ui::width()` 把字体改成了 Font0

```cpp
int width(const char* s) {
    canvas.setFont(&fonts::Font0);   // ← 元凶
    return canvas.textWidth(s);
}
```

测距页先按 Font6 画大数字，再调 `width(buf)` 求宽度好放 `mm`，结果拿到的是 Font0 的宽度（极小），
单位直接被画到数字身上。截图里 `2460` 和 `mm` 重叠就是这么来的。

**改法**：`return canvas.textWidth(s);` —— 按当前字体量。

### 3.2 英文标签挤爆数值列

环境页数值列固定在 `x=46`：中文「温度」宽 24 px 刚好，英文 `Humidity` / `Pressure` / `Altitude`
在 10 px 字体下接近 46 px，三行全部压在数值上。

**改法**：标签用 `smallFit` 限宽 50 px，数值列右移到 `x=64`。

## 4. 性能取舍

`read()` 阻塞约 100~200 ms（含一次重试）。若每帧都读，UI 会掉到 3~5 Hz、按键明显发滞。
两个 App 都加了节流：

| App | 读取间隔 | 理由 |
|---|---|---|
| 测距 | 300 ms | 数字要跟手，又不能把 UI 拖死 |
| 仪表盘 | 400 ms | 同时还要读 ENV，双重阻塞 |

测距页另外做了「前 2 帧不平均」：5 点滑动平均会让刚进页面有约 1 秒空窗，看着像坏了。

## 5. 复现命令

```
# 设备侧
tof          # 连读 3 帧
tof1         # 单次测量 ×3（现与 tof 等价）
tofdbg       # 打印 model/gpio_tio/range_status/range_mm/sigma
i2c          # 应为 n=3 29 44 70

# 独立最小固件（隔离业务代码）
cd tools/toftest && pio run -t upload --upload-port COM7
```

## 6. 遗留

- `read()` 仍是阻塞式。若要 10 Hz 以上刷新，需要自己写 VL53L1X 状态机（P2 再说）。
- Env 的 `°` 符号缺失（字库无该字形），暂用 `C`；后续可换自绘小圆点。
- 桌面「射频」格即便禁用，选中时高亮仍与可用格接近，容易被误认为能进 —— 待 alpha2 迁移后自然消失。
