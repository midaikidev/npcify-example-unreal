#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The speech detector of the open microphone (docs/voice-input.md, "Godot actor host"): the inference of
// Silero VAD 6.2.3 (MIT, https://github.com/snakers4/silero-vad) at 16 kHz in plain C++17, and the start
// and end rule of the web's hands-free voice. Engine-independent; the engine gives the weights.
namespace Npcify
{
    /**
     * The rule on the probabilities of 32 ms frames. The values are those of the web
     * (clients/web-client/src/voice/hands-free/speech-detector.ts, HANDS_FREE_RULE_DEFAULTS, and the
     * pre-roll of frame-buffer.ts): change them there and here together.
     */
    struct FNpcifyVadRule
    {
        /** Speech starts when the probability is at least this ... */
        static constexpr float StartThreshold = 0.5f;
        /** ... for this time without a break. */
        static constexpr int32_t StartMs = 96;
        /** Speech ends when the probability stays under this ... */
        static constexpr float EndThreshold = 0.35f;
        /** ... for this time. */
        static constexpr int32_t EndSilenceMs = 800;
        /** A frame with an RMS level under this counts as silence (probability 0). */
        static constexpr float LevelGateDbfs = -50.0f;
        /** The audio before the detection that goes with the utterance. */
        static constexpr int32_t PreRollMs = 500;
    };

    /** Silero VAD 6.2.3, 16 kHz: 512 samples and the last 64 samples before them, an LSTM state between frames. */
    class FNpcifySileroVad
    {
    public:
        static constexpr int32_t FrameSamples = 512;
        static constexpr int32_t ContextSamples = 64;
        static constexpr int32_t FrameMs = 32;

        /**
         * Reads the weights (silero_vad_16k.bin of clients/godot-client/native/data/silero-vad-6.2.3: "NPSV",
         * version 1). False with an error when the bytes are not those weights.
         */
        bool Load(const uint8_t* Data, size_t Size, std::string& OutError);
        bool IsLoaded() const { return bLoaded; }
        /** The speech probability (0 to 1) of 512 samples in [-1, 1], after the frames before. */
        float Process(const float* Frame);
        /** A new audio stream: the context and the state start again. */
        void Reset();

    private:
        bool bLoaded = false;
        std::vector<float> Basis;
        std::vector<float> ConvWeight[4];
        std::vector<float> ConvBias[4];
        std::vector<float> WeightIh;
        std::vector<float> WeightHh;
        std::vector<float> BiasIh;
        std::vector<float> BiasHh;
        std::vector<float> OutWeight;
        float OutBias = 0.0f;
        float Context[ContextSamples] = {};
        float H[128] = {};
        float C[128] = {};
    };
}
