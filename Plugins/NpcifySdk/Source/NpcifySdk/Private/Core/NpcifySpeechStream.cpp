#include "Core/NpcifySpeechStream.h"

#include "Core/NpcifyActorWire.h"
#include "Core/NpcifySocketIo.h"

#include <algorithm>
#include <cmath>
#include <exception>

namespace Npcify
{
    void FNpcifyPcmStream::Reset()
    {
        Position = 0.0;
        Sum = 0.0;
        Count = 0;
        Rate = 0;
    }

    void FNpcifyPcmStream::Push(const float* Interleaved, size_t FrameCount, int32_t Channels, int32_t InputRate,
        std::vector<int16_t>& Out)
    {
        if (!Interleaved || FrameCount == 0 || Channels <= 0 || InputRate <= 0)
        {
            return;
        }
        if (InputRate != Rate)
        {
            Reset();
            Rate = InputRate;
        }
        // Each output sample averages the input frames of its 1/16,000 s (as ToPcm16Mono16k does).
        const double Step = static_cast<double>(InputRate) / 16000.0;
        for (size_t Frame = 0; Frame < FrameCount; ++Frame)
        {
            double Mono = 0.0;
            for (int32_t Channel = 0; Channel < Channels; ++Channel)
            {
                Mono += Interleaved[Frame * static_cast<size_t>(Channels) + static_cast<size_t>(Channel)];
            }
            Sum += Mono / Channels;
            ++Count;
            Position += 1.0;
            // As ToPcm16Mono16k: an input under 16 kHz gives each frame's value to more than one output sample.
            while (Position >= Step)
            {
                Position -= Step;
                const double Value = std::max(-1.0, std::min(1.0, Sum / std::max(1, Count)));
                Out.push_back(static_cast<int16_t>(std::lround(Value * 32767.0)));
                if (Step >= 1.0)
                {
                    Sum = 0.0;
                    Count = 0;
                }
            }
            if (Step < 1.0)
            {
                Sum = 0.0;
                Count = 0;
            }
        }
    }

    const char* OpenMicStateName(ENpcifyOpenMicState State)
    {
        switch (State)
        {
        case ENpcifyOpenMicState::Listening: return "listening";
        case ENpcifyOpenMicState::Hearing: return "hearing";
        case ENpcifyOpenMicState::Recognizing: return "recognizing";
        case ENpcifyOpenMicState::Held: return "held";
        case ENpcifyOpenMicState::Paused: return "paused";
        default: return "off";
        }
    }

    void FNpcifyOpenMic::Enable(bool bEnabled)
    {
        if (bEnabled == IsEnabled())
        {
            return;
        }
        if (!bEnabled)
        {
            if (State == ENpcifyOpenMicState::Hearing && OnUtteranceCancel) OnUtteranceCancel();
            Partial.clear();
            PreRoll.clear();
            SetState(ENpcifyOpenMicState::Off);
            return;
        }
        EmptyResults = 0;
        VoicedRunMs = SilenceRunMs = UtteranceMs = 0;
        TailLeftMs = 0;
        Floor = -1.0f;
        // A new audio stream: the detector's model starts again.
        if (Vad) Vad->Reset();
        SetState(WaitState());
    }

    bool FNpcifyOpenMic::UseSilero(const uint8_t* Weights, size_t Size, std::string& OutError)
    {
        auto Next = std::make_unique<FNpcifySileroVad>();
        if (!Next->Load(Weights, Size, OutError))
        {
            return false;
        }
        Vad = std::move(Next);
        Partial.clear();
        PreRoll.clear();
        VoicedRunMs = SilenceRunMs = 0;
        return true;
    }

    ENpcifyOpenMicState FNpcifyOpenMic::WaitState() const
    {
        if (bPaused) return ENpcifyOpenMicState::Paused;
        return bHeld ? ENpcifyOpenMicState::Held : ENpcifyOpenMicState::Listening;
    }

    void FNpcifyOpenMic::SetPaused(bool bNextPaused)
    {
        if (bPaused == bNextPaused)
        {
            return;
        }
        bPaused = bNextPaused;
        if (!IsEnabled())
        {
            return;
        }
        if (bPaused && State == ENpcifyOpenMicState::Hearing && OnUtteranceCancel)
        {
            // Nothing of the utterance goes to recognition.
            OnUtteranceCancel();
        }
        Partial.clear();
        PreRoll.clear();
        VoicedRunMs = SilenceRunMs = 0;
        // The guard also after a pause: the input device opens again, and her voice may have ended in the pause.
        TailLeftMs = bPaused ? 0 : Settings.TailMs;
        if (!bPaused && Vad) Vad->Reset();
        if (State != ENpcifyOpenMicState::Recognizing)
        {
            UtteranceMs = 0;
            SetState(WaitState());
        }
    }

    void FNpcifyOpenMic::NewStream()
    {
        Partial.clear();
        PreRoll.clear();
        VoicedRunMs = SilenceRunMs = 0;
        TailLeftMs = Settings.TailMs;
        if (Vad) Vad->Reset();
    }

    void FNpcifyOpenMic::SetHeld(bool bNextHeld)
    {
        const bool bWasHeld = bHeld;
        bHeld = bNextHeld;
        if (!IsEnabled() || bPaused)
        {
            // A pause wins over the hold; SetPaused(false) reads bHeld.
            return;
        }
        if (bHeld && !bWasHeld)
        {
            if (State == ENpcifyOpenMicState::Hearing)
            {
                // She speaks: the utterance would answer a moment that is gone. No barge-in.
                if (OnUtteranceCancel) OnUtteranceCancel();
            }
            if (State != ENpcifyOpenMicState::Recognizing)
            {
                PreRoll.clear();
                VoicedRunMs = 0;
                SetState(ENpcifyOpenMicState::Held);
            }
        }
        else if (!bHeld && bWasHeld && State == ENpcifyOpenMicState::Held)
        {
            TailLeftMs = Settings.TailMs;
            SetState(ENpcifyOpenMicState::Listening);
        }
    }

    void FNpcifyOpenMic::Push(const int16_t* Pcm, size_t Count)
    {
        if (!IsEnabled() || bPaused || !Pcm)
        {
            return;
        }
        Partial.insert(Partial.end(), Pcm, Pcm + Count);
        const size_t Step = Vad ? static_cast<size_t>(FNpcifySileroVad::FrameSamples) : static_cast<size_t>(BlockSamples);
        size_t Offset = 0;
        while (Partial.size() - Offset >= Step)
        {
            if (Vad) VadFrame(Partial.data() + Offset);
            else Block(Partial.data() + Offset);
            Offset += Step;
            if (!IsEnabled())
            {
                break;
            }
        }
        Partial.erase(Partial.begin(), Partial.begin() + static_cast<std::ptrdiff_t>(std::min(Offset, Partial.size())));
    }

    void FNpcifyOpenMic::Block(const int16_t* Samples)
    {
        double Squares = 0.0;
        for (int32_t Index = 0; Index < BlockSamples; ++Index)
        {
            const double Value = Samples[Index] / 32768.0;
            Squares += Value * Value;
        }
        const float Level = static_cast<float>(std::sqrt(Squares / BlockSamples));
        switch (State)
        {
        case ENpcifyOpenMicState::Listening:
        {
            if (TailLeftMs > 0)
            {
                TailLeftMs -= BlockMs;
                return;
            }
            if (Floor < 0.0f) Floor = Level;
            const bool bVoiced = Level >= std::max(Settings.MinLevel, Floor * Settings.OnsetRatio);
            PreRoll.emplace_back(Samples, Samples + BlockSamples);
            const size_t Keep = static_cast<size_t>((Settings.PreRollMs + Settings.OnsetMs) / BlockMs + 1);
            while (PreRoll.size() > Keep) PreRoll.pop_front();
            if (!bVoiced)
            {
                VoicedRunMs = 0;
                // The floor follows the room's noise, never the speech.
                Floor = std::max(0.0005f, Floor * 0.95f + Level * 0.05f);
                return;
            }
            VoicedRunMs += BlockMs;
            if (VoicedRunMs < Settings.OnsetMs)
            {
                return;
            }
            std::vector<int16_t> Start;
            for (const auto& Item : PreRoll) Start.insert(Start.end(), Item.begin(), Item.end());
            PreRoll.clear();
            UtteranceMs = static_cast<int32_t>(Start.size() / 16);
            SilenceRunMs = 0;
            VoicedRunMs = 0;
            SetState(ENpcifyOpenMicState::Hearing);
            if (OnUtteranceStart) OnUtteranceStart(Start);
            return;
        }
        case ENpcifyOpenMicState::Hearing:
        {
            if (OnUtteranceAudio) OnUtteranceAudio(std::vector<int16_t>(Samples, Samples + BlockSamples));
            UtteranceMs += BlockMs;
            const bool bVoiced = Level >= std::max(Settings.MinLevel * 0.7f, Floor * Settings.ReleaseRatio);
            SilenceRunMs = bVoiced ? 0 : SilenceRunMs + BlockMs;
            if (SilenceRunMs >= Settings.EndSilenceMs || UtteranceMs >= Settings.MaxUtteranceMs)
            {
                SetState(ENpcifyOpenMicState::Recognizing);
                if (OnUtteranceEnd) OnUtteranceEnd();
            }
            return;
        }
        default:
            return;
        }
    }

    void FNpcifyOpenMic::VadFrame(const int16_t* Samples)
    {
        // The web's hands-free rule (FNpcifyVadRule) on the probability of each 32 ms frame. The model sees
        // every frame, also in the guard and while held, so its state follows the room.
        constexpr int32_t FrameSamples = FNpcifySileroVad::FrameSamples;
        constexpr int32_t FrameMs = FNpcifySileroVad::FrameMs;
        float Frame[FrameSamples];
        double Squares = 0.0;
        for (int32_t Index = 0; Index < FrameSamples; ++Index)
        {
            Frame[Index] = Samples[Index] / 32768.0f;
            Squares += static_cast<double>(Frame[Index]) * Frame[Index];
        }
        const float Probability = Vad->Process(Frame);
        const float Level = static_cast<float>(std::sqrt(Squares / FrameSamples));
        static const float Gate = std::pow(10.0f, FNpcifyVadRule::LevelGateDbfs / 20.0f);
        const float P = Level >= Gate ? Probability : 0.0f;
        switch (State)
        {
        case ENpcifyOpenMicState::Listening:
        {
            if (TailLeftMs > 0)
            {
                TailLeftMs -= FrameMs;
                return;
            }
            PreRoll.emplace_back(Samples, Samples + FrameSamples);
            const size_t Keep = static_cast<size_t>((FNpcifyVadRule::PreRollMs + FrameMs - 1) / FrameMs);
            while (PreRoll.size() > Keep) PreRoll.pop_front();
            VoicedRunMs = P >= FNpcifyVadRule::StartThreshold ? VoicedRunMs + FrameMs : 0;
            if (VoicedRunMs < FNpcifyVadRule::StartMs)
            {
                return;
            }
            std::vector<int16_t> Start;
            for (const auto& Item : PreRoll) Start.insert(Start.end(), Item.begin(), Item.end());
            PreRoll.clear();
            UtteranceMs = static_cast<int32_t>(Start.size() / 16);
            SilenceRunMs = 0;
            VoicedRunMs = 0;
            SetState(ENpcifyOpenMicState::Hearing);
            if (OnUtteranceStart) OnUtteranceStart(Start);
            return;
        }
        case ENpcifyOpenMicState::Hearing:
        {
            if (OnUtteranceAudio) OnUtteranceAudio(std::vector<int16_t>(Samples, Samples + FrameSamples));
            UtteranceMs += FrameMs;
            SilenceRunMs = P < FNpcifyVadRule::EndThreshold ? SilenceRunMs + FrameMs : 0;
            if (SilenceRunMs >= FNpcifyVadRule::EndSilenceMs || UtteranceMs >= Settings.MaxUtteranceMs)
            {
                SetState(ENpcifyOpenMicState::Recognizing);
                if (OnUtteranceEnd) OnUtteranceEnd();
            }
            return;
        }
        default:
            return;
        }
    }

    void FNpcifyOpenMic::Recognized(const std::string& Text)
    {
        if (State != ENpcifyOpenMicState::Recognizing)
        {
            return;
        }
        const bool bEmpty = Text.find_first_not_of(" \t\r\n") == std::string::npos;
        EmptyResults = bEmpty ? EmptyResults + 1 : 0;
        if (EmptyResults >= Settings.MaxEmptyResults)
        {
            // Noise that the detector takes for speech costs a recognition each time.
            Enable(false);
            if (OnSwitchedOff) OnSwitchedOff("empty_results");
            return;
        }
        AfterUtterance();
    }

    void FNpcifyOpenMic::RecognitionFailed(const std::string& Code, bool bFinal)
    {
        if (!IsEnabled())
        {
            return;
        }
        if (bFinal)
        {
            Enable(false);
            if (OnSwitchedOff) OnSwitchedOff(Code);
            return;
        }
        if (State == ENpcifyOpenMicState::Recognizing || State == ENpcifyOpenMicState::Hearing)
        {
            AfterUtterance();
        }
    }

    void FNpcifyOpenMic::AfterUtterance()
    {
        VoicedRunMs = SilenceRunMs = UtteranceMs = 0;
        PreRoll.clear();
        SetState(WaitState());
    }

    void FNpcifyOpenMic::SetState(ENpcifyOpenMicState Next)
    {
        if (State == Next)
        {
            return;
        }
        State = Next;
        if (OnState) OnState(State);
    }

    bool FNpcifySpeechStream::Begin(const std::string& InConversationId, const std::string& InLanguage, bool bInHandsFree,
        const std::string& InRequestId, bool bInPerception)
    {
        if (IsBusy() || InConversationId.empty())
        {
            return false;
        }
        Phase = EPhase::Starting;
        ConversationId = InConversationId;
        Language = InLanguage;
        bHandsFree = bInHandsFree;
        bPerception = bInPerception;
        RequestId = InRequestId.empty() ? FNpcifyActorWire::MakeEventId() : InRequestId;
        SessionId.clear();
        bStartSent = bEndRequested = false;
        AckId = -1;
        Sequence = 0;
        Pending.clear();
        return true;
    }

    void FNpcifySpeechStream::Audio(const std::vector<int16_t>& Pcm)
    {
        if (Phase != EPhase::Starting && Phase != EPhase::Streaming)
        {
            return;
        }
        if (bEndRequested)
        {
            return;
        }
        const uint8_t* Bytes = reinterpret_cast<const uint8_t*>(Pcm.data());
        Pending.insert(Pending.end(), Bytes, Bytes + Pcm.size() * sizeof(int16_t));
    }

    void FNpcifySpeechStream::End()
    {
        if (Phase == EPhase::Starting || Phase == EPhase::Streaming)
        {
            bEndRequested = true;
        }
    }

    void FNpcifySpeechStream::Cancel()
    {
        Abandon();
    }

    void FNpcifySpeechStream::Abandon()
    {
        if (Phase == EPhase::Idle)
        {
            return;
        }
        if (!SessionId.empty())
        {
            AbandonedSessionId = SessionId;
        }
        else if (Phase == EPhase::Starting && bStartSent && AckId >= 0)
        {
            // The server may still open this session: the next start waits for its answer and cancels it first, so
            // the server never has two starts of this socket at once.
            AbandonedAckId = AckId;
            AbandonedDeadline = Deadline;
        }
        Phase = EPhase::Idle;
        SessionId.clear();
        Pending.clear();
        AckId = -1;
        bStartSent = bEndRequested = false;
    }

    void FNpcifySpeechStream::Disconnected()
    {
        // The server ends the sessions of a closed socket.
        AbandonedSessionId.clear();
        AbandonedAckId = -1;
        if (Phase == EPhase::Idle)
        {
            return;
        }
        Fail("SPEECH_DISCONNECTED");
    }

    void FNpcifySpeechStream::Fail(const std::string& Code, const FNpcifyMsgPackValue& Details)
    {
        Phase = EPhase::Idle;
        Pending.clear();
        SessionId.clear();
        AckId = -1;
        if (OnFailed) OnFailed(Code, Details.IsMap() ? Details : FNpcifyMsgPackValue::MakeMap({}));
    }

    bool FNpcifySpeechStream::IsFinalRefusal(const std::string& Code, bool bInPerception)
    {
        if (bInPerception)
        {
            // The user pays and the owner's hands-free switch does not apply: only the character, the platform,
            // the access and the sign-in stop it for good.
            return Code == "SPEECH_INPUT_NOT_ALLOWED" || Code == "PERCEPTION_NOT_CONFIGURED" || Code == "CONVERSATION_ACCESS_DENIED" ||
                Code == "LOGIN_REQUIRED" || Code == "HANDS_FREE_NOT_ALLOWED";
        }
        return Code == "HANDS_FREE_NOT_ALLOWED" || Code == "SPEECH_INPUT_NOT_ALLOWED" || Code == "INSUFFICIENT_POINTS" ||
            Code == "OWNER_INSUFFICIENT_POINTS" || Code == "LOGIN_REQUIRED" || Code == "SPEECH_RATE_LIMITED" ||
            Code == "CONVERSATION_ACCESS_DENIED" || Code == "PERCEPTION_NOT_CONFIGURED";
    }

    void FNpcifySpeechStream::SendAudio(FNpcifyConversationSession* Socket, bool bAll)
    {
        // The binary event: its header, then the audio as its attachment (as sight frames).
        size_t Offset = 0;
        while (Pending.size() - Offset >= FrameBytes || (bAll && Pending.size() - Offset >= 2))
        {
            size_t Size = std::min(FrameBytes, Pending.size() - Offset);
            Size -= Size % 2;
            Socket->SendText("451-[\"speech:audio\",{\"sessionId\":" + FNpcifySocketIo::JsonString(SessionId) +
                ",\"sequence\":" + std::to_string(Sequence++) + ",\"audio\":{\"_placeholder\":true,\"num\":0}}]");
            Socket->SendBinary(std::vector<uint8_t>(Pending.begin() + static_cast<std::ptrdiff_t>(Offset),
                Pending.begin() + static_cast<std::ptrdiff_t>(Offset + Size)));
            Offset += Size;
        }
        Pending.erase(Pending.begin(), Pending.begin() + static_cast<std::ptrdiff_t>(Offset));
    }

    void FNpcifySpeechStream::Tick(FNpcifyConversationSession* Socket, int64_t InNowMs)
    {
        NowMs = InNowMs;
        if (AbandonedAckId >= 0 && NowMs >= AbandonedDeadline)
        {
            // No answer to the abandoned start: the server's own time limit ends its session.
            AbandonedAckId = -1;
        }
        if (!AbandonedSessionId.empty() && Socket && Socket->IsConnected() && Socket->SendText)
        {
            // An abandoned recording ends on the server before the next one starts.
            Socket->SendText(FNpcifySocketIo::Event("speech:cancel",
                "{\"sessionId\":" + FNpcifySocketIo::JsonString(AbandonedSessionId) + "}"));
            AbandonedSessionId.clear();
        }
        if (Phase == EPhase::Idle)
        {
            return;
        }
        if (AckId >= 0 && NowMs >= Deadline)
        {
            Fail("SPEECH_TIMEOUT");
            return;
        }
        if (!Socket || !Socket->IsConnected() || !Socket->SendText || !Socket->SendBinary)
        {
            return;
        }
        if (Phase == EPhase::Starting)
        {
            if (AbandonedAckId >= 0)
            {
                // One stream on the socket: the abandoned start's answer and its cancel come first.
                return;
            }
            if (!bStartSent)
            {
                std::string Body = "{\"conversationId\":" + FNpcifySocketIo::JsonString(ConversationId) +
                    ",\"requestId\":" + FNpcifySocketIo::JsonString(RequestId) + ",\"send\":false";
                if (!Language.empty()) Body += ",\"language\":" + FNpcifySocketIo::JsonString(Language);
                if (bHandsFree) Body += ",\"handsFree\":true";
                if (bPerception) Body += ",\"perception\":true";
                Body += ",\"format\":{\"encoding\":\"pcm_s16le\",\"sampleRate\":16000,\"channels\":1}}";
                AckId = Socket->NextAckId++;
                Deadline = NowMs + StartTimeoutMs;
                bStartSent = true;
                Socket->SendText(FNpcifySocketIo::Event("speech:start", Body, AckId));
            }
            return;
        }
        if (Phase == EPhase::Streaming)
        {
            SendAudio(Socket, bEndRequested);
            if (bEndRequested)
            {
                AckId = Socket->NextAckId++;
                Deadline = NowMs + StopTimeoutMs;
                Phase = EPhase::Stopping;
                Socket->SendText(FNpcifySocketIo::Event("speech:stop",
                    "{\"sessionId\":" + FNpcifySocketIo::JsonString(SessionId) + "}", AckId));
            }
        }
    }

    bool FNpcifySpeechStream::Ack(int64_t Id, const std::string& Json)
    {
        if (Id >= 0 && Id == AbandonedAckId)
        {
            // The answer to an abandoned start: a session that it opened gets its cancel at the next Tick.
            AbandonedAckId = -1;
            try
            {
                const FNpcifyMsgPackValue Answer = FNpcifyActorWire::ReadArgument(Json);
                const FNpcifyMsgPackValue* Data = Answer.IsMap() ? Answer.FindField("data") : nullptr;
                const FNpcifyMsgPackValue* Session = Data && Data->IsMap() ? Data->FindField("sessionId") : nullptr;
                if (Session && Session->IsString() && !Session->StringValue.empty()) AbandonedSessionId = Session->StringValue;
            }
            catch (const std::exception&)
            {
            }
            return true;
        }
        if (Id < 0 || Id != AckId)
        {
            return false;
        }
        AckId = -1;
        FNpcifyMsgPackValue Answer;
        try
        {
            Answer = FNpcifyActorWire::ReadArgument(Json);
        }
        catch (const std::exception&)
        {
        }
        const FNpcifyMsgPackValue* Ok = Answer.IsMap() ? Answer.FindField("ok") : nullptr;
        const FNpcifyMsgPackValue* Data = Answer.IsMap() ? Answer.FindField("data") : nullptr;
        const FNpcifyMsgPackValue* Error = Answer.IsMap() ? Answer.FindField("error") : nullptr;
        if (!Ok || !Ok->AsBool() || !Data || !Data->IsMap())
        {
            // The whole acknowledgement: the game shows the web chat's dialog for its code.
            Fail(Error && Error->IsString() ? Error->StringValue : std::string("SPEECH_FAILED"), Answer);
            return true;
        }
        if (Phase == EPhase::Starting)
        {
            const FNpcifyMsgPackValue* Session = Data->FindField("sessionId");
            SessionId = Session && Session->IsString() ? Session->StringValue : std::string();
            if (SessionId.empty())
            {
                Fail("SPEECH_FAILED");
                return true;
            }
            Phase = EPhase::Streaming;
            return true;
        }
        if (Phase == EPhase::Stopping)
        {
            const FNpcifyMsgPackValue* Text = Data->FindField("text");
            Phase = EPhase::Idle;
            SessionId.clear();
            if (OnText) OnText(Text && Text->IsString() ? Text->StringValue : std::string());
        }
        return true;
    }
}
