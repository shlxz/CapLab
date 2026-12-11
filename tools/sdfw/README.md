# tools/sdfw —— 往 Cardputer 的 SD 卡里塞文件的临时固件

它**不是产品固件**，是装机工具：跑在 Cardputer 的 ota 槽（`0x170000`），连上 WiFi 开一个
裸 TCP 服务，PC 端用 `tools/sdnet.py` 把文件写进 SD。用完把 AP-Flasher 烧回同一个槽。

## 为什么存在

- Cardputer **没有 USB 大容量存储**：Arduino-ESP32 2.0.17 不带 `USBMSC`，
  TinyUSB 描述符编译期静态，运行时加不了 MSC 接口。
- **CDC 也走不通**：`HWCDC` 一次只吐 256 字节，1.18 MB 实测要一个多小时。
- 软 AP 也不行（Windows 抢回首选 WiFi；开串口本身会复位设备）→ 改用 **STA 入网**，
  笔记本不动，走局域网 TCP。

## 构建

```bash
export WIFI_SSID='你的 SSID'; export WIFI_PASS='你的口令'   # 从 ${sysenv.*} 注入
python -m platformio run -d tools/sdfw
esptool.py --chip esp32s3 -p COM7 -b 921600 write_flash 0x170000 \
    "$TEMP/sdfw-build/cardputer-adv/firmware.bin"
```

串口会打：`sta ok ssid=… ip=192.168.31.80 rssi=-52 port=8080` 和 `SDNETREADY ip=…`。

## 命令（TCP 8080，换行结尾）

| 命令 | 作用 |
|---|---|
| `put <路径> <字节数> <sha256>` | 下一段原始字节就是文件内容；每 32 KiB 回一个 `.`，最后回 `ok … sha=<16>` |
| `ls` / `ls <dir>` | 列目录（默认 `/apfw`） |
| `rm <路径>` | 删文件 |
| `info` | `sd=1 free=<剩余字节>` |
| `bye` | 回 `bye` 并 `ESP.restart()` |

## 四条必须记住的坑

1. **窗口流控**（32 KiB 一轮，`. ` 应答）。不流控时 245 KB 就 `err io` ——
   SD 单块写十几毫秒，CDC 环填满即丢，PC 侧 `write` 不报错。
2. **`SD.open(path, FILE_WRITE)` 是追加**。覆盖同名文件会变成旧+新，而 sha 仍然"对"。
   已经改成先 `SD.exists → SD.remove` 再写。
3. **打开串口就会复位设备**（DTR 拉低）。串口和上传必须在同一个进程里。
4. `esptool` 的 stub 在这台上时好时坏：460800 会报 `Unable to verify flash chip
   connection`，换 921600 / 57600 常常立刻就好；`--no-stub` 只能读不能写。

协议对端：`tools/sdnet.py`。SD 卡布局与整套流程：`docs/Passport-SD卡.md`。
