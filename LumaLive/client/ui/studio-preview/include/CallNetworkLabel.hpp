#pragma once
#include "NativeWebRtcPeerConnection.hpp"
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string>

namespace luma::client::ui::preview {
inline std::wstring CallNetworkLabel(const webrtc::WebRtcNetworkStats& stats, bool chinese) {
    std::wostringstream label;
    label.imbue(std::locale::classic());
    label << L"RTT " << std::fixed;
    const double rtt = stats.round_trip_time_ms;
    if (stats.report_ready && stats.rtt_ready && std::isfinite(rtt) && rtt >= 0)
        label << std::setprecision(0) << std::abs(rtt) << (chinese ? L" \u6beb\u79d2" : L" ms");
    else
        label << L"--";

    label << (chinese ? L"   \u7d2f\u8ba1\u4e22\u5305 " : L"   Loss ");
    const double loss = stats.packet_loss_percent;
    if (stats.report_ready && stats.inbound_ready && std::isfinite(loss) && loss >= 0 && loss <= 100)
        label << std::setprecision(1) << std::abs(loss) << L'%';
    else
        label << L"--";
    return label.str();
}
}
