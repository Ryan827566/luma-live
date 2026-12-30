#pragma once
#include <windows.h>
#include <filesystem>

namespace luma::client::ui::preview {
namespace session_export {
struct Volume {
    UINT type = DRIVE_UNKNOWN;
    DWORD flags = 0;
    ULONGLONG availableBytes = 0;
};

inline Volume InspectDDrive() {
    constexpr wchar_t root[] = L"D:\\";
    const UINT type = GetDriveTypeW(root);
    if (type != DRIVE_FIXED) return {type};

    // Require a mounted volume. Query metadata only, leaving creation and
    // directory permission checks to the confirmed export.
    wchar_t volumeName[MAX_PATH]{};
    DWORD flags = 0;
    ULARGE_INTEGER available{};
    if (!GetVolumeNameForVolumeMountPointW(root, volumeName, MAX_PATH) ||
        !GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) ||
        !GetDiskFreeSpaceExW(root, &available, nullptr, nullptr)) return {};
    return {type, flags, available.QuadPart};
}

enum class Kind { Record, Caption };

inline std::filesystem::path DefaultFolder(Kind kind, Volume drive) {
    if (drive.type != DRIVE_FIXED || (drive.flags & FILE_READ_ONLY_VOLUME) || !drive.availableBytes)
        return {};
    return kind == Kind::Record ? L"D:\\LumaLive\\Exports" : L"D:\\LumaLive\\Subtitles";
}
} // namespace session_export

inline std::filesystem::path DefaultRecordExportFolder() {
    return session_export::DefaultFolder(session_export::Kind::Record, session_export::InspectDDrive());
}

inline std::filesystem::path DefaultCaptionExportFolder() {
    return session_export::DefaultFolder(session_export::Kind::Caption, session_export::InspectDDrive());
}
} // namespace luma::client::ui::preview
