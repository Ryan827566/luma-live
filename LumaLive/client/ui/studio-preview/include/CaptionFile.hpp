#pragma once
#include <cstdint>
#include <string>

namespace luma::client::ui::preview {
// Times describe audio on the session clock, independent of ASR and translation latency.
struct SessionCue {
    std::int64_t startMs{}, endMs{};
    std::string speaker, original, translated;
};
}
