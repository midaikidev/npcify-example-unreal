#include "Core/NpcifyVoiceRecording.h"

#include "Core/NpcifySpeechInput.h"

#include <algorithm>

namespace Npcify
{
    FNpcifyVoiceRecording::FNpcifyVoiceRecording()
    {
        Stream.OnText = [this](const std::string& Text)
        {
            Pcm.clear();
            if (OnText) OnText(Text);
        };
        Stream.OnFailed = [this](const std::string&, const FNpcifyMsgPackValue&)
        {
            // While the player speaks, the recording goes on: its end uploads it.
            if (!bRecording) Upload();
        };
    }

    void FNpcifyVoiceRecording::Start(const std::string& InConversationId, const std::string& InLanguage)
    {
        Cancel();
        ConversationId = InConversationId;
        Language = InLanguage;
        Converter.Reset();
        bRecording = true;
        bStreamTried = false;
    }

    void FNpcifyVoiceRecording::Push(const float* Interleaved, size_t FrameCount, int32_t Channels, int32_t InputRate)
    {
        if (!bRecording)
        {
            return;
        }
        std::vector<int16_t> Added;
        Converter.Push(Interleaved, FrameCount, Channels, InputRate, Added);
        Added.resize(std::min(Added.size(), static_cast<size_t>(SpeechAudio::MaxSamples) - Pcm.size()));
        Pcm.insert(Pcm.end(), Added.begin(), Added.end());
        if (bStreamTried)
        {
            // A stream that failed ignores it.
            Stream.Audio(Added);
        }
        else if (Pcm.size() >= static_cast<size_t>(SpeechAudio::MinHoldSeconds * SpeechAudio::SampleRate))
        {
            bStreamTried = true;
            Stream.Begin(ConversationId, Language, false, std::string());
            Stream.Audio(Pcm);
        }
    }

    bool FNpcifyVoiceRecording::Finish()
    {
        if (!bRecording || Pcm.size() < static_cast<size_t>(SpeechAudio::SampleRate / 10))
        {
            Cancel();
            return false;
        }
        bRecording = false;
        if (Stream.IsStarted())
        {
            Stream.End();
        }
        else
        {
            // No connection yet: the file does not wait for it.
            Upload();
        }
        return true;
    }

    void FNpcifyVoiceRecording::Cancel()
    {
        bRecording = false;
        Pcm.clear();
        Stream.Abandon();
    }

    void FNpcifyVoiceRecording::Upload()
    {
        const std::vector<uint8_t> Wav = SpeechAudio::EncodeWav(Pcm);
        Cancel();
        if (OnUpload) OnUpload(Wav);
    }
}
