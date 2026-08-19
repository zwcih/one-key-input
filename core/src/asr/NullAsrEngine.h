#pragma once
#include "IAsrEngine.h"

namespace onekey::asr {

// A no-op ASR engine. Used when input_mode == "llm_speech": the dictation
// pipeline still holds an IAsrEngine pointer (DictationSession wires its
// on_event in its constructor), but the audio never flows through ASR — the
// whole clip goes straight to the audio LLM instead. Using this avoids
// requiring Azure Speech credentials for users who only run llm_speech mode.
class NullAsrEngine : public IAsrEngine {
public:
    AsrCapabilities capabilities() const override { return {}; }
    void Start() override {}
    void FeedAudio(const int16_t*, size_t) override {}
    void Stop() override {}
};

}  // namespace onekey::asr
