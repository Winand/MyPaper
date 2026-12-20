# MyPaperS31 · {{VERSION}}

[简体中文](#cn) · [繁體中文](#tw) · [English](#en) · [Русский](#ru)

<a id="cn"></a>

## 简体中文 · 离线刷机包

右上角可以切换语言。首次打开会跟随浏览器语言，其他语言默认使用英语。浏览器允许本地存储时会记住选择。切换语言不会中断连接，已有日志保留原文。

适用设备：无名科技 Metalio-E-INK4-Plus / MyPaperS31，ESP32-S31，16 MB Flash。不适用于 MyPaperP4 或其他型号。

### 使用

1. 完整解压发布包，用电脑上的 **Chrome 或 Edge 双击打开 `Firmware Flasher - 刷机工具.html`**。HTML 已包含全部固件和烧录库，无需网络、Python、ESP-IDF 或本地服务器。不能在压缩包预览器、微信内置浏览器中使用。
2. 用 USB 数据线连接阅读器，关闭 VS Code/其他软件的串口监视器。网页点击「连接设备」，选择实际的 USB 串口。
3. 网页会识别 ESP32-S31、确认 16 MB Flash 并读取设备分区表。连接和预检查不会写入 Flash。
4. 选择安装方式，核对页面写入清单，点击「开始烧录」，等待写入及 MD5 校验完成。
5. 成功后尝试自动重启。若已提示校验成功但未启动，请松开 BOOT 后按 RESET 或重新上电；这种复位问题不会被误报为写入失败。

当前浏览器必须提供 Web Serial API。找不到串口时检查数据线、USB 转接器、系统驱动和串口占用。连接失败可按住 BOOT，短按 RESET，松开 BOOT，然后在网页选「已手动进入下载模式」重试。

### 三种安装方式

- **更新主系统（默认）**：只写 0x10000 的主系统。设备必须已有匹配的双固件分区表；保留 NVS 设置、模拟器和 OTA 启动选择。若当前启动选择指向模拟器，可从模拟器菜单返回主系统。
- **首次安装 / 修复安装**：写引导程序、分区表、主系统和初始 OTA 数据，默认同时安装模拟器，可取消勾选。恢复从主系统启动，不整片擦除；目标写入范围内的旧固件/旧分区数据会被覆盖。固定 NVS 区域不写入，原系统设置是否兼容取决于旧固件。
- **仅更新模拟器**：只写 0x810000 的模拟器。必须已有匹配分区表，不写主系统、引导程序、分区表或 OTA 数据。

刷机不操作 SD 卡。包内不包含个人 NVS 备份、Wi-Fi 凭据、书籍、音乐、地图、ROM 或 SD 字体。SD 卡目录和字体配置请参照项目 README；游戏 ROM 放在 `/roms/`，自行准备。

### 原始固件地址

| 文件 | 地址 | 所属范围 |
| --- | --- | --- |
| firmware/bootloader.bin | 0x2000 | 0x2000–0x7fff |
| firmware/partition-table.bin | 0x8000 | 0x8000–0x8fff |
| firmware/MyPaperS31.bin | 0x10000 | factory，8 MB |
| firmware/MyPaperEmulatorS31.bin | 0x810000 | emulator，4 MB |
| firmware/ota_data_initial.bin | 0xC10000 | otadata，8 KB；恢复默认主系统启动 |

不要将主系统镜像烧入模拟器分区，也不要把单独的主系统镜像当作地址 0 的合并固件。网页自动使用正确地址。

`manifest.json` 记录镜像身份、各文件大小、地址和 SHA-256 / MD5；`SHA256SUMS.txt` 包含发布文件的 SHA-256。HTML 自带数据，每次打开会先检查包内固件 SHA-256 / MD5，写完每个文件还会对设备 Flash 做 MD5 校验。

烧录采用官方 esptool-js 0.7.1 及其 ESP32-S31 stub。UI、离线数据、地址约束和升级流程由本项目提供；相关许可证及官方来源见 `licenses/`。HTML 是固件快照，替换外部 `.bin` 不会改变 HTML 内的固件，更新发布包应重新运行打包脚本。

### 出错

烧录中不要拔线、关闭网页或让电脑休眠。失败时网页保留错误和可导出的日志；不会把失败当作成功，也不会在写入失败后主动复位。检查连接、降低速率并进入下载模式后重试。公开包不支持已启用安全启动/Flash 加密或受限下载模式的设备，也不更改任何 eFuse。

本地打包、文件验证和浏览器流程可以自动检查；实际 USB 烧录及设备启动仍需在对应硬件上验证。

---

<a id="tw"></a>

## 繁體中文 · 離線刷機包

僅適用於無名科技 Metalio-E-INK4-Plus / MyPaperS31（ESP32-S31、16 MB Flash）。不適用於 MyPaperP4、其他型號或已啟用安全啟動、Flash 加密或受限下載模式的裝置。工具不會更改 eFuse。

### 操作步驟

1. 完整解壓縮，用支援 Web Serial 的電腦版 Chrome 或 Edge 開啟 `Firmware Flasher - 刷机工具.html`。請勿使用壓縮檔預覽或微信內建瀏覽器。網頁已內建韌體和燒錄程式庫，無需網路、Python、ESP-IDF 或伺服器。
2. 右上角可切換語言，連線與進度會保留。首次依瀏覽器語言選擇，其他語言預設為英文。允許本機儲存時會記住選擇，既有記錄保留原文。
3. 使用 USB 資料線連接閱讀器，關閉 VS Code 等軟體的序列埠監視器。按「連接裝置」並選擇閱讀器的 USB 序列埠。工具會檢查晶片、容量及分割表，此時不會寫入 Flash。
4. 選擇安裝方式，核對寫入清單後按「開始燒錄」。等候寫入及 MD5 驗證完成，期間請勿拔線、關閉網頁或讓電腦休眠。
5. 驗證成功後會嘗試自動重啟。若未啟動，請放開 BOOT 後按 RESET 或重新供電。重啟失敗不影響已驗證的寫入結果。

### 安裝方式

- **更新主系統**（預設）僅寫入 0x10000，需要相符的雙韌體分割表，保留 NVS 設定、模擬器和 OTA 啟動選擇。若啟動模擬器，可透過選單返回主系統。
- **首次安裝 / 修復安裝** 寫入開機載入程式、分割表、主系統及初始 OTA 資料，恢復主系統啟動。模擬器預設勾選，可取消。目標範圍內的舊資料會被覆寫，不會整片清除或寫入固定 NVS 區域。舊設定相容性取決於原韌體。
- **僅更新模擬器** 需要相符的分割表，只寫入 0x810000，保留主系統、開機載入程式、分割表及 OTA 資料。

### 故障排除與檔案

找不到序列埠時，檢查線材、轉接器、驅動程式與序列埠佔用情形。連接失敗時按住 BOOT、短按 RESET、放開 BOOT，選「已手動進入下載模式」重試。寫入失敗時不會自動重啟。可儲存記錄、換短線並降低速率後重試。

工具不操作 SD 卡。包內不含個人 NVS 備份、Wi-Fi 憑證、書籍、音樂、地圖、ROM 或 SD 字型。SD 卡與字型設定請見 README，自備遊戲 ROM 放在 `/roms/`。

| 檔案 | 位址 | 範圍 |
| --- | --- | --- |
| firmware/bootloader.bin | 0x2000 | 0x2000–0x7fff |
| firmware/partition-table.bin | 0x8000 | 0x8000–0x8fff |
| firmware/MyPaperS31.bin | 0x10000 | factory，8 MB |
| firmware/MyPaperEmulatorS31.bin | 0x810000 | emulator，4 MB |
| firmware/ota_data_initial.bin | 0xC10000 | otadata，8 KB；恢復主系統啟動 |

網頁自動選擇位址。請勿將主系統映像檔寫入模擬器分割區或位址 0。啟動時驗證內建映像檔的 SHA-256 及 MD5，寫入後逐一驗證 Flash MD5。`manifest.json` 記錄映像檔資訊、大小、位址與驗證值，`SHA256SUMS.txt` 列出發布檔案的 SHA-256。HTML 內建韌體副本，更換外部 BIN 不會更新網頁，需重新打包。使用 esptool-js 0.7.1 和 ESP32-S31 stub，授權與來源見 `licenses/`。自動測試無法取代實機燒錄與啟動驗證。

---

<a id="en"></a>

## English · Offline flasher

For Metalio-E-INK4-Plus / MyPaperS31 only (ESP32-S31, 16 MB flash). MyPaperP4, other models and devices with secure boot, flash encryption or restricted download mode are unsupported. The tool leaves eFuses unchanged.

### Flash your reader

1. Extract the entire archive. Open `Firmware Flasher - 刷机工具.html` in desktop Chrome or Edge with Web Serial support. Avoid archive previews and the WeChat browser. Firmware and libraries are embedded. No network, server, Python or ESP-IDF setup is needed.
2. Select a language at the top right. The first visit uses your browser language, with English as the fallback. The browser remembers your choice if local storage is available. Switching keeps the connection, progress and existing log entries intact.
3. Connect the reader with a USB data cable. Close serial monitors, including VS Code. Click **Connect** and select the reader’s USB serial port. The tool checks the chip, capacity and partition table without writing to flash.
4. Choose a mode, review the write plan and click **Start flashing**. Keep USB connected, the page open and the computer awake until writing and MD5 verification finish.
5. The tool attempts a restart after verification. If the reader stays in download mode, release BOOT and press RESET or power cycle it. A reset warning does not invalidate a verified write.

### Choose a mode

- **Update main system** (default) writes only the system at 0x10000. Requires the matching dual firmware layout. Preserves NVS settings, the emulator and OTA boot selection. If the emulator starts, use its menu to return to the main system.
- **First install / Repair** writes the bootloader, partition table, system and initial OTA data to restore main system boot. The emulator is selected by default and can be unchecked. All data in the target ranges is overwritten. There is no full erase. The fixed NVS area is preserved, but compatibility depends on the previous firmware.
- **Update emulator only** requires matching partitions and writes only at 0x810000. The system, bootloader, partition table and OTA data remain unchanged.

### Troubleshooting and files

If the port is missing, check the cable, adapter, drivers and other apps using the port. If connection fails, hold BOOT, briefly press RESET, release BOOT and select **Entered manually** before reconnecting. A failed write does not trigger a reset. Save the log, try a shorter cable and lower the baud rate.

The tool leaves the SD card untouched. The package excludes personal NVS backups, Wi-Fi credentials, books, music, maps, ROMs and SD fonts. See the README for SD and font setup. Place your own game ROMs in `/roms/`.

| File | Address | Range |
| --- | --- | --- |
| firmware/bootloader.bin | 0x2000 | 0x2000–0x7fff |
| firmware/partition-table.bin | 0x8000 | 0x8000–0x8fff |
| firmware/MyPaperS31.bin | 0x10000 | factory, 8 MB |
| firmware/MyPaperEmulatorS31.bin | 0x810000 | emulator, 4 MB |
| firmware/ota_data_initial.bin | 0xC10000 | otadata, 8 KB, main system boot |

The page selects addresses automatically. Never write the system image into the emulator slot or flash it at address 0 as a merged image. The page checks embedded SHA-256 and MD5 hashes on load and verifies flash MD5 after each write. See `manifest.json` for image identities, sizes, addresses and hashes, and `SHA256SUMS.txt` for release checksums. Rebuild the package to change the embedded firmware. Replacing external BIN files alone has no effect. See `licenses/` for esptool-js 0.7.1 and ESP32-S31 stub sources and licenses. Automated checks still require a separate flash and boot test on real hardware.

---

<a id="ru"></a>

## Русский · Автономная прошивка

Только для Metalio-E-INK4-Plus / MyPaperS31 (ESP32-S31, 16 МБ Flash). Пакет не подходит для MyPaperP4, других моделей и устройств с безопасной загрузкой, шифрованием Flash или ограниченным режимом загрузки. Программа не меняет eFuse.

### Как прошить ридер

1. Полностью распакуйте архив. Откройте `Firmware Flasher - 刷机工具.html` в Chrome или Edge на компьютере с поддержкой Web Serial. Не запускайте файл в окне архиватора или браузере WeChat. Прошивка и библиотеки встроены. Интернет, сервер, Python и ESP-IDF не нужны.
2. Выберите язык в правом верхнем углу. При первом запуске используется язык браузера. Если он не поддерживается, откроется английская версия. Выбор сохраняется, если доступно локальное хранилище. Смена языка сохраняет подключение, ход записи и прежние сообщения журнала.
3. Подключите ридер USB-кабелем для передачи данных. Закройте мониторы порта, включая VS Code. Нажмите **Подключить** и выберите USB-порт ридера. Программа проверит чип, объём памяти и таблицу разделов без записи во Flash.
4. Выберите режим, проверьте список образов и нажмите **Начать запись**. До завершения записи и проверки MD5 не отключайте кабель, не закрывайте страницу и не переводите компьютер в спящий режим.
5. После проверки программа попробует перезапустить ридер. Если он не запустился, отпустите BOOT и нажмите RESET или выключите и снова включите питание. Ошибка перезапуска не отменяет успешную проверку записи.

### Режимы установки

- **Обновить систему** (по умолчанию) записывает только систему по адресу 0x10000. Нужна совместимая разметка для двух прошивок. Настройки NVS, эмулятор и выбор загрузки OTA сохраняются. Если запустился эмулятор, вернитесь в систему через его меню.
- **Установка / восстановление** записывает загрузчик, таблицу разделов, систему и начальные данные OTA для запуска основной системы. Эмулятор выбран по умолчанию, флажок можно снять. Данные в целевых областях будут перезаписаны. Полного стирания нет. Область NVS сохраняется, совместимость настроек зависит от прежней прошивки.
- **Обновить только эмулятор** требует совместимой разметки и записывает только эмулятор по адресу 0x810000. Система, загрузчик, таблица разделов и данные OTA сохраняются.

### Устранение неполадок и файлы

Если порт не виден, проверьте кабель, адаптер, драйверы и закройте программы, занявшие порт. При сбое подключения удерживайте BOOT, кратко нажмите RESET, отпустите BOOT и выберите **Включён вручную**. Подключитесь снова. При ошибке записи автоматического перезапуска не будет. Сохраните журнал, попробуйте короткий кабель и меньшую скорость.

SD-карта остаётся без изменений. Пакет не содержит личных копий NVS, данных доступа Wi-Fi, книг, музыки, карт, ROM и шрифтов для SD. Настройка карты и шрифтов описана в README. Поместите свои игровые ROM в `/roms/`.

| Файл | Адрес | Область |
| --- | --- | --- |
| firmware/bootloader.bin | 0x2000 | 0x2000–0x7fff |
| firmware/partition-table.bin | 0x8000 | 0x8000–0x8fff |
| firmware/MyPaperS31.bin | 0x10000 | factory, 8 MB |
| firmware/MyPaperEmulatorS31.bin | 0x810000 | emulator, 4 MB |
| firmware/ota_data_initial.bin | 0xC10000 | otadata, 8 KB, запуск системы |

Страница выбирает адреса автоматически. Не записывайте образ системы в раздел эмулятора или по адресу 0 как объединённый образ. При открытии проверяются SHA-256 и MD5 встроенных образов, после записи каждого файла проверяется MD5 во Flash. В `manifest.json` указаны образы, размеры, адреса и контрольные суммы, в `SHA256SUMS.txt` — SHA-256 файлов выпуска. Для обновления встроенной прошивки пересоберите пакет. Замена внешних BIN-файлов не изменит HTML. Источники и лицензии esptool-js 0.7.1 и ESP32-S31 stub находятся в `licenses/`. После автоматических тестов проверьте запись и запуск на реальном устройстве.
