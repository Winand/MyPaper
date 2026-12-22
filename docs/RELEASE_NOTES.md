# MyPaperS31 · 下载指南 / 下載指南 / Downloads / Загрузки

Metalio-E-INK4-Plus · ESP32-S31 · 16 MB Flash

[简体中文](#cn) · [繁體中文](#tw) · [English](#en) · [Русский](#ru)

<a id="cn"></a>

## 简体中文

**v1.1.0 更新**

- 书架支持分组、批量管理、搜索和排序，可添加 OPDS 书库并搜索、下载书籍。
- 支持打开 FB2.ZIP 书籍，解压内容缓存在 SD 卡。
- 改进 BQ27220 电量显示，缓存摄像头和 4G 基带检测结果。可在「关于本机」重新检测硬件。
- 增加 4G 断线自动恢复和短信增量同步。升级后首次打开短信可能需要完整读取一次。

**首次安装建议下载两个包。** 已配置好 SD 卡、只升级系统时，通常只需要离线刷机包。

| 下载 | 用途 | 操作 |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | 离线刷机包，含主系统、模拟器、刷机工具和四语说明 | 解压到电脑，用桌面版 Chrome 或 Edge 打开 `MyPaperS31/Firmware Flasher - 刷机工具.html`，通过 USB 烧录。 |
| [MyPaperS31-sdcard.zip][sd] | SD 卡首刷预置包，含字体、拼音词库、简繁转换数据、扩展日历和蓝牙模块固件 | 直接解压到 SD 卡根目录。确认隐藏目录 `.reader/` 与 `fonts/` 在同一级，外面不要再套一层文件夹。 |

首次刷机选择「首次安装 / 修复安装」。已有匹配分区表时，可选「更新主系统」。刷机工具不会写入 SD 卡。详见[四语使用说明][guide]。

已有数据的 SD 卡请先备份，按需合并，避免覆盖个人文件。**`BH1098-dongle-ota.bin` 仅供蓝牙模块升级，请勿作为 S31 主固件烧录。**

<a id="tw"></a>

## 繁體中文

**v1.1.0 更新**

- 書架支援分組、批次管理、搜尋和排序，可新增 OPDS 書庫並搜尋、下載書籍。
- 支援開啟 FB2.ZIP 書籍，解壓縮內容快取於 SD 卡。
- 改善 BQ27220 電量顯示，快取相機與 4G 數據機的偵測結果。可在「關於本機」重新偵測硬體。
- 新增 4G 斷線自動復原及簡訊增量同步。升級後首次開啟簡訊可能需要完整讀取一次。

**首次安裝建議下載兩個壓縮檔。** 若 SD 卡已設定完成，只更新系統時，通常只需下載離線刷機包。

| 下載 | 用途 | 操作 |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | 離線刷機包，含主系統、模擬器、刷機工具及四語說明 | 解壓縮至電腦，以電腦版 Chrome 或 Edge 開啟 `MyPaperS31/Firmware Flasher - 刷机工具.html`，透過 USB 燒錄。 |
| [MyPaperS31-sdcard.zip][sd] | SD 卡初始資源包，含字型、拼音詞庫、簡繁轉換資料、擴充日曆及藍牙模組韌體 | 直接解壓縮至 SD 卡根目錄。確認隱藏目錄 `.reader/` 與 `fonts/` 位於同一層，外面不要多一層資料夾。 |

首次燒錄選「首次安裝 / 修復安裝」。分割表相符時可選「更新主系統」。刷機工具不會寫入 SD 卡。詳見[四語使用說明][guide]。

SD 卡若已有資料，請先備份並依需求合併，避免覆寫個人檔案。**`BH1098-dongle-ota.bin` 僅供藍牙模組更新，請勿當作 S31 主韌體燒錄。**

<a id="en"></a>

## English

**New in v1.1.0**

- Group, search, sort and manage books in batches. Add OPDS catalogs to find and download books.
- Open FB2.ZIP books with an SD card extraction cache.
- Improved BQ27220 battery readings and faster startup with cached camera and 4G modem detection. Rescan hardware from About Device.
- Added automatic 4G recovery and incremental SMS sync. The first inbox refresh after upgrading may require a full scan.

**Download both archives for first-time setup.** If your SD card is already set up, a system update usually requires only the offline flasher.

| Download | Contents | Where to extract |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | Main firmware, emulator, offline flasher and multilingual guide | Extract on your computer. Open `MyPaperS31/Firmware Flasher - 刷机工具.html` in desktop Chrome or Edge and flash over USB. |
| [MyPaperS31-sdcard.zip][sd] | Font, Pinyin dictionary, Chinese script conversion data, extended calendar and Bluetooth module firmware | Extract directly to the SD card root. The hidden `.reader/` folder and `fonts/` should sit side by side, with no extra parent folder. |

Choose **First install / Repair** for the initial installation or **Update main system** if the partition layout already matches. The flasher leaves the SD card untouched. See the [user guide][guide].

Back up an existing card and merge only the files you need. **Use `BH1098-dongle-ota.bin` only to update the Bluetooth module. Never flash it as S31 system firmware.**

<a id="ru"></a>

## Русский

**Что нового в v1.1.0**

- Добавлены группы книг, массовые операции, поиск и сортировка. В каталогах OPDS можно искать и скачивать книги.
- Книги FB2.ZIP распаковываются в кэш на SD-карте.
- Улучшена индикация заряда BQ27220. Для ускорения запуска сохраняются результаты проверки камеры и модема 4G. Повторная проверка доступна в разделе «Об устройстве».
- Добавлены автоматическое восстановление связи 4G и синхронизация новых SMS. При первом открытии после обновления может потребоваться полное чтение сообщений.

**Для первой установки скачайте оба архива.** Если SD-карта уже подготовлена, для обновления системы обычно достаточно архива с прошивкой.

| Скачать | Содержимое | Куда распаковать |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | Основная система, эмулятор, автономная программа прошивки и инструкция на четырёх языках | Распакуйте на компьютере. Откройте `MyPaperS31/Firmware Flasher - 刷机工具.html` в Chrome или Edge на ПК и запишите прошивку через USB. |
| [MyPaperS31-sdcard.zip][sd] | Шрифт, словарь пиньинь, данные для преобразования китайской письменности, расширенный календарь и прошивка модуля Bluetooth | Распакуйте в корень SD-карты. Скрытая папка `.reader/` и папка `fonts/` должны находиться рядом, без дополнительной родительской папки. |

При первой установке выберите **Установка / восстановление**. Если разметка уже совпадает, выберите **Обновить систему**. Программа не меняет содержимое SD-карты. Подробнее см. в [инструкции][guide].

Если на карте уже есть данные, сделайте резервную копию и перенесите только нужные файлы. **Файл `BH1098-dongle-ota.bin` предназначен только для модуля Bluetooth. Не записывайте его как системную прошивку S31.**

[flash]: https://github.com/mzhBIT/MyPaperS31/releases/latest/download/MyPaperS31-offline.zip
[sd]: https://github.com/mzhBIT/MyPaperS31/releases/latest/download/MyPaperS31-sdcard.zip
[guide]: ../tools/web-flasher/USER_GUIDE.md
