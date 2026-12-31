//
// Aspia Project
// Copyright (C) 2016-2024 Dmitry Chapyshev <dmitry@aspia.ru>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//

#include "host/ui/settings_util.h"

#include "base/settings/json_settings.h"
#include "base/logging.h"
#include "host/system_settings.h"
#include "host/settings_transfer.h"

#include <QAbstractButton>
#include <QMessageBox>

namespace host {

//--------------------------------------------------------------------------------------------------
// static
bool SettingsUtil::importFromFile(const std::filesystem::path& path, bool silent, QWidget* parent)
{
    std::filesystem::path target_path = SystemSettings().filePath();

    LOG(LS_INFO) << "Import settings from '" << path << "' to '" << target_path << "'";

    bool result = copySettings(path, target_path, true, false, silent, parent);

    if (!silent && result)
    {
        QMessageBox::information(parent,
                                 tr("Information"),
                                 tr("The configuration was successfully imported."),
                                 QMessageBox::Ok);
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
// static
bool SettingsUtil::exportToFile(const std::filesystem::path& path, bool silent, QWidget* parent, bool portable)
{
    std::filesystem::path source_path = SystemSettings().filePath();

    LOG(LS_INFO) << "Export settings from '" << source_path << "' to '" << path << "'";

    bool result = copySettings(source_path, path, false, portable, silent, parent);

    if (!silent && result)
    {
        QMessageBox::information(parent,
                                 tr("Information"),
                                 tr("The configuration was successfully exported."),
                                 QMessageBox::Ok);
    }

    return result;
}

//--------------------------------------------------------------------------------------------------
// static
bool SettingsUtil::copySettings(const std::filesystem::path& source_path,
                                const std::filesystem::path& target_path,
                                bool importing, bool portable,
                                bool silent,
                                QWidget* parent)
{
    std::error_code error_code;
    using Json = base::JsonSettings;
    using Map = Json::Map;
    auto fail = [&](const QString& text) {
        LOG(LS_ERROR) << "Settings transfer rejected";
        if (!silent) QMessageBox::warning(parent, tr("Warning"), text);
        return false;
    };
    const QString invalid = tr("Unable to read the source file: the file is damaged or has an unknown format.");
    const bool exists = std::filesystem::exists(target_path, error_code);
    if (error_code || (exists && (std::filesystem::equivalent(source_path, target_path, error_code) || error_code)))
        return fail(tr("Select a different file."));
    Map settings_map, original;
    if (!Json::readFile(source_path, settings_map, Json::Encrypted::NO, false)) return fail(invalid);
    QString question;
    if (importing) {
        if (exists && !Json::readFile(target_path, original, Json::Encrypted::NO, false))
            return fail(invalid);
        portable = settings_map.count(transfer::marker) != 0;
        Map merged = original;
        if (!transfer::merge(merged, settings_map)) return fail(invalid);
        question = portable
            ? tr("Apply diagnostics, traffic, remote journal and cleanup settings? Accounts and connections will stay unchanged.")
            : tr("Replace Host settings, including accounts and connection settings, from this backup?");
        const auto cleanup = merged.find("AutomaticCleanupEnabled");
        if (cleanup == merged.end() || cleanup->second == "true" || cleanup->second == "1")
            question += QStringLiteral("\n\n") + tr("Weekly cleanup will be enabled.");
        settings_map.swap(merged);
    } else {
        // Export effective defaults as well, including on an upgraded, untouched Host.
        SystemSettings host;
        auto flag = [](bool on) { return on ? "true" : "false"; };
        settings_map["DiagnosticPolicyVersion"] = "1";
        settings_map["DiagnosticModules"] = std::to_string(host.diagnosticModules());
        settings_map["DiagnosticDiskPercent"] = std::to_string(host.diagnosticDiskPercent());
        settings_map["DiagnosticShadowDays"] = std::to_string(host.diagnosticShadowDays());
        settings_map["TrafficSplitEnabled"] = flag(host.trafficSplitEnabled());
        settings_map["TrafficToolsEnabled"] = flag(host.trafficToolsEnabled());
        settings_map["TrafficCatalogEnabled"] = flag(host.trafficCatalogEnabled());
        settings_map["AutomaticCleanupEnabled"] = flag(host.automaticCleanupEnabled());
        settings_map["RemoteJournalEnabled"] = flag(host.remoteJournalEnabled());
        if (portable) settings_map = transfer::profile(settings_map);
        else {
            settings_map["TcpPort"] = std::to_string(host.tcpPort());
            question = tr("A full backup contains confidential account and connection settings. Save it in a protected location. Continue?");
        }
        if (exists) question += QStringLiteral("\n") + tr("The existing settings will be overwritten. Continue?");
    }
    if (!silent && !question.isEmpty() && QMessageBox::question(parent, tr("Settings"),
        question.trimmed(), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return false;
    if (importing) {
        Map fresh;
        if (std::filesystem::exists(target_path, error_code) != exists || error_code ||
            (exists && (!Json::readFile(target_path, fresh, Json::Encrypted::NO, false) || fresh != original)))
            return fail(tr("Settings changed. Reload and try again."));
    }
    if (!base::JsonSettings::writeFile(target_path, settings_map))
    {
        LOG(LS_ERROR) << "Failed to write destination file: " << target_path;

        if (!silent)
        {
            QMessageBox::warning(parent,
                                 tr("Warning"),
                                 tr("Unable to write the target file."),
                                 QMessageBox::Ok);
        }

        return false;
    }
    else
    {
        LOG(LS_INFO) << "File written successfully: " << target_path;
    }

    return true;
}

} // namespace host
