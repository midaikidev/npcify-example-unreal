#pragma once

#include "Core/NpcifySpeechStream.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Npcify
{
    /**
     * One recording of the player (docs/voice-input.md, "Engine SDKs"). The audio streams while the
     * player speaks. When the stream gives no text (no connection, a timeout, a refusal), the same
     * recording goes as one WAV file, and the answer to that file is the result.
     */
    class FNpcifyVoiceRecording
    {
    public:
        FNpcifyVoiceRecording();
        // The callbacks of Stream point to this object.
        FNpcifyVoiceRecording(const FNpcifyVoiceRecording&) = delete;
        FNpcifyVoiceRecording& operator=(const FNpcifyVoiceRecording&) = delete;

        /** The engine sets it as the Speech of its session and calls its Tick and Disconnected. */
        FNpcifySpeechStream Stream;

        /** The text of the stream; empty when no speech was recognized. */
        std::function<void(const std::string& Text)> OnText;
        /** The stream gave no text: send this file to POST /conversations/:id/speech. */
        std::function<void(const std::vector<uint8_t>& Wav)> OnUpload;

        void Start(const std::string& InConversationId, const std::string& InLanguage);
        /** Audio of the microphone. Nothing goes out before MinHoldSeconds, so a short press costs nothing. */
        void Push(const float* Interleaved, size_t FrameCount, int32_t Channels, int32_t InputRate);
        /**
         * The end of the recording: OnText or OnUpload follows, OnUpload possibly inside this call.
         * False for less than 100 ms of audio: nothing is sent and no callback follows.
         */
        bool Finish();
        /** Discards the recording: no callback follows. */
        void Cancel();

    private:
        void Upload();

        FNpcifyPcmStream Converter;
        std::vector<int16_t> Pcm;
        std::string ConversationId;
        std::string Language;
        bool bRecording = false;
        bool bStreamTried = false;
    };
}
