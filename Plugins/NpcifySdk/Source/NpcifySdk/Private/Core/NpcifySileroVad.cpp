#include "Core/NpcifySileroVad.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Npcify
{
    namespace
    {
        // The layers of the 16 kHz branch of silero_vad.onnx 6.2.3, in the order of silero_vad_16k.bin.
        constexpr int32_t SpectrumBins = 129;
        constexpr int32_t Window = 256;
        constexpr int32_t Hop = 128;
        /** 64 context samples, 512 samples, and 64 samples of reflection padding. */
        constexpr int32_t Padded = FNpcifySileroVad::ContextSamples + FNpcifySileroVad::FrameSamples + 64;
        constexpr int32_t Steps = (Padded - Window) / Hop + 1;
        constexpr int32_t Hidden = 128;

        struct FConvShape
        {
            int32_t Out;
            int32_t In;
            int32_t Stride;
        };
        constexpr FConvShape Convs[4] = {{128, SpectrumBins, 1}, {64, 128, 2}, {64, 64, 2}, {128, 64, 1}};

        /** A dot product with four sums: the compiler can use vector instructions without reordering one sum. */
        float Dot(const float* A, const float* B, int32_t Count)
        {
            float S0 = 0.0f, S1 = 0.0f, S2 = 0.0f, S3 = 0.0f;
            int32_t Index = 0;
            for (; Index + 4 <= Count; Index += 4)
            {
                S0 += A[Index] * B[Index];
                S1 += A[Index + 1] * B[Index + 1];
                S2 += A[Index + 2] * B[Index + 2];
                S3 += A[Index + 3] * B[Index + 3];
            }
            for (; Index < Count; ++Index) S0 += A[Index] * B[Index];
            return (S0 + S1) + (S2 + S3);
        }

        float Sigmoid(float Value)
        {
            return 1.0f / (1.0f + std::exp(-Value));
        }

        /** Conv1d with kernel 3 and padding 1, then ReLU. Input [In][TimeIn], output [Out][TimeOut]. */
        int32_t ConvRelu(const FConvShape& Shape, const std::vector<float>& Weight, const std::vector<float>& Bias,
            const float* Input, int32_t TimeIn, float* Output)
        {
            // The input with a zero on each side: no test of the edges in the sums.
            constexpr int32_t MaxIn = 129;
            constexpr int32_t MaxTime = 4;
            float Edged[MaxIn * (MaxTime + 2)];
            const int32_t Width = TimeIn + 2;
            for (int32_t I = 0; I < Shape.In; ++I)
            {
                float* Row = Edged + static_cast<size_t>(I) * Width;
                Row[0] = 0.0f;
                std::memcpy(Row + 1, Input + static_cast<size_t>(I) * TimeIn, sizeof(float) * static_cast<size_t>(TimeIn));
                Row[Width - 1] = 0.0f;
            }
            const int32_t TimeOut = (TimeIn + 2 - 3) / Shape.Stride + 1;
            for (int32_t O = 0; O < Shape.Out; ++O)
            {
                const float* WeightRow = &Weight[static_cast<size_t>(O) * Shape.In * 3U];
                for (int32_t T = 0; T < TimeOut; ++T)
                {
                    const int32_t At = T * Shape.Stride;
                    float S0 = 0.0f, S1 = 0.0f, S2 = 0.0f;
                    for (int32_t I = 0; I < Shape.In; ++I)
                    {
                        const float* W = WeightRow + static_cast<size_t>(I) * 3U;
                        const float* X = Edged + static_cast<size_t>(I) * Width + At;
                        S0 += W[0] * X[0];
                        S1 += W[1] * X[1];
                        S2 += W[2] * X[2];
                    }
                    Output[static_cast<size_t>(O) * TimeOut + T] = std::max(0.0f, Bias[static_cast<size_t>(O)] + (S0 + S1) + S2);
                }
            }
            return TimeOut;
        }

        bool Read(const uint8_t*& Cursor, const uint8_t* End, std::vector<float>& Out, size_t Expected)
        {
            uint32_t Count = 0;
            if (End - Cursor < 4) return false;
            std::memcpy(&Count, Cursor, 4);
            Cursor += 4;
            if (Count != Expected || static_cast<size_t>(End - Cursor) < Expected * 4U) return false;
            Out.resize(Expected);
            // The file is little-endian, as each target of the SDK.
            std::memcpy(Out.data(), Cursor, Expected * 4U);
            Cursor += Expected * 4U;
            return true;
        }
    }

    bool FNpcifySileroVad::Load(const uint8_t* Data, size_t Size, std::string& OutError)
    {
        bLoaded = false;
        const uint8_t* Cursor = Data;
        const uint8_t* End = Data + Size;
        uint32_t Version = 0;
        uint32_t Count = 0;
        if (!Data || Size < 12 || std::memcmp(Data, "NPSV", 4) != 0)
        {
            OutError = "The speech detector weights are not a silero_vad_16k.bin file.";
            return false;
        }
        std::memcpy(&Version, Data + 4, 4);
        std::memcpy(&Count, Data + 8, 4);
        Cursor += 12;
        std::vector<float> OutBiasRead;
        bool bOk = Version == 1 && Count == 15 && Read(Cursor, End, Basis, 258U * Window);
        for (int32_t Index = 0; bOk && Index < 4; ++Index)
        {
            const FConvShape& Shape = Convs[Index];
            bOk = Read(Cursor, End, ConvWeight[Index], static_cast<size_t>(Shape.Out) * Shape.In * 3U) &&
                Read(Cursor, End, ConvBias[Index], static_cast<size_t>(Shape.Out));
        }
        bOk = bOk && Read(Cursor, End, WeightIh, 4U * Hidden * Hidden) && Read(Cursor, End, WeightHh, 4U * Hidden * Hidden) &&
            Read(Cursor, End, BiasIh, 4U * Hidden) && Read(Cursor, End, BiasHh, 4U * Hidden) &&
            Read(Cursor, End, OutWeight, Hidden) && Read(Cursor, End, OutBiasRead, 1) && Cursor == End;
        if (!bOk)
        {
            OutError = "The speech detector weights have a wrong version or size.";
            return false;
        }
        OutBias = OutBiasRead[0];
        bLoaded = true;
        Reset();
        return true;
    }

    void FNpcifySileroVad::Reset()
    {
        std::fill(std::begin(Context), std::end(Context), 0.0f);
        std::fill(std::begin(H), std::end(H), 0.0f);
        std::fill(std::begin(C), std::end(C), 0.0f);
    }

    float FNpcifySileroVad::Process(const float* Frame)
    {
        if (!bLoaded || !Frame) return 0.0f;
        // The context of the frame before, the frame, and a reflection of its end (Pad mode "reflect").
        float Samples[Padded];
        std::memcpy(Samples, Context, sizeof(Context));
        std::memcpy(Samples + ContextSamples, Frame, sizeof(float) * FrameSamples);
        const int32_t Length = ContextSamples + FrameSamples;
        for (int32_t Index = 0; Index < Padded - Length; ++Index) Samples[Length + Index] = Samples[Length - 2 - Index];
        std::memcpy(Context, Samples + Length - ContextSamples, sizeof(Context));

        // The STFT as a convolution with its basis (real parts, then imaginary parts), and the magnitude.
        float Magnitude[SpectrumBins * Steps];
        for (int32_t Step = 0; Step < Steps; ++Step)
        {
            const float* Window0 = Samples + Step * Hop;
            for (int32_t Bin = 0; Bin < SpectrumBins; ++Bin)
            {
                const float Re = Dot(&Basis[static_cast<size_t>(Bin) * Window], Window0, Window);
                const float Im = Dot(&Basis[static_cast<size_t>(Bin + SpectrumBins) * Window], Window0, Window);
                Magnitude[Bin * Steps + Step] = std::sqrt(Re * Re + Im * Im);
            }
        }

        // The encoder: four convolutions with ReLU, time 4 -> 4 -> 2 -> 1 -> 1.
        float A[128 * Steps];
        float B[128 * Steps];
        int32_t Time = ConvRelu(Convs[0], ConvWeight[0], ConvBias[0], Magnitude, Steps, A);
        Time = ConvRelu(Convs[1], ConvWeight[1], ConvBias[1], A, Time, B);
        Time = ConvRelu(Convs[2], ConvWeight[2], ConvBias[2], B, Time, A);
        ConvRelu(Convs[3], ConvWeight[3], ConvBias[3], A, Time, B);

        // The LSTM cell (gate rows in the order input, forget, cell, output).
        float Gates[4 * Hidden];
        for (int32_t Row = 0; Row < 4 * Hidden; ++Row)
        {
            Gates[Row] = Dot(&WeightIh[static_cast<size_t>(Row) * Hidden], B, Hidden) + BiasIh[static_cast<size_t>(Row)] +
                Dot(&WeightHh[static_cast<size_t>(Row) * Hidden], H, Hidden) + BiasHh[static_cast<size_t>(Row)];
        }
        for (int32_t Unit = 0; Unit < Hidden; ++Unit)
        {
            const float In = Sigmoid(Gates[Unit]);
            const float Forget = Sigmoid(Gates[Hidden + Unit]);
            const float Cell = std::tanh(Gates[2 * Hidden + Unit]);
            const float Out = Sigmoid(Gates[3 * Hidden + Unit]);
            C[Unit] = Forget * C[Unit] + In * Cell;
            H[Unit] = Out * std::tanh(C[Unit]);
        }

        // The decoder: ReLU, a 1x1 convolution and a sigmoid.
        float Logit = OutBias;
        for (int32_t Unit = 0; Unit < Hidden; ++Unit) Logit += OutWeight[static_cast<size_t>(Unit)] * std::max(0.0f, H[Unit]);
        return Sigmoid(Logit);
    }
}
