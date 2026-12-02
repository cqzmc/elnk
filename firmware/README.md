# elnk ESP32 家庭相框

ESP32 本机在唤醒后提供 `http://esp32elnk.local:8080`。手机和相框连上同一个 Wi-Fi 后，即可扫码、选取照片、调整构图并预览。浏览器完成色板映射，设备接收转换后的位图并刷屏。上传窗口空闲约三分钟关闭。上传成功后等待网页收到结果，再关闭 Wi-Fi 并进入深睡。

网页默认以自然照片铺满画面，用少量红墨点缀。选择「纯黑白照片」可将照片区设为纯黑白。上传时可以填写照片寄语，左下角显示这一行文字。展开「天气地区」可从常用城市选择或搜索其他地区，保存后由相框记住。右下角显示日期、最低和最高温度以及对应的天气图标，黑白红面板使用红墨绘制图标。 [Open-Meteo 地区搜索](https://open-meteo.com/en/docs/geocoding-api)

## 本地构建

在已加载 ESP-IDF 5.5.5 工具环境的终端中进入 `firmware` 目录。Windows 用户可以在 PowerShell 7 使用以下脚本。脚本使用 ASCII 临时路径构建，适合包含中文的工程目录。

```powershell
./build.ps1 -Panel preview
./build.ps1 -Panel stock
```

构建产物分别位于 `build/preview/esp32elnk.bin` 与 `build/stock/esp32elnk.bin`。项目使用 Espressif mDNS 与 joltwallet LittleFS 组件，首次构建需要下载依赖。

预览版提供网页与六色效果预览。原机版按原固件保存的「最新款」配置使用 800×480 黑白红全刷时序，调用屏幕内置波形，并持续选中屏幕直到每个图层写完。其他面板选项可通过 `-Panel bwr`、`-Panel bwry` 或 `-Panel spectra6` 构建，适用板型见下方示例。

在 ASCII 工程路径中也可以直接用 `idf.py` 构建原机面板配置。预览配置只需使用 `sdkconfig.defaults`。预览版无法显示热点密码，首次联网可用本地 Wi-Fi 预设。

```text
idf.py -B build/stock-idf -D SDKCONFIG=build/stock-idf/sdkconfig -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.stock.defaults" build
```

### 新板首次安装

以下示例适用于采用本项目分区表的空白 8 MiB ESP32。将 `COM3` 换成实际串口。先用 `idf.py` 写入引导程序、分区表和应用，再单独初始化空白相册。

```text
idf.py -B build/stock-idf -p COM3 flash
python -m pip install littlefs-python==0.15.0
python -c "from pathlib import Path; from littlefs import LittleFS; fs = LittleFS(block_size=4096, block_count=1008, read_size=128, prog_size=128, name_max=64, disk_version=0x00020000); Path('empty-album.bin').write_bytes(fs.context.buffer)"
python -m esptool --chip esp32 --port COM3 write_flash 0x410000 empty-album.bin
```

写入空白镜像会覆盖相册分区，仅在首次安装或明确需要清空相册时使用。首次上电后，支持的实体面板会显示配网信息。如果所在地有固件预设或已保存的可用网络，相框会直接连网。

### 已有设备升级

修改前先做完整 Flash 备份并私下保管。对照自己设备的分区表和当前启动应用槽，只将 `esp32elnk.bin` 写入对应应用分区。项目实测原机的应用槽为 `0x210000`，相册分区从 `0x410000` 开始。已有相册的设备沿用原来的 LittleFS，使用应用分区更新即可。

## 换 Wi-Fi 和退出二维码

- **在家和公司之间切换**。短按左侧最下方按键。相框唤醒后优先尝试上次连成功的网络，再尝试其他已保存的 2.4 GHz 网络。连上后用同一个域名扫码传图。
- **添加或修改网络**。打开扫码上传页，点「更换 Wi-Fi」，等屏幕出现 `WI-FI SETUP`。手机连接 `ELNK-SETUP`，密码看屏幕，打开 [相框配网页](http://192.168.4.1)。选择「家里」「公司」或「其他」，填写网络名和密码并保存。相框重启后优先试刚保存的网络。唤醒后所有已保存网络均连接失败时，也会自动进入配网模式。
- **返回照片**。在扫码上传页或热点配网页点「返回照片」。配网热点最多开放约三分钟。设备退出后恢复照片并关闭 Wi-Fi。定时唤醒只尝试已保存的网络。

如需本机预设，将 [`sdkconfig.local.example`](sdkconfig.local.example) 复制为 `sdkconfig.local` 并填写。Windows 构建脚本自动读取该文件。直接使用 `idf.py` 时，把 `sdkconfig.local` 加到 `SDKCONFIG_DEFAULTS` 的分号分隔列表。网页保存的配置覆盖对应位置的本机预设。未设网络时会尝试读取原机保存的 Wi-Fi。`sdkconfig.local` 和构建目录由 Git 忽略，带 Wi-Fi 密码的固件只保留在本机。

## USB 串口直传照片

使用 USB 数据线连接相框，关闭占用串口的监视器。发送工具需要 Python、Pillow 和 pyserial。以下示例从仓库根目录执行。Linux 或 macOS 上显示寄语时，用 `--font` 指定本机支持相应字符的字体文件。

```powershell
python -m pip install Pillow pyserial
python firmware/tools/usb_upload.py landscape.jpg --port COM3 --caption '周末的风景'
```

脚本通过串口重新唤醒相框，从设备读取画面尺寸和色板，再自动缩放照片。默认铺满照片区并保留少量红色。使用 `--fit contain` 保留整张，使用 `--style mono` 输出纯黑白照片。寄语可填一行最多 22 字，Windows 默认使用微软雅黑绘制。相框分段接收并校验 CRC-32，刷屏和保存完成后进入深睡。USB 传图期间 Wi-Fi 关闭。

| 硬件项 | 当前证据 |
| --- | --- |
| 主控和存储 | ESP32-D0WD-V3 与 8 MiB Flash。 |
| 输入按键 | 原程序读取 GPIO34、35、39，低电平触发。固件将 GPIO34 配置为深睡唤醒源。左侧最下方按键可打开二维码，实机尝试用它退出时出现过复位。 |
| SPI 接口 | 原程序设置 CS 5、D/C 19、RESET 16、BUSY 17、SCK 18、MOSI 23。忙信号为低电平。 |
| 原机显示协议 | 原界面使用 800×480 及两路每像素 1 位的图层，通过 `0x10`、`0x13` 送图。原机版采用原厂「最新款」选择对应的黑白红全刷路径和关屏指令。 |
| 面板型号 | 实物型号和可用墨色仍未能核实。原固件可验证的黑白红工作方式是首选实机测试配置。 |

[Waveshare 7.5 英寸 B V2/V3](https://github.com/waveshareteam/e-Paper/blob/master/RaspberryPi_JetsonNano/python/lib/waveshare_epd/epd7in5b_V2.py) · [7.5 英寸 H](https://github.com/waveshareteam/e-Paper/blob/master/E-paper_Separate_Program/7in5_e-Paper_H/ESP32/EPD_7in5h.cpp) · [7.3 英寸 E Spectra 6](https://github.com/waveshareteam/e-Paper/blob/master/RaspberryPi_JetsonNano/python/lib/waveshare_epd/epd7in3e.py)

## 设备数据

分区表沿用原机两个 2 MiB 应用槽和原来的数据地址。数据分区标签为 `spiffs`，从原机镜像确认其文件系统实际为 LittleFS。程序按原格式挂载和写入 LittleFS 2.0，关闭自动格式化和自动扩容，只在其中新增 `elnk-` 相册文件。独立的 `elnk` NVS 命名空间记录当前照片与天气。上传的数据没有原图 EXIF，设备检验调色板值、长度和 CRC-32 后才送去显示。无法挂载相册分区时，网页仍可预览。 [ESP-IDF LittleFS 组件](https://components.espressif.com/components/joltwallet/littlefs)

天气默认在短时联网窗口内获取重庆主城预报，每日最多成功更新一次。定时唤醒可交替展示本机保存的两张照片。原机 RTC 时钟无有效时间时，以约 24 小时计时，时钟校对成功后使用早上 07:30。温湿度传感器还未接入新程序。

已在实机验证 LittleFS 2.0 挂载、二维码域名访问、照片和寄语上传、天气地区保存、双网络自动尝试、配网热点超时关闭，以及回到照片后关闭 Wi-Fi 并进入深睡。电池端休眠电流仍需实测，其他面板配置需结合实物验证。
