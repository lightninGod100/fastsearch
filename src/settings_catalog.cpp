#include "settings_catalog.h"
#include "string_utils.h"

namespace fs_app {

std::vector<IndexedItem> buildSettingsCatalog() {
    struct Entry {
        const wchar_t* name;
        const wchar_t* desc;
        const wchar_t* target;
        const wchar_t* args;
        const wchar_t* keywords;
        const wchar_t* badge;
    };

    static const Entry kEntries[] = {
        {L"Display Settings", L"Resolution, scale, refresh rate, multiple monitors", L"ms-settings:display", L"",
         L"monitor screen resolution refresh rate hz scale brightness night light hdr", L"Setting"},
        {L"Sound Settings", L"Output devices, microphone, volume mixer", L"ms-settings:sound", L"",
         L"audio speaker headphones mic microphone volume output input", L"Setting"},
        {L"Sound Control Panel (Classic)", L"Classic playback and recording device properties", L"mmsys.cpl", L"",
         L"audio sound classic speaker mic playback recording mmsys", L"Control"},
        {L"Wi-Fi Settings", L"Wireless networks and adapter settings", L"ms-settings:network-wifi", L"",
         L"wifi wireless internet network ssid", L"Setting"},
        {L"Network & Internet Settings", L"Ethernet, Wi-Fi, VPN, Proxy", L"ms-settings:network-status", L"",
         L"network internet ethernet adapter ip dns connection", L"Setting"},
        {L"Network Connections (Classic)", L"Classic network adapters (ncpa.cpl)", L"ncpa.cpl", L"",
         L"ethernet wifi adapter dns ip tcpip ncpa network connections", L"Control"},
        {L"Bluetooth & Devices", L"Pair headphones, mice, keyboards, printers", L"ms-settings:bluetooth", L"",
         L"bluetooth devices pair headphones mouse keyboard controller", L"Setting"},
        {L"Installed Apps", L"View, repair, and uninstall applications", L"ms-settings:appsfeatures", L"",
         L"apps programs uninstall remove features software", L"Setting"},
        {L"Programs and Features (Classic)", L"Classic Windows 7 Uninstall a Program (appwiz.cpl)", L"appwiz.cpl", L"",
         L"uninstall remove programs software classic appwiz control panel", L"Control"},
        {L"Default Apps", L"File type associations and default browser", L"ms-settings:defaultapps", L"",
         L"default browser file association open with apps", L"Setting"},
        {L"Startup Apps", L"Manage programs that run at sign-in", L"ms-settings:startupapps", L"",
         L"startup boot autorun login launch apps", L"Setting"},
        {L"Windows Update", L"Check for Windows updates and update history", L"ms-settings:windowsupdate", L"",
         L"update patch windows upgrade", L"Setting"},
        {L"Storage Settings", L"Disk usage, temporary files, Storage Sense", L"ms-settings:storagesense", L"",
         L"disk space storage cleanup temp files drive", L"Setting"},
        {L"Power & Battery", L"Sleep timer, screen timeout, power mode", L"ms-settings:powersleep", L"",
         L"power battery sleep hibernate screen timeout performance", L"Setting"},
        {L"Power Options (Classic)", L"Classic power plans and wake timers (powercfg.cpl)", L"powercfg.cpl", L"",
         L"power plan high performance balanced powercfg sleep", L"Control"},
        {L"Edit System Environment Variables", L"PATH, user and system environment variables", L"SystemPropertiesAdvanced.exe", L"",
         L"env path environment variables system properties advanced", L"Control"},
        {L"System Properties (Classic)", L"Computer name, hardware, performance, remote (sysdm.cpl)", L"sysdm.cpl", L"",
         L"system properties computer name domain hardware sysdm", L"Control"},
        {L"Device Manager", L"Hardware devices, drivers, USB, GPU", L"devmgmt.msc", L"",
         L"devices drivers hardware gpu usb ports devmgmt", L"Admin"},
        {L"Disk Management", L"Partitions, drive letters, formatting", L"diskmgmt.msc", L"",
         L"disk drive partition format volume shrink extend diskmgmt", L"Admin"},
        {L"Services", L"Manage Windows background services", L"services.msc", L"",
         L"services daemon background wsearch service", L"Admin"},
        {L"Task Manager", L"Running processes, CPU, RAM, GPU, Startup", L"taskmgr.exe", L"",
         L"task manager process cpu ram memory gpu kill end task", L"Admin"},
        {L"Resource Monitor", L"Detailed CPU, disk, network, and memory handles", L"resmon.exe", L"",
         L"resource monitor disk network handles cpu resmon", L"Admin"},
        {L"Registry Editor", L"Edit Windows Registry keys and values", L"regedit.exe", L"",
         L"registry regedit hklm hkcu keys", L"Admin"},
        {L"Event Viewer", L"Windows system, application, and security logs", L"eventvwr.msc", L"",
         L"event viewer logs crash errors eventvwr", L"Admin"},
        {L"Task Scheduler", L"View and create scheduled tasks", L"taskschd.msc", L"",
         L"scheduler cron scheduled tasks trigger taskschd", L"Admin"},
        {L"Control Panel", L"Classic Windows Control Panel", L"control.exe", L"",
         L"control panel classic settings windows 7", L"Control"},
        {L"Indexing Options", L"Configure Windows Search indexed locations", L"control.exe", L"/name Microsoft.IndexingOptions",
         L"search index indexing options rebuild", L"Control"},
        {L"Personalization & Themes", L"Wallpaper, dark mode, accent color", L"ms-settings:personalization", L"",
         L"theme wallpaper background dark mode light mode colors accent", L"Setting"},
        {L"Taskbar Settings", L"Taskbar alignment, icons, search box", L"ms-settings:taskbar", L"",
         L"taskbar alignment tray icons search box auto hide", L"Setting"},
        {L"Time & Language", L"Date, time zone, clock sync", L"ms-settings:dateandtime", L"",
         L"date time clock timezone sync calendar", L"Setting"},
        {L"Mouse Settings", L"Pointer speed, scroll lines, buttons", L"ms-settings:mousetouchpad", L"",
         L"mouse cursor pointer speed sensitivity touchpad", L"Setting"},
        {L"Mouse Properties (Classic)", L"Enhance pointer precision, cursors (main.cpl)", L"main.cpl", L"",
         L"mouse pointer acceleration precision classic main.cpl", L"Control"},
        {L"Keyboard & Typing", L"Typing settings, language layouts", L"ms-settings:typing", L"",
         L"keyboard typing layout autocorrect", L"Setting"},
        {L"Printers & Scanners", L"Add or manage printers and print queues", L"ms-settings:printers", L"",
         L"printer scanner print queue", L"Setting"},
        {L"Privacy & Security", L"Windows Security, app permissions, camera, mic", L"ms-settings:privacy", L"",
         L"privacy security permissions camera microphone defender", L"Setting"},
        {L"Windows Security (Defender)", L"Virus & threat protection, firewall", L"windowsdefender:", L"",
         L"defender antivirus virus threat security scan", L"Setting"},
        {L"Windows Firewall (Classic)", L"Inbound and outbound firewall rules", L"wf.msc", L"",
         L"firewall ports rules inbound outbound security wf.msc", L"Admin"},
        {L"VPN Settings", L"Add and connect to VPN profiles", L"ms-settings:network-vpn", L"",
         L"vpn tunnel network", L"Setting"},
        {L"Proxy Settings", L"Manual and automatic proxy configuration", L"ms-settings:network-proxy", L"",
         L"proxy http pac network", L"Setting"},
        {L"Accounts & Sign-In", L"User profile, PIN, password, Windows Hello", L"ms-settings:signinoptions", L"",
         L"account user password pin login hello sign in", L"Setting"},
        {L"Notifications", L"App notifications and Do Not Disturb", L"ms-settings:notifications", L"",
         L"notifications alerts do not disturb focus", L"Setting"},
        {L"Clipboard Settings", L"Clipboard history and sync", L"ms-settings:clipboard", L"",
         L"clipboard copy paste history win v", L"Setting"},
        {L"Multitasking & Snap", L"Window snapping, virtual desktops, Alt+Tab", L"ms-settings:multitasking", L"",
         L"snap windows multitasking desktops alt tab", L"Setting"},
        {L"About Your PC", L"CPU, RAM, Windows version, device specs", L"ms-settings:about", L"",
         L"about pc specs cpu ram version system info winver", L"Setting"},
        {L"System Information (msinfo32)", L"Detailed hardware and BIOS summary", L"msinfo32.exe", L"",
         L"msinfo32 system info bios motherboard hardware", L"Admin"},
        {L"Developer Settings", L"Developer Mode, sudo, file explorer tweaks", L"ms-settings:developers", L"",
         L"developer mode sudo symlink terminal dev", L"Setting"},
        {L"Disk Cleanup", L"Clean temporary files and system caches", L"cleanmgr.exe", L"",
         L"disk cleanup cleanmgr free space temp recycle", L"Admin"},
        {L"Remote Desktop Connection", L"Connect to remote Windows PCs (mstsc)", L"mstsc.exe", L"",
         L"rdp remote desktop mstsc connect", L"Admin"},
        {L"Windows Features", L"Turn Windows features on or off (WSL, Hyper-V, Sandbox)", L"optionalfeatures.exe", L"",
         L"optional features wsl hyper-v sandbox telnet", L"Control"},
        {L"Credential Manager", L"Saved Windows and web passwords", L"control.exe", L"/name Microsoft.CredentialManager",
         L"credentials passwords vault saved logins", L"Control"},
    };

    std::vector<IndexedItem> out;
    out.reserve(std::size(kEntries));

    for (const auto& e : kEntries) {
        IndexedItem item;
        item.id = L"setting:" + toLowerAsciiFast(e.name);
        item.displayName = e.name;
        item.subtitle = e.desc;
        item.launchTarget = e.target;
        item.launchArgs = e.args;
        item.iconPath = e.target;
        item.badge = e.badge;
        item.nameLower = toLowerAsciiFast(e.name);
        item.aliasesLower = toLowerAsciiFast(e.keywords) + L" " + toLowerAsciiFast(e.desc);
        item.pathLower = toLowerAsciiFast(e.target);
        item.category = ItemCategory::Setting;
        item.appKind = AppKind::SettingItem;
        out.push_back(std::move(item));
    }

    return out;
}

} // namespace fs_app
