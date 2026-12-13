# MyPaper S31 日历

在主页第二屏打开「日历」。点日期看详情，左右滑动切换月份，轻触左上角年月跳转年份与月份。上下键逐日选择，确认键回到今天。日期使用系统时区。系统尚未校时时会提示设置日期。

## 离线范围

- Flash 内置 2020-01-01 至 2040-12-31。无需网络或 SD 卡，优先读取固件数据。
- 扩展包为仓库中的 `sdcard/.reader/calendar/calendar.bin`。把 calendar 文件夹复制到 SD 卡根目录下的 `.reader` 目录，设备路径应为 `/sdcard/.reader/calendar/calendar.bin`。勿在卡内再建一层 sdcard 文件夹。
- 扩展包覆盖 1900-01-01 至 2100-12-31。缺失、版本不匹配或对应日期校验失败时，扩展日期仍显示公历。换卡后重新进入日历。
- 农历、节气、干支、生肖、冲煞及宜忌由 lunar-javascript 1.7.9 预生成。每项宜忌最多保留前五条，按屏幕宽度展示。民俗内容仅供参考。
- 休、班标记取自该版本的 HolidayUtil，数据覆盖到 2027 年。未收录的年份不会推测调休。正式安排以国务院公布为准。更新数据需重新生成并发布匹配的固件和扩展包。
- 天气应用刷新后会将预报保存至 SD 卡的 `/.reader/weather/forecast.bin`。重启后日历可直接读取城市、服务商及语言匹配的缓存。天气应用在缓存满 10 分钟后再次打开会尝试更新。日历仅显示日期匹配的预报，不额外请求天气 API。

## 维护

在仓库根目录执行以下 PowerShell 命令。常规 ESP-IDF 编译直接使用预生成的文件。

```powershell
npm.cmd install --prefix tmp/calendar-libs --ignore-scripts lunar-javascript@1.7.9
$env:NODE_PATH="$PWD/tmp/calendar-libs/node_modules"
node tools/generate_calendar.cjs
python tools/subset_system_font.py --check
```

词典变化导致字体缺字时运行 `python tools/subset_system_font.py` 后再次检查。日历数据采用 16 字节格式与词典签名，每天 19 字节字段加 2 字节 CRC-16/CCITT-FALSE。扩展包按月窗口读取 64 条，最多 1344 字节。授权见 main/calendar/LICENSE。

在 Visual Studio 开发者命令提示符中运行数据一致性测试。

```bat
cl /utf-8 /std:c++17 /EHsc /Imain /Fotmp/calendar-test.obj /Fetmp/calendar-test.exe tests/calendar_test.cpp
tmp\calendar-test.exe
```
