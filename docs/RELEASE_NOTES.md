# MyPaperS31 · 下载指南 / 下載指南 / Downloads / Загрузки

Metalio-E-INK4-Plus · ESP32-S31 · 16 MB Flash

[简体中文](#cn) · [繁體中文](#tw) · [English](#en) · [Русский](#ru)

<a id="cn"></a>

## 简体中文

支持俄语界面和中英俄键盘。电量测试可手动启停、设置终止电量，每分钟保存一次 CSV 采样。改进了 USB 传输退出判断、电量显示和语音转写错误提示。

**首次安装建议下载两个包。** 已配置好 SD 卡、只升级系统时，通常只需要离线刷机包。

| 下载 | 用途 | 操作 |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | 离线刷机包，含主系统、模拟器、刷机工具和四语说明 | 解压到电脑，用桌面版 Chrome 或 Edge 打开 `MyPaperS31/Firmware Flasher - 刷机工具.html`，通过 USB 烧录。 |
| [MyPaperS31-sdcard.zip][sd] | SD 卡首刷预置包，含字体、拼音词库、简繁转换数据、扩展日历和蓝牙模块固件 | 直接解压到 SD 卡根目录。确认隐藏目录 `.reader/` 与 `fonts/` 在同一级，外面不要再套一层文件夹。 |

首次刷机选择「首次安装 / 修复安装」。已有匹配分区表时，可选「更新主系统」。刷机工具不会写入 SD 卡。详见[四语使用说明][guide]。

已有数据的 SD 卡请先备份，按需合并，避免覆盖个人文件。**`BH1098-dongle-ota.bin` 仅供蓝牙模块升级，请勿作为 S31 主固件烧录。**

<a id="tw"></a>

## 繁體中文

支援俄語介面和中英俄鍵盤。電量測試可手動啟停、設定終止電量，每分鐘儲存一次 CSV 取樣。改善了 USB 傳輸退出判斷、電量顯示和語音轉寫錯誤提示。

**首次安裝建議下載兩個壓縮檔。** 若 SD 卡已設定完成，只更新系統時，通常只需下載離線刷機包。

| 下載 | 用途 | 操作 |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | 離線刷機包，含主系統、模擬器、刷機工具及四語說明 | 解壓縮至電腦，以電腦版 Chrome 或 Edge 開啟 `MyPaperS31/Firmware Flasher - 刷机工具.html`，透過 USB 燒錄。 |
| [MyPaperS31-sdcard.zip][sd] | SD 卡初始資源包，含字型、拼音詞庫、簡繁轉換資料、擴充日曆及藍牙模組韌體 | 直接解壓縮至 SD 卡根目錄。確認隱藏目錄 `.reader/` 與 `fonts/` 位於同一層，外面不要多一層資料夾。 |

首次燒錄選「首次安裝 / 修復安裝」。分割表相符時可選「更新主系統」。刷機工具不會寫入 SD 卡。詳見[四語使用說明][guide]。

SD 卡若已有資料，請先備份並依需求合併，避免覆寫個人檔案。**`BH1098-dongle-ota.bin` 僅供藍牙模組更新，請勿當作 S31 主韌體燒錄。**

<a id="en"></a>

## English

Includes a Russian interface and configurable Chinese, English and Russian keyboards. Start and stop battery tests manually or set a cutoff level. Samples are saved to CSV every minute. USB eject detection, battery indicators and transcription errors have also been improved.

**Download both archives for first-time setup.** If your SD card is already set up, a system update usually requires only the offline flasher.

| Download | Contents | Where to extract |
| --- | --- | --- |
| [MyPaperS31-offline.zip][flash] | Main firmware, emulator, offline flasher and multilingual guide | Extract on your computer. Open `MyPaperS31/Firmware Flasher - 刷机工具.html` in desktop Chrome or Edge and flash over USB. |
| [MyPaperS31-sdcard.zip][sd] | Font, Pinyin dictionary, Chinese script conversion data, extended calendar and Bluetooth module firmware | Extract directly to the SD card root. The hidden `.reader/` folder and `fonts/` should sit side by side, with no extra parent folder. |

Choose **First install / Repair** for the initial installation or **Update main system** if the partition layout already matches. The flasher leaves the SD card untouched. See the [user guide][guide].

Back up an existing card and merge only the files you need. **Use `BH1098-dongle-ota.bin` only to update the Bluetooth module. Never flash it as S31 system firmware.**

<a id="ru"></a>

## Русский

Добавлены русский интерфейс и настраиваемые клавиатуры для китайского, английского и русского языков. Тест батареи можно запускать и останавливать вручную или задать порог заряда. Данные сохраняются в CSV каждую минуту. Улучшены определение извлечения USB-накопителя, индикатор заряда и сообщения об ошибках распознавания речи.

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
