// Aspia+ -- SPDX-License-Identifier: GPL-3.0-or-later
#ifndef HOST_KES_NOTIFICATIONS_H
#define HOST_KES_NOTIFICATIONS_H
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

// Localized messages are evidence of a past notification only. Never infer
// consent, live product health or a restart request from a generic update.
namespace host::kes {
inline std::wstring normalized(std::wstring_view raw) {
    std::wstring text;
    for (wchar_t ch : raw) {
        if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
        if (ch >= L'А' && ch <= L'Я') ch += L'а' - L'А';
        if (ch == L'Ё' || ch == L'ё') ch = L'е';
        if (ch <= L' ' || ch == 160) {
            if (text.empty() || text.back() == L' ') continue;
            ch = L' ';
        }
        text.push_back(ch);
    }
    return text;
}
inline bool provider(std::wstring_view name) {
    const auto text = normalized(name);
    constexpr std::wstring_view prefix = L"kaspersky endpoint security";
    return text.compare(0, prefix.size(), prefix) == 0 &&
        (text.size() == prefix.size() || text[prefix.size()] == L' ');
}
enum class Notice { None, Approval, Restart, Installed, Declined, Failed, Available };
inline Notice classify(std::wstring_view raw) {
    const auto s = normalized(raw);
    const auto any = [&](std::initializer_list<const wchar_t*> patterns) {
        for (auto* p : patterns) if (s.find(p) != std::wstring::npos) return true;
        return false;
    };
    if (!any({L"обновление модул", L"обновления модул", L"обновлений модул", L"обновление программ",
              L"обновления программ", L"обновление приложени", L"обновления приложени",
              L"application update", L"module update", L"update of application modules",
              L"updating application modules", L"обновление kaspersky endpoint security", L"обновления kaspersky endpoint security",
              L"обновлены модули программы", L"установки обновления необходимо перезагрузить",
              L"для завершения обновления перезагрузите", L"для завершения обновления требуется перезагрузка",
              L"подтвердите установку обновления", L"confirm installation of the update",
              L"update of the application", L"application modules have been updated"}) ||
        any({L"обновление баз", L"обновления баз", L"database update", L"updating databases",
             L"объект:", L"object:", L":\\", L"http://", L"https://"})) return Notice::None;
    if (any({L"не требуется", L"не нужно", L"не нужно перезагружать", L"может потребоваться",
             L"not required", L"no restart", L"no reboot", L"may require", L"may be required", L"do not restart", L"no approval", L"not necessary",
             L"does not require", L"не требует", L"не перезагружайте", L"не нужно подтверждать", L"не нужна", L"необходимости нет"})) return Notice::None;
    if (any({L"отклонено", L"отменена", L"отменено", L"declined", L"rejected", L"canceled",
             L"cancelled"})) return Notice::Declined;
    if (any({L"не удалось установить", L"ошибка установки", L"installation failed",
             L"failed to install", L"update failed"})) return Notice::Failed;
    if (any({L"требуется перезагруз", L"требует перезагруз", L"нужно перезагруз", L"необходимо перезагруз", L"перезагрузите компьютер",
             L"перезагрузите устройство", L"перезагрузка необходима", L"restart is required",
             L"reboot is required", L"restart required", L"reboot required", L"restart the computer",
             L"restart your computer", L"restart the device", L"restart your device",
             L"must restart", L"requires a restart", L"requires a reboot"})) return Notice::Restart;
    if (any({L"подтвердите установку", L"подтвердить установку", L"требуется подтверждение",
             L"ожидает подтверждения", L"требуется согласие", L"примите условия",
             L"approval required", L"approval is required", L"pending approval", L"requires approval",
             L"awaiting confirmation", L"confirm the installation", L"confirm installation",
             L"accept the terms"})) return Notice::Approval;
    if (any({L"успешно установлено", L"обновление установлено", L"успешно обновлены модули программы", L"установка завершена",
             L"модулей программы установлено", L"installed successfully", L"successfully installed",
             L"update has been installed", L"installation completed"})) return Notice::Installed;
    if (any({L"доступно обновление", L"доступно новое обновление", L"update is available",
             L"update available"})) return Notice::Available;
    return Notice::None;
}
struct Record {
    Notice kind = Notice::None;
    int64_t time = 0;
    uint32_t id = 0;
    unsigned channel = 0;
};
struct History {
    Record update, restart;
    bool partial = false;
    void add(Record event, int64_t now, int64_t boot) {
        if (event.kind == Notice::None || event.time <= 0 || event.time > now) return;
        // The latest explicit update outcome supersedes earlier approval prompts.
        // Installation alone does not demonstrate that a reboot took place.
        if (event.kind == Notice::Restart && event.time > boot && event.time > restart.time)
            restart = event;
        if (event.time > update.time) update = event;
    }
};
}
#endif
