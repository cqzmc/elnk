# 第三方说明

- [ESP-IDF](https://github.com/espressif/esp-idf) 和 [Espressif mDNS](https://components.espressif.com/components/espressif/mdns) 使用 Apache-2.0 许可证。构建时获取组件，版本见 [`dependencies.lock`](firmware/dependencies.lock)。
- [esp_littlefs](https://github.com/joltwallet/esp_littlefs) 使用 MIT 许可证，其 LittleFS 上游使用 BSD-3-Clause 许可证。构建时获取组件，并保留上游许可证。
- 面板配置参考 Waveshare 团队公开的示例，包括 [7.5 英寸 B V2](https://github.com/waveshareteam/e-Paper/blob/master/RaspberryPi_JetsonNano/python/lib/waveshare_epd/epd7in5b_V2.py)、[7.5 英寸 H](https://github.com/waveshareteam/e-Paper/blob/master/E-paper_Separate_Program/7in5_e-Paper_H/ESP32/EPD_7in5h.cpp) 和 [7.3 英寸 E](https://github.com/waveshareteam/e-Paper/blob/master/RaspberryPi_JetsonNano/python/lib/waveshare_epd/epd7in3e.py)。示例的许可信息见各文件头。此项目面板驱动使用相应控制器的寄存器配置与内置刷新波形。
