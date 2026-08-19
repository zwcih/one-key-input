#pragma once
#include <string>
#include <filesystem>
#include <nlohmann/json.hpp>

namespace onekey::config {

// Provider-agnostic settings the dictation pipeline understands.
// Anything provider-specific lives in `provider_options`, an opaque
// JSON object that each engine implementation parses itself. The session
// layer never reads provider_options.
struct AsrConfig {
    std::string    provider = "azure-rest";  // azure-rest | azure-stream | windows-local | whisper-local | ...
    std::string    language = "zh-CN";
    bool           punctuation = true;
    nlohmann::json provider_options = nlohmann::json::object();
};

struct PolishConfig {
    std::string    provider   = "openai-azure"; // openai-azure | openai | ollama | llamacpp | ...
    std::string    mode       = "tidy";          // raw | tidy | formal | code-comment | im-chat
    int            max_tokens  = 2000;
    bool           use_context = true;           // append focus context block to system prompt
    nlohmann::json provider_options = nlohmann::json::object();
};

struct InjectConfig {
    std::string mode = "sendinput"; // sendinput | clipboard | auto
};

// LLM-speech input mode. Instead of ASR → refine, the recorded audio is sent
// straight to an audio-capable multimodal LLM together with the same refine
// context, which returns already-polished text in one shot. Non-streaming.
// Only consulted when AppConfig.input_mode == "llm_speech".
struct LlmSpeechConfig {
    std::string provider    = "openai-azure"; // openai-azure | openai
    std::string endpoint;
    std::string key;
    std::string deployment  = "gpt-4o-audio-preview"; // audio-capable model
    std::string api_version = "2025-01-01-preview";   // must support audio input
    int         max_tokens  = 2000;
    // Whether to attach the refine context block (vocab / focus context) to
    // the request. Mirrors polish.use_context but scoped to this mode.
    bool        include_context = true;
};

struct HotkeyConfig {
    std::string key         = "f9";
    int         min_hold_ms = 250;

    // Recording behavior. Decides how a key press/release translates into
    // start/stop of the dictation session:
    //   - "push_to_talk": legacy — hold to record, release to stop.
    //   - "toggle"      : tap once to start, tap again to stop.
    //   - "smart"       : short press (< smart_threshold_ms) = toggle,
    //                     long press (>= smart_threshold_ms) = push-to-talk.
    // The default here is intentionally the legacy behavior so any config
    // that pre-dates this field gets zero-regression. The Settings UI seeds
    // new installs with "smart".
    std::string behavior          = "push_to_talk";
    int         smart_threshold_ms = 400;     // smart mode short/long split
    int         max_duration_ms    = 300000;  // toggle / sticky safety stop (5min)
};

struct SoundConfig {
    bool enabled = true;   // play chirps on record start / stop
};

struct AutostartConfig {
    bool enabled = true;   // launch onekey-core at user login
};

// Translation mode (F8 by default). Reuses the polish pipeline but swaps
// the LLM prompt — see polish/TranslationPrompt.h. There is no "direction"
// concept: ASR output language ≠ target_language => translate; otherwise
// the polisher passes the transcript through (or polishes per polish.mode).
struct TranslateConfig {
    bool        enabled         = true;     // master switch for the second hotkey
    std::string hotkey          = "f8";     // separate from HotkeyConfig.key
    int         min_hold_ms     = 250;
    std::string target_language = "en";     // BCP-47-ish: en | zh | ja | ko | de | fr | es ...
    // Smart target: derive target_language from the focused window's
    // detected language. Experimental and intentionally off by default —
    // the surrounding UI/docs warn that accuracy is best-effort.
    bool        smart_target    = false;
};

struct AppConfig {
    // Selects how a dictation is turned into text:
    //   "stt"        — Azure Speech (or local) streaming ASR followed by an
    //                  independent LLM refine step. Streaming, default.
    //   "llm_speech" — audio sent straight to an audio-capable LLM which
    //                  returns already-polished text in one request. No
    //                  separate refine step. Not streaming.
    // Defaults to "stt" so pre-existing configs keep their current behavior.
    std::string     input_mode = "stt";

    AsrConfig       asr;
    PolishConfig    polish;
    LlmSpeechConfig llm_speech;
    InjectConfig    inject;
    HotkeyConfig    hotkey;
    SoundConfig     sound;
    AutostartConfig autostart;
    TranslateConfig translate;
};

// Loads config. Search order:
//   1. override_path (CLI flag)
//   2. <exe_dir>/config.json
//   3. <exe_dir>/../../../../config.json   (repo root when running from build/default/bin)
//   4. <exe_dir>/../config.json            (release layout)
// Throws std::runtime_error on hard failure.
//
// Accepts both the new schema (asr.provider_options.{...}) and the legacy Python MVP schema
// (speech.{key,region,language}, openai.{endpoint,key,deployment,api_version}). Legacy keys
// are migrated into provider_options at load time so engines see one shape.
AppConfig Load(const std::filesystem::path& override_path = {});

// Persists a polish-mode change back to whichever file LastLoadedPath()
// reports. Preserves the rest of the file (including legacy keys). Returns
// false on I/O failure; logs the underlying error itself.
bool SetPolishMode(const std::string& mode);

// Path the most recent Load() used. For diagnostics.
std::filesystem::path LastLoadedPath();

// Returns true if the config has empty/placeholder credentials such that
// the app cannot actually run — i.e. user has never configured it.
// Checks Azure speech key + (depending on polish provider) the polish key
// for emptiness or the known YOUR_* placeholder values shipped in
// config.example.json.
bool IsFirstRun(const AppConfig& cfg);

}  // namespace onekey::config
