#include <gtest/gtest.h>

#include "config/Config.h"

#include <nlohmann/json.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using nlohmann::json;
using namespace onekey::config;

namespace {

// Writes `body` to a unique temp file and returns its path. The file is
// kept on disk for the duration of the test process; we don't try to clean
// up per-test because Load() canonicalizes the path and SetPolishMode may
// rewrite it, and any leakage is into the OS tmp dir.
fs::path WriteTempConfig(const std::string& body, const char* tag) {
    static std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<uint64_t> dist;
    auto dir = fs::temp_directory_path() / "onekey-tests";
    fs::create_directories(dir);
    fs::path p = dir / (std::string("cfg-") + tag + "-" +
                        std::to_string(dist(rng)) + ".json");
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << body;
    f.close();
    return p;
}

}  // namespace

TEST(Config, LoadAllDefaultsFromEmptyJson) {
    auto p = WriteTempConfig("{}", "defaults");
    AppConfig c = Load(p);
    // Spot-check the documented defaults from Config.h.
    EXPECT_EQ(c.asr.provider, "azure-rest");
    EXPECT_EQ(c.asr.language, "zh-CN");
    EXPECT_TRUE(c.asr.punctuation);
    EXPECT_EQ(c.polish.provider, "openai-azure");
    EXPECT_EQ(c.polish.mode, "tidy");
    EXPECT_EQ(c.polish.max_tokens, 2000);
    EXPECT_TRUE(c.polish.use_context);
    EXPECT_EQ(c.inject.mode, "sendinput");
    EXPECT_EQ(c.hotkey.key, "f9");
    EXPECT_EQ(c.hotkey.min_hold_ms, 250);
    EXPECT_EQ(c.hotkey.behavior, "push_to_talk");
    EXPECT_EQ(c.hotkey.smart_threshold_ms, 400);
    EXPECT_EQ(c.hotkey.max_duration_ms, 300000);
    EXPECT_TRUE(c.sound.enabled);
    EXPECT_TRUE(c.autostart.enabled);
    // Translate defaults: F8, English target, smart_target off.
    EXPECT_TRUE(c.translate.enabled);
    EXPECT_EQ(c.translate.hotkey, "f8");
    EXPECT_EQ(c.translate.min_hold_ms, 250);
    EXPECT_EQ(c.translate.target_language, "en");
    EXPECT_FALSE(c.translate.smart_target);
}

TEST(Config, LoadNewSchema) {
    json j = {
        {"asr", {
            {"provider", "azure-stream"},
            {"language", "en-US"},
            {"punctuation", false},
            {"provider_options", {{"key", "abc"}, {"region", "eastus"}}},
        }},
        {"polish", {
            {"provider", "openai"},
            {"mode", "formal"},
            {"max_tokens", 512},
            {"use_context", false},
            {"provider_options", {{"key", "sk-xyz"}, {"deployment", "gpt-4o"}}},
        }},
        {"inject", {{"mode", "clipboard"}}},
        {"hotkey", {{"key", "f12"}, {"min_hold_ms", 500}}},
        {"sound", {{"enabled", false}}},
        {"autostart", {{"enabled", false}}},
    };
    auto p = WriteTempConfig(j.dump(), "new-schema");
    AppConfig c = Load(p);
    EXPECT_EQ(c.asr.provider, "azure-stream");
    EXPECT_EQ(c.asr.language, "en-US");
    EXPECT_FALSE(c.asr.punctuation);
    EXPECT_EQ(c.asr.provider_options.value("key", ""), "abc");
    EXPECT_EQ(c.asr.provider_options.value("region", ""), "eastus");
    EXPECT_EQ(c.polish.provider, "openai");
    EXPECT_EQ(c.polish.mode, "formal");
    EXPECT_EQ(c.polish.max_tokens, 512);
    EXPECT_FALSE(c.polish.use_context);
    EXPECT_EQ(c.polish.provider_options.value("key", ""), "sk-xyz");
    EXPECT_EQ(c.polish.provider_options.value("deployment", ""), "gpt-4o");
    EXPECT_EQ(c.inject.mode, "clipboard");
    EXPECT_EQ(c.hotkey.key, "f12");
    EXPECT_EQ(c.hotkey.min_hold_ms, 500);
    EXPECT_FALSE(c.sound.enabled);
    EXPECT_FALSE(c.autostart.enabled);
}

TEST(Config, LoadLegacyPythonMvpSchema) {
    // Legacy keys documented in Config.h: speech.{key,region,language},
    // openai.{endpoint,key,deployment,api_version}, polish_mode, inject_mode,
    // hotkey as top-level string.
    json j = {
        {"speech", {
            {"key", "legacy-key"},
            {"region", "westus2"},
            {"language", "ja-JP"},
        }},
        {"openai", {
            {"endpoint", "https://r.openai.azure.com"},
            {"key", "legacy-oai"},
            {"deployment", "gpt-4o-mini"},
            {"api_version", "2024-01-01-preview"},
        }},
        {"polish_mode", "raw"},
        {"inject_mode", "clipboard"},
        {"hotkey", "f8"},
    };
    auto p = WriteTempConfig(j.dump(), "legacy");
    AppConfig c = Load(p);
    EXPECT_EQ(c.asr.language, "ja-JP");
    EXPECT_EQ(c.asr.provider_options.value("key", ""), "legacy-key");
    EXPECT_EQ(c.asr.provider_options.value("region", ""), "westus2");
    EXPECT_EQ(c.polish.provider_options.value("endpoint", ""),
              "https://r.openai.azure.com");
    EXPECT_EQ(c.polish.provider_options.value("key", ""), "legacy-oai");
    EXPECT_EQ(c.polish.provider_options.value("deployment", ""), "gpt-4o-mini");
    EXPECT_EQ(c.polish.provider_options.value("api_version", ""),
              "2024-01-01-preview");
    EXPECT_EQ(c.polish.mode, "raw");
    EXPECT_EQ(c.inject.mode, "clipboard");
    EXPECT_EQ(c.hotkey.key, "f8");
}

TEST(Config, NewSchemaProviderOptionsOverrideLegacy) {
    // When both legacy + new schema fields are present, new schema wins
    // (it's merged on top via merge_patch).
    json j = {
        {"speech", {{"key", "legacy"}, {"region", "old"}}},
        {"asr", {
            {"provider", "azure-rest"},
            {"provider_options", {{"key", "new"}}},
        }},
    };
    auto p = WriteTempConfig(j.dump(), "override");
    AppConfig c = Load(p);
    EXPECT_EQ(c.asr.provider_options.value("key", ""), "new");
    // Region only set in legacy block, so it's preserved.
    EXPECT_EQ(c.asr.provider_options.value("region", ""), "old");
}

TEST(Config, IsFirstRunTrueWhenAzureKeyMissing) {
    AppConfig c;
    c.asr.provider = "azure-rest";
    // Empty key -> placeholder
    EXPECT_TRUE(IsFirstRun(c));
}

TEST(Config, IsFirstRunTrueWhenYourPlaceholder) {
    AppConfig c;
    c.asr.provider = "azure-stream";
    c.asr.provider_options["key"] = "YOUR_AZURE_SPEECH_KEY";
    c.polish.provider = "openai";
    c.polish.provider_options["key"] = "real-openai-key";
    EXPECT_TRUE(IsFirstRun(c));
}

TEST(Config, IsFirstRunTrueWhenPolishKeyMissing) {
    AppConfig c;
    c.asr.provider = "azure-rest";
    c.asr.provider_options["key"] = "valid-azure";
    c.polish.provider = "openai-azure";
    c.polish.provider_options["key"] = "YOUR_OPENAI_KEY";
    EXPECT_TRUE(IsFirstRun(c));
}

TEST(Config, IsFirstRunFalseWhenAllKeysFilled) {
    AppConfig c;
    c.asr.provider = "azure-rest";
    c.asr.provider_options["key"] = "valid-azure";
    c.polish.provider = "openai-azure";
    c.polish.provider_options["key"] = "valid-oai";
    EXPECT_FALSE(IsFirstRun(c));
}

TEST(Config, IsFirstRunFalseForNonAzureNonOpenaiProviders) {
    AppConfig c;
    c.asr.provider = "windows-local";
    c.polish.provider = "ollama";  // doesn't start with "openai"
    EXPECT_FALSE(IsFirstRun(c));
}

TEST(Config, MalformedJsonThrows) {
    auto p = WriteTempConfig("{this is not json}", "bad");
    EXPECT_THROW({ (void)Load(p); }, std::exception);
}

TEST(Config, MissingFileThrows) {
    // Use a candidate path that won't be matched by Load()'s fallback
    // search. We pass a non-existent override; Load() will still try
    // exe_dir / config.json and a few dev-tree fallbacks before giving
    // up, so we don't assert on those — we only check that *if* nothing
    // is ever found, Load throws std::runtime_error. To make this
    // deterministic we set the override to a definitely-missing file
    // *and* skip the test when the dev fallback would resolve.
    fs::path p = fs::temp_directory_path() / "onekey-tests" /
                 "definitely-does-not-exist-12345.json";
    std::error_code ec;
    fs::remove(p, ec);
    try {
        (void)Load(p);
        // A fallback config was found in the build tree; that's a valid
        // outcome of Load's contract, just not the one we're testing.
        GTEST_SKIP() << "Load() resolved a fallback config; can't assert throw";
    } catch (const std::runtime_error&) {
        SUCCEED();
    } catch (...) {
        FAIL() << "expected std::runtime_error";
    }
}

TEST(Config, SetPolishModeWritesAndPreservesUnknownKeys) {
    json j = {
        {"polish", {{"mode", "tidy"}}},
        {"custom_user_key", "must-survive"},
        {"polish_mode", "tidy"},  // legacy duplicate
    };
    auto p = WriteTempConfig(j.dump(), "setmode");
    AppConfig c = Load(p);  // sets s_last_loaded
    (void)c;

    ASSERT_TRUE(SetPolishMode("formal"));

    // Read back from disk.
    std::ifstream f(p, std::ios::binary);
    json out = json::parse(f);
    EXPECT_EQ(out["polish"]["mode"], "formal");
    EXPECT_EQ(out["polish_mode"], "formal");  // legacy duplicated
    EXPECT_EQ(out["custom_user_key"], "must-survive");
}

TEST(Config, LastLoadedPathReflectsRecentLoad) {
    auto p = WriteTempConfig("{}", "lastpath");
    (void)Load(p);
    auto last = LastLoadedPath();
    EXPECT_FALSE(last.empty());
    // Should be canonical-equal to p (handle slash normalization).
    std::error_code ec;
    auto canon = fs::canonical(p, ec);
    if (!ec) EXPECT_EQ(last, canon);
}

TEST(Config, LoadTranslateExplicitOverridesDefaults) {
    json j = {
        {"translate", {
            {"enabled",         false},
            {"hotkey",          "f7"},
            {"min_hold_ms",     400},
            {"target_language", "ja"},
            {"smart_target",    true},
        }},
    };
    auto p = WriteTempConfig(j.dump(), "translate");
    AppConfig c = Load(p);
    EXPECT_FALSE(c.translate.enabled);
    EXPECT_EQ(c.translate.hotkey, "f7");
    EXPECT_EQ(c.translate.min_hold_ms, 400);
    EXPECT_EQ(c.translate.target_language, "ja");
    EXPECT_TRUE(c.translate.smart_target);
}

TEST(Config, LoadTranslatePartialKeepsDefaults) {
    // Only target_language present — every other field stays default
    // (hotkey="f8" in particular, so the secondary binding still works).
    json j = { {"translate", {{"target_language", "ko"}}} };
    auto p = WriteTempConfig(j.dump(), "translate-partial");
    AppConfig c = Load(p);
    EXPECT_EQ(c.translate.target_language, "ko");
    EXPECT_EQ(c.translate.hotkey, "f8");
    EXPECT_TRUE(c.translate.enabled);
    EXPECT_FALSE(c.translate.smart_target);
}

TEST(Config, HotkeyBehaviorDefaultsToPushToTalkForLegacyConfig) {
    // Legacy config without the `behavior` field must keep push_to_talk
    // semantics so existing users see zero regression.
    json j = { {"hotkey", {{"key", "f9"}, {"min_hold_ms", 250}}} };
    auto p = WriteTempConfig(j.dump(), "hk-legacy");
    AppConfig c = Load(p);
    EXPECT_EQ(c.hotkey.behavior, "push_to_talk");
    EXPECT_EQ(c.hotkey.smart_threshold_ms, 400);
    EXPECT_EQ(c.hotkey.max_duration_ms, 300000);
}

TEST(Config, HotkeyBehaviorExplicitValuesLoad) {
    json j = { {"hotkey", {
        {"key", "f9"},
        {"min_hold_ms", 250},
        {"behavior", "smart"},
        {"smart_threshold_ms", 300},
        {"max_duration_ms", 60000},
    }}};
    auto p = WriteTempConfig(j.dump(), "hk-smart");
    AppConfig c = Load(p);
    EXPECT_EQ(c.hotkey.behavior, "smart");
    EXPECT_EQ(c.hotkey.smart_threshold_ms, 300);
    EXPECT_EQ(c.hotkey.max_duration_ms, 60000);
}

TEST(Config, HotkeyBehaviorUnknownStringFallsBackToPushToTalk) {
    // A typo or stale value shouldn't brick the hotkey — we normalize to
    // push_to_talk and log a warning.
    json j = { {"hotkey", {{"behavior", "pushtotalk"}}} };  // missing underscore
    auto p = WriteTempConfig(j.dump(), "hk-bad");
    AppConfig c = Load(p);
    EXPECT_EQ(c.hotkey.behavior, "push_to_talk");
}

TEST(Config, HotkeyBehaviorAcceptsToggle) {
    json j = { {"hotkey", {{"behavior", "toggle"}}} };
    auto p = WriteTempConfig(j.dump(), "hk-toggle");
    AppConfig c = Load(p);
    EXPECT_EQ(c.hotkey.behavior, "toggle");
}

TEST(Config, InputModeDefaultsToStt) {
    auto p = WriteTempConfig("{}", "input-default");
    AppConfig c = Load(p);
    EXPECT_EQ(c.input_mode, "stt");
    // llm_speech block carries its documented defaults.
    EXPECT_EQ(c.llm_speech.provider, "openai-azure");
    EXPECT_EQ(c.llm_speech.deployment, "gpt-4o-audio-preview");
    EXPECT_EQ(c.llm_speech.api_version, "2024-08-01-preview");
    EXPECT_TRUE(c.llm_speech.include_context);
}

TEST(Config, InputModeLlmSpeechWithBlock) {
    json j = {
        {"input_mode", "llm_speech"},
        {"llm_speech", {
            {"provider", "openai"},
            {"endpoint", "https://api.openai.com"},
            {"key", "sk-audio"},
            {"deployment", "gpt-4o-audio-preview"},
            {"api_version", "2025-01-01-preview"},
            {"max_tokens", 512},
            {"include_context", false},
        }},
    };
    auto p = WriteTempConfig(j.dump(), "input-llm");
    AppConfig c = Load(p);
    EXPECT_EQ(c.input_mode, "llm_speech");
    EXPECT_EQ(c.llm_speech.provider, "openai");
    EXPECT_EQ(c.llm_speech.endpoint, "https://api.openai.com");
    EXPECT_EQ(c.llm_speech.key, "sk-audio");
    EXPECT_EQ(c.llm_speech.deployment, "gpt-4o-audio-preview");
    EXPECT_EQ(c.llm_speech.api_version, "2025-01-01-preview");
    EXPECT_EQ(c.llm_speech.max_tokens, 512);
    EXPECT_FALSE(c.llm_speech.include_context);
}

TEST(Config, InputModeUnknownFallsBackToStt) {
    json j = { {"input_mode", "magic"} };
    auto p = WriteTempConfig(j.dump(), "input-bad");
    AppConfig c = Load(p);
    EXPECT_EQ(c.input_mode, "stt");
}

TEST(Config, IsFirstRunTrueWhenLlmSpeechKeyMissing) {
    AppConfig c;
    c.input_mode = "llm_speech";
    // ASR + polish keys filled, but the audio LLM key is empty.
    c.asr.provider = "azure-rest";
    c.asr.provider_options["key"] = "valid-azure";
    c.polish.provider = "openai-azure";
    c.polish.provider_options["key"] = "valid-oai";
    EXPECT_TRUE(IsFirstRun(c));
}

TEST(Config, IsFirstRunFalseWhenLlmSpeechKeyFilled) {
    AppConfig c;
    c.input_mode = "llm_speech";
    c.asr.provider = "azure-rest";
    c.asr.provider_options["key"] = "valid-azure";
    c.polish.provider = "openai-azure";
    c.polish.provider_options["key"] = "valid-oai";
    c.llm_speech.key = "sk-audio";
    EXPECT_FALSE(IsFirstRun(c));
}
