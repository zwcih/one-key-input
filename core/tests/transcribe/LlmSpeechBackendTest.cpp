#include <gtest/gtest.h>

#include "transcribe/LlmSpeechBackend.h"
#include "config/Config.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

using namespace onekey::transcribe;
using onekey::config::LlmSpeechConfig;

namespace {

uint32_t ReadU32LE(const std::vector<uint8_t>& v, size_t off) {
    return static_cast<uint32_t>(v[off]) |
           (static_cast<uint32_t>(v[off + 1]) << 8) |
           (static_cast<uint32_t>(v[off + 2]) << 16) |
           (static_cast<uint32_t>(v[off + 3]) << 24);
}

uint16_t ReadU16LE(const std::vector<uint8_t>& v, size_t off) {
    return static_cast<uint16_t>(v[off]) |
           (static_cast<uint16_t>(v[off + 1]) << 8);
}

std::string Tag(const std::vector<uint8_t>& v, size_t off) {
    return std::string(v.begin() + off, v.begin() + off + 4);
}

}  // namespace

TEST(LlmSpeechWav, HeaderIsWellFormed) {
    std::vector<int16_t> pcm = {0, 100, -100, 32767, -32768};
    auto wav = EncodeWavPcm16Mono(pcm.data(), pcm.size(), 16000);

    // 44-byte canonical PCM header + data.
    ASSERT_EQ(wav.size(), 44u + pcm.size() * 2);
    EXPECT_EQ(Tag(wav, 0), "RIFF");
    EXPECT_EQ(ReadU32LE(wav, 4), 36u + pcm.size() * 2);  // file size - 8
    EXPECT_EQ(Tag(wav, 8), "WAVE");
    EXPECT_EQ(Tag(wav, 12), "fmt ");
    EXPECT_EQ(ReadU32LE(wav, 16), 16u);   // PCM fmt chunk size
    EXPECT_EQ(ReadU16LE(wav, 20), 1u);    // audio format = PCM
    EXPECT_EQ(ReadU16LE(wav, 22), 1u);    // channels = mono
    EXPECT_EQ(ReadU32LE(wav, 24), 16000u);           // sample rate
    EXPECT_EQ(ReadU32LE(wav, 28), 16000u * 2u);      // byte rate
    EXPECT_EQ(ReadU16LE(wav, 32), 2u);    // block align
    EXPECT_EQ(ReadU16LE(wav, 34), 16u);   // bits per sample
    EXPECT_EQ(Tag(wav, 36), "data");
    EXPECT_EQ(ReadU32LE(wav, 40), pcm.size() * 2u);  // data byte count
}

TEST(LlmSpeechWav, SamplesAreLittleEndian) {
    std::vector<int16_t> pcm = {0x0102};
    auto wav = EncodeWavPcm16Mono(pcm.data(), pcm.size(), 16000);
    ASSERT_EQ(wav.size(), 46u);
    EXPECT_EQ(wav[44], 0x02);  // low byte first
    EXPECT_EQ(wav[45], 0x01);
}

TEST(LlmSpeechWav, EmptyPcmStillHasHeader) {
    auto wav = EncodeWavPcm16Mono(nullptr, 0, 16000);
    ASSERT_EQ(wav.size(), 44u);
    EXPECT_EQ(ReadU32LE(wav, 40), 0u);
}

TEST(LlmSpeechRequest, BuildsAzureSpeechUrl) {
    LlmSpeechConfig cfg;
    cfg.endpoint = "https://resource.cognitiveservices.azure.com/";
    EXPECT_EQ(BuildLlmSpeechUrl(cfg),
              "https://resource.cognitiveservices.azure.com/"
              "speechtotext/transcriptions:transcribe?api-version=2025-10-15");
}

TEST(LlmSpeechRequest, BuildsTranslateDefinition) {
    onekey::polish::PolishContext ctx;
    ctx.style = "translate";
    ctx.target_language = "ja";
    auto j = nlohmann::json::parse(BuildLlmSpeechDefinition(ctx));
    EXPECT_TRUE(j["enhancedMode"]["enabled"]);
    EXPECT_EQ(j["enhancedMode"]["task"], "translate");
    EXPECT_EQ(j["enhancedMode"]["targetLanguage"], "ja");
    EXPECT_TRUE(j["enhancedMode"]["prompt"].is_array());
}

TEST(LlmSpeechRequest, RejectsUnsupportedTranslateTarget) {
    onekey::polish::PolishContext ctx;
    ctx.style = "translate";
    ctx.target_language = "ru";
    EXPECT_THROW(BuildLlmSpeechDefinition(ctx), std::invalid_argument);
}

TEST(LlmSpeechResponse, CombinesPhrases) {
    EXPECT_EQ(ParseLlmSpeechText(
                  R"({"combinedPhrases":[{"text":"hello"},{"text":"world"}]})"),
              "hello world");
}

TEST(LlmSpeechResponse, MissingCombinedPhrasesIsEmpty) {
    EXPECT_TRUE(ParseLlmSpeechText(R"({"phrases":[]})").empty());
}

TEST(LlmSpeechBackend, ConstructsWithConfig) {
    LlmSpeechConfig cfg;
    cfg.endpoint = "https://r.cognitiveservices.azure.com";
    cfg.key = "fake";
    // Construction must not throw or perform IO.
    EXPECT_NO_THROW({ LlmSpeechBackend backend(cfg); });
}
