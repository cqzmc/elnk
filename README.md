# elnk 电子墨水屏相框

[![Firmware build](https://github.com/cqzmc/elnk/actions/workflows/firmware.yml/badge.svg)](https://github.com/cqzmc/elnk/actions/workflows/firmware.yml)

elnk 把 ESP32 和 7.5 英寸墨水屏变成一台局域网相框。按键唤醒后，用手机扫屏幕上的二维码，选择照片、调整构图和寄语，预览后刷到屏上。上传服务运行在 ESP32 上，深睡时照片仍留在屏上。

- **照片与天气**。照片默认铺满画面，可以选择纯黑白或少量彩色点缀。左下角显示寄语，右下角显示所选地区的天气和图标。
- **Wi-Fi 切换**。相框记住家里、公司和其他三组网络，唤醒时优先连接最近成功的网络。换路由器时可通过临时热点重新配网。
- **局域网和 USB 传图**。扫码访问 `http://esp32elnk.local:8080`，也可通过 USB 串口发送照片。网页在手机上完成图像转换，相框接收的是屏幕尺寸的位图。

实机开发使用经典 ESP32、8 MiB Flash 和 800 × 480 黑白红面板。仓库也提供仅网页预览的配置和若干其他面板配置，接线与时序请以实际面板为准。

## 宣传效果图

### 墨水屏显示

![白色墨水屏相框显示山水照片，底部配有寄语和天气](assets/promo/elnk-display.png)

### 浏览器传图

![手机浏览器预览照片并发送到墨水屏相框的示意图](assets/promo/elnk-web-upload.png)

## 构建与使用

安装 ESP-IDF 5.5.5，克隆本仓库，从 [`firmware/README.md`](firmware/README.md) 选择面板、构建固件、为新板初始化相册或升级现有设备。手机与相框接入同一局域网后即可扫码。地区天气由 [Open-Meteo](https://open-meteo.com/) 提供。

公开源码可以在空白配置下构建。实机备份、照片、本地网络设置和编入凭据的固件应保存在本机，提交前请检查待提交文件。

## 许可证

本项目源码采用 [MIT](LICENSE) 许可证。ESP-IDF、组件和参考资料按各自上游许可使用，详见 [第三方说明](THIRD_PARTY.md)。
