#include "SessionExportFolders.hpp"
#include <iostream>
#include <stdexcept>

using namespace luma::client::ui::preview::session_export;

static void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static void CheckEmpty(Volume drive, const char* message) {
    Check(DefaultFolder(Kind::Record, drive).empty() && DefaultFolder(Kind::Caption, drive).empty(), message);
}

int main() {
    try {
        constexpr Volume fixed{DRIVE_FIXED, FILE_PERSISTENT_ACLS, 1ULL << 32};
        Check(DefaultFolder(Kind::Record, fixed) == L"D:\\LumaLive\\Exports", "wrong record folder");
        Check(DefaultFolder(Kind::Caption, fixed) == L"D:\\LumaLive\\Subtitles", "wrong caption folder");

        CheckEmpty({}, "failed volume query selected a fallback");
        for (const UINT type : {DRIVE_UNKNOWN, DRIVE_NO_ROOT_DIR, DRIVE_REMOVABLE, DRIVE_REMOTE,
                                DRIVE_CDROM, DRIVE_RAMDISK})
            CheckEmpty({type, 0, 1024}, "non-fixed or missing D selected a folder");
        CheckEmpty({DRIVE_FIXED, FILE_READ_ONLY_VOLUME | FILE_PERSISTENT_ACLS, 1024}, "read-only D accepted");
        CheckEmpty({DRIVE_FIXED, 0, 0}, "full D accepted");

        std::cout << "PASS: record and caption defaults require an available fixed D volume\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
