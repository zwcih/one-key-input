#pragma once
#include "../config/Config.h"
#include "../polish/IPolisher.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace onekey::transcribe {

// ---- Pure helpers (unit-testable, no Win32 / network) --------------------

// Wrap raw 16-bit little-endian mono PCM into a minimal RIFF/WAVE container.
// The audio LLM request needs a self-describing container, not headerless PCM.
std::vector<uint8_t> EncodeWavPcm16Mono(const int16_t* pcm, size_t samples,
                                        int sample_rate = 16000);

std::string BuildLlmSpeechUrl(const config::LlmSpeechConfig& cfg);
std::string BuildLlmSpeechDefinition(const polish::PolishContext& ctx);
std::string ParseLlmSpeechText(const std::string& response_body);
bool IsLlmSpeechTargetLanguageSupported(std::string_view language);

// ---- Backend --------------------------------------------------------------

// Azure Speech LLM Speech backend. Submits the complete recorded utterance to
// fast transcription with enhancedMode enabled. Focus/vocabulary context is
// supplied through prompt tuning; translation uses enhancedMode.task.
//
// Non-streaming: the model returns the whole utterance at once (audio input
// isn't streamable on the model side), so on_token fires once with is_final.
class LlmSpeechBackend {
public:
    explicit LlmSpeechBackend(const config::LlmSpeechConfig& cfg);

    // Transcribe+polish `pcm` (16k mono int16) with the supplied context.
    // Mirrors IPolisher's callback contract: on_token(text, is_final) — the
    // final call always has is_final=true (with empty text on failure) so the
    // caller's flush logic completes.
    void Transcribe(
        const int16_t* pcm, size_t samples,
        const polish::PolishContext& ctx,
        std::function<void(std::wstring_view token, bool is_final)> on_token);

private:
    config::LlmSpeechConfig cfg_;
};

}  // namespace onekey::transcribe
