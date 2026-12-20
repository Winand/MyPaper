#pragma once
#include "ui/UiLocale.h"

namespace calendar_locale {
inline bool chinese() {
    const auto lang = ui_locale::get();
    return lang == ui_locale::Language::SimplifiedChinese ||
           lang == ui_locale::Language::TraditionalChinese;
}
inline bool traditional() {
    return ui_locale::get() == ui_locale::Language::TraditionalChinese;
}
// Monday is day 0 in the calendar grid.
inline const char *weekday(int i) {
    constexpr const char *zh[] = {"一","二","三","四","五","六","日"};
    constexpr const char *en[] = {"Mon","Tue","Wed","Thu","Fri","Sat","Sun"};
    constexpr const char *ru[] = {"Пн","Вт","Ср","Чт","Пт","Сб","Вс"};
    if (ui_locale::get() == ui_locale::Language::Russian) return ru[i];
    return chinese() ? zh[i] : en[i];
}
inline std::string month(int m) {
    constexpr const char *en[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    constexpr const char *ru[] = {"янв","фев","мар","апр","май","июн","июл","авг","сен","окт","ноя","дек"};
    if (ui_locale::get() == ui_locale::Language::Russian) return ru[m-1];
    return chinese() ? std::to_string(m)+"月" : en[m-1];
}
inline std::string month_day(int m,int d) {
    if (ui_locale::get() == ui_locale::Language::Russian) return std::to_string(d)+" "+month(m);
    return month(m) + (chinese() ? "" : " ") + std::to_string(d) + (chinese() ? "日" : "");
}
inline std::string date(int m,int d,int i) {
    return month_day(m,d) + (chinese() ? "    星期" : "    ") + weekday(i);
}
inline std::string lunar_month(std::string name) {
    if (traditional()) {
        if (name == "腊月") return "臘月";
        if (name.compare(0, sizeof("闰")-1, "闰") == 0) name.replace(0, sizeof("闰")-1, "閏");
    }
    return name;
}
} // namespace calendar_locale
