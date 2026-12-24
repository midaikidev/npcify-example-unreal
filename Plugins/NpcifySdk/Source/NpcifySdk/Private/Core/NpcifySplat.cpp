#include "Core/NpcifySplat.h"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Npcify
{
    namespace
    {
        constexpr uint32_t SpzMagic = 0x5053474eU;
        constexpr size_t HeaderBytes = 16;
        /** Position 9, alpha 1, colour 3, size 3 and rotation 3. */
        constexpr size_t PointBytes = 19;
        /** A splat with less than half a step of alpha does not show. */
        constexpr float MinAlpha = 0.5f / 255.0f;
        constexpr int SortBits = 16;
        /** The largest sorted distance, metres. Splats behind it have the same depth. */
        constexpr float SortReach = 256.0f;
        constexpr float NearPlane = 0.03f;
        /** A splat whose middle is farther outside the view than this does not show (Spark's clipXY). */
        constexpr float ClipShare = 1.4f;
        constexpr float BlurPixels = 0.3f;

        struct FInflater
        {
            z_stream Stream{};
            bool bOpen = false;

            FInflater(const uint8_t* Data, size_t Size)
            {
                Stream.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(Data));
                Stream.avail_in = static_cast<uInt>(Size);
                bOpen = inflateInit2(&Stream, 15 + 16) == Z_OK;
            }
            ~FInflater()
            {
                if (bOpen) inflateEnd(&Stream);
            }
            /** Reads exactly Size bytes. */
            bool Read(uint8_t* Out, size_t Size)
            {
                if (!bOpen) return false;
                Stream.next_out = reinterpret_cast<Bytef*>(Out);
                Stream.avail_out = static_cast<uInt>(Size);
                while (Stream.avail_out > 0)
                {
                    const int Status = inflate(&Stream, Z_NO_FLUSH);
                    if (Status == Z_STREAM_END) break;
                    if (Status != Z_OK) return false;
                }
                return Stream.avail_out == 0;
            }
        };

        float ToLinear(float C)
        {
            return C <= 0.04045f ? C / 12.92f : std::pow((C + 0.055f) / 1.055f, 2.4f);
        }

        struct FVec
        {
            float X, Y, Z;
        };

        FVec Single(const FNpcifyVec3& V)
        {
            return {static_cast<float>(V.X), static_cast<float>(V.Y), static_cast<float>(V.Z)};
        }

        float Dot(const FVec& A, const FVec& B) { return A.X * B.X + A.Y * B.Y + A.Z * B.Z; }

        /** The colour of a picture at U, V (0 to 1), linear. */
        void Sample(const FNpcifyRoomPicture& Picture, double U, double V, float* Out)
        {
            Out[0] = Out[1] = Out[2] = 0.0f;
            const int W = Picture.PixelsWide;
            const int H = Picture.PixelsHigh;
            if (W <= 0 || H <= 0 || Picture.Pixels.size() < static_cast<size_t>(W) * static_cast<size_t>(H) * 3U) return;
            const int X = std::clamp(static_cast<int>(U * W), 0, W - 1);
            const int Y = std::clamp(static_cast<int>(V * H), 0, H - 1);
            const uint8_t* P = &Picture.Pixels[(static_cast<size_t>(Y) * static_cast<size_t>(W) + static_cast<size_t>(X)) * 3U];
            for (int K = 0; K < 3; ++K) Out[K] = ToLinear(static_cast<float>(P[K]) / 255.0f);
        }
    }

    double FNpcifyRoomPicture::Hit(const FNpcifyVec3& Eye, const FNpcifyVec3& Way, double& U, double& V) const
    {
        const FNpcifyVec3 N = Normal();
        const double Along = FNpcifyVec3::Dot(Way, N);
        if (std::fabs(Along) < 1e-12 || Width <= 0.0 || Height <= 0.0) return -1.0;
        const double T = FNpcifyVec3::Dot(Center - Eye, N) / Along;
        if (!(T > 0.0)) return -1.0;
        const FNpcifyVec3 At = Eye + Way * T - Center;
        U = FNpcifyVec3::Dot(At, Right) / Width + 0.5;
        V = 0.5 - At.Y / Height;
        return U >= 0.0 && U <= 1.0 && V >= 0.0 && V <= 1.0 ? T : -1.0;
    }

    bool FNpcifySplatCloud::Decode(
        const uint8_t* Data,
        size_t Size,
        const std::vector<FNpcifyRoomBox>& Cuts,
        std::string& OutError,
        const FNpcifySplatLimits& Limits)
    {
        *this = FNpcifySplatCloud();
        if (Size > Limits.MaxBytes)
        {
            OutError = "The splat file has more than " + std::to_string(Limits.MaxBytes) + " bytes.";
            return false;
        }
        FInflater File(Data, Size);
        std::array<uint8_t, HeaderBytes> Head{};
        uint32_t Numbers[3] = {};
        if (Data == nullptr || !File.Read(Head.data(), Head.size()))
        {
            OutError = "The splat file is not an SPZ file.";
            return false;
        }
        for (size_t I = 0; I < 3; ++I)
        {
            for (size_t K = 0; K < 4; ++K) Numbers[I] |= static_cast<uint32_t>(Head[I * 4 + K]) << (8U * K);
        }
        const int Fraction = Head[13];
        if (Numbers[0] != SpzMagic || Numbers[1] != 2U || Head[12] != 0 || Fraction > 23)
        {
            OutError = "The splat file is not SPZ version 2 without spherical harmonics.";
            return false;
        }
        const size_t Points = Numbers[2];
        // Deflate makes a file at most 1032 times larger: a header that asks for more is not true.
        if (Points == 0 || Points > Limits.MaxPoints || Points * PointBytes > Size * 1032U)
        {
            OutError = "The splat file has " + std::to_string(Points) + " points, and the limit is " + std::to_string(Limits.MaxPoints) + ".";
            return false;
        }
        std::vector<uint8_t> Bytes(Points * PointBytes);
        if (!File.Read(Bytes.data(), Bytes.size()))
        {
            OutError = "The splat file is damaged or not complete.";
            return false;
        }
        const uint8_t* Place = Bytes.data();
        const uint8_t* Alpha = Place + Points * 9;
        const uint8_t* Color = Alpha + Points;
        const uint8_t* Scale = Color + Points * 3;
        const uint8_t* Turn = Scale + Points * 3;
        const float Unit = 1.0f / static_cast<float>(1U << static_cast<unsigned>(Fraction));
        std::array<uint8_t, 256> Shades{};
        for (int I = 0; I < 256; ++I)
        {
            const float C = 0.5f + 0.28209479f * ((static_cast<float>(I) / 255.0f - 0.5f) / 0.15f);
            Shades[static_cast<size_t>(I)] = static_cast<uint8_t>(std::clamp(C * 255.0f + 0.5f, 0.0f, 255.0f));
        }
        const size_t Cells = (Points + Width - 1) / Width * Width;
        Positions.reserve(Cells * 4);
        Colors.reserve(Cells * 4);
        Scales.reserve(Cells * 4);
        Turns.reserve(Cells * 4);
        for (size_t I = 0; I < Points; ++I)
        {
            float V[3];
            for (size_t K = 0; K < 3; ++K)
            {
                const uint8_t* B = Place + I * 9 + K * 3;
                // The top byte has the sign.
                const int32_t Fixed = (static_cast<int32_t>(static_cast<int8_t>(B[2])) * 65536) + (B[1] * 256) + B[0];
                V[K] = static_cast<float>(Fixed) * Unit;
            }
            if (Alpha[I] == 0) continue;
            const bool bCut = std::any_of(Cuts.begin(), Cuts.end(), [&V](const FNpcifyRoomBox& Box) {
                return V[0] > Box.Min.X && V[1] > Box.Min.Y && V[2] > Box.Min.Z && V[0] < Box.Max.X && V[1] < Box.Max.Y && V[2] < Box.Max.Z;
            });
            if (bCut) continue;
            Positions.insert(Positions.end(), {V[0], V[1], V[2], 1.0f});
            const uint8_t* C = Color + I * 3;
            const uint8_t* S = Scale + I * 3;
            const uint8_t* R = Turn + I * 3;
            Colors.insert(Colors.end(), {Shades[C[0]], Shades[C[1]], Shades[C[2]], Alpha[I]});
            Scales.insert(Scales.end(), {S[0], S[1], S[2], 255});
            Turns.insert(Turns.end(), {R[0], R[1], R[2], 255});
        }
        Total = static_cast<int>(Points);
        Count = static_cast<int>(Positions.size() / 4);
        if (Count == 0)
        {
            OutError = "The splat file has no point that shows.";
            return false;
        }
        const size_t Used = static_cast<size_t>(GetRows()) * Width * 4;
        Positions.resize(Used);
        Colors.resize(Used);
        Scales.resize(Used);
        Turns.resize(Used);
        return true;
    }

    int FNpcifySplatCloud::Sort(
        const FNpcifyVec3& InEye,
        const FNpcifyVec3& InForward,
        double InMinCos,
        const std::vector<FNpcifyRoomPicture>& Pictures,
        std::vector<float>& OutOrder) const
    {
        const FVec Eye = Single(InEye);
        const FVec Forward = Single(InForward);
        const float MinCos = static_cast<float>(InMinCos);
        // No picture is nearer than this: most splats need no test against the pictures.
        double Nearest = std::numeric_limits<double>::infinity();
        for (const FNpcifyRoomPicture& Picture : Pictures)
        {
            Nearest = std::min(Nearest, std::fabs(FNpcifyVec3::Dot(Picture.Center - InEye, Picture.Normal())));
        }
        const float PictureSquared = static_cast<float>(Nearest * Nearest);
        std::vector<uint32_t> Keys, Ids;
        Keys.reserve(static_cast<size_t>(Count));
        Ids.reserve(static_cast<size_t>(Count));
        const float KeyScale = static_cast<float>((1U << SortBits) - 1U) / std::sqrt(SortReach);
        for (int I = 0; I < Count; ++I)
        {
            const float* P = &Positions[static_cast<size_t>(I) * 4];
            const FVec D{P[0] - Eye.X, P[1] - Eye.Y, P[2] - Eye.Z};
            const float Squared = Dot(D, D);
            // Near splats stay: they are large in the picture.
            if (MinCos > -1.0f && Squared > 0.25f && Dot(D, Forward) < MinCos * std::sqrt(Squared)) continue;
            if (Squared > PictureSquared)
            {
                const FNpcifyVec3 Way(D.X, D.Y, D.Z);
                double U = 0.0;
                double V = 0.0;
                const bool bHidden = std::any_of(Pictures.begin(), Pictures.end(), [&](const FNpcifyRoomPicture& Picture) {
                    const double T = Picture.Hit(InEye, Way, U, V);
                    return T > 0.0 && T < 1.0;
                });
                if (bHidden) continue;
            }
            // The square root gives near splats finer steps.
            const float Key = std::min(std::sqrt(std::sqrt(Squared)) * KeyScale, 65535.0f);
            Keys.push_back(65535U - static_cast<uint32_t>(Key));
            Ids.push_back(static_cast<uint32_t>(I));
        }
        const size_t Found = Ids.size();
        std::vector<uint32_t> OtherKeys(Found), OtherIds(Found);
        for (unsigned Shift = 0; Shift < SortBits; Shift += 8)
        {
            std::array<uint32_t, 257> Start{};
            for (const uint32_t Key : Keys) ++Start[((Key >> Shift) & 255U) + 1U];
            for (size_t B = 0; B < 256; ++B) Start[B + 1] += Start[B];
            for (size_t I = 0; I < Found; ++I)
            {
                const uint32_t To = Start[(Keys[I] >> Shift) & 255U]++;
                OtherKeys[To] = Keys[I];
                OtherIds[To] = Ids[I];
            }
            Keys.swap(OtherKeys);
            Ids.swap(OtherIds);
        }
        OutOrder.assign(static_cast<size_t>(GetRows()) * Width, -1.0f);
        for (size_t I = 0; I < Found; ++I) OutOrder[I] = static_cast<float>(Ids[I]);
        return static_cast<int>(Found);
    }

    void FNpcifySplatCloud::LightFace(int Face, FNpcifyVec3& Forward, FNpcifyVec3& Up)
    {
        static const double Faces[6][6] = {
            {1, 0, 0, 0, -1, 0}, {-1, 0, 0, 0, -1, 0}, {0, 1, 0, 0, 0, 1},
            {0, -1, 0, 0, 0, -1}, {0, 0, 1, 0, -1, 0}, {0, 0, -1, 0, -1, 0},
        };
        const double* F = Faces[std::clamp(Face, 0, 5)];
        Forward = {F[0], F[1], F[2]};
        Up = {F[3], F[4], F[5]};
    }

    FNpcifySplatCloud::FLightViews FNpcifySplatCloud::DrawLightViews(
        const FNpcifyVec3& Center,
        const std::vector<FNpcifyRoomPicture>& Pictures) const
    {
        FLightViews Views;
        struct FFace
        {
            FVec Forward, Up, Right;
            std::vector<float> Depth;
        };
        std::array<FFace, 6> Faces;
        for (int F = 0; F < 6; ++F)
        {
            FNpcifyVec3 Forward, Up;
            LightFace(F, Forward, Up);
            const FNpcifyVec3 Right = FNpcifyVec3::Cross(Forward, Up);
            FFace& Face = Faces[static_cast<size_t>(F)];
            Face = {Single(Forward), Single(Up), Single(Right), std::vector<float>(LightSide * LightSide, std::numeric_limits<float>::infinity())};
            std::vector<float>& View = Views[static_cast<size_t>(F)];
            View.assign(static_cast<size_t>(LightSide) * LightSide * 3, 0.0f);
            for (int Y = 0; Y < LightSide; ++Y)
            {
                for (int X = 0; X < LightSide; ++X)
                {
                    const FNpcifyVec3 Way = Forward + Right * ((X + 0.5) * 2.0 / LightSide - 1.0) + Up * ((Y + 0.5) * 2.0 / LightSide - 1.0);
                    const size_t Cell = static_cast<size_t>(Y * LightSide + X);
                    for (const FNpcifyRoomPicture& Picture : Pictures)
                    {
                        double U = 0.0;
                        double V = 0.0;
                        const double T = Picture.Hit(Center, Way, U, V);
                        if (T <= 0.0 || T >= Face.Depth[Cell]) continue;
                        Face.Depth[Cell] = static_cast<float>(T);
                        Sample(Picture, U, V, &View[Cell * 3]);
                    }
                }
            }
        }
        std::array<float, 256> Sizes{}, Linear{};
        for (int I = 0; I < 256; ++I)
        {
            Sizes[static_cast<size_t>(I)] = std::exp(static_cast<float>(I) / 16.0f - 10.0f);
            Linear[static_cast<size_t>(I)] = ToLinear(static_cast<float>(I) / 255.0f);
        }
        std::vector<float> Order;
        const int Found = Sort(Center, {0.0, 0.0, 1.0}, -1.0, {}, Order);
        const FVec Eye = Single(Center);
        constexpr float Half = LightSide * 0.5f;
        for (int N = 0; N < Found; ++N)
        {
            const size_t I = static_cast<size_t>(Order[static_cast<size_t>(N)]) * 4;
            const FVec D{Positions[I] - Eye.X, Positions[I + 1] - Eye.Y, Positions[I + 2] - Eye.Z};
            bool bAxes = false;
            FVec Axis[3] = {};
            for (size_t F = 0; F < 6; ++F)
            {
                const FFace& Face = Faces[F];
                const float Depth = Dot(D, Face.Forward);
                if (Depth <= NearPlane) continue;
                const float X = Dot(D, Face.Right) / Depth;
                const float Y = Dot(D, Face.Up) / Depth;
                if (std::fabs(X) > ClipShare || std::fabs(Y) > ClipShare) continue;
                if (!bAxes)
                {
                    bAxes = true;
                    const float Qx = static_cast<float>(Turns[I]) / 127.5f - 1.0f;
                    const float Qy = static_cast<float>(Turns[I + 1]) / 127.5f - 1.0f;
                    const float Qz = static_cast<float>(Turns[I + 2]) / 127.5f - 1.0f;
                    const float Qw = std::sqrt(std::max(0.0f, 1.0f - Qx * Qx - Qy * Qy - Qz * Qz));
                    const float Sx = Sizes[Scales[I]];
                    const float Sy = Sizes[Scales[I + 1]];
                    const float Sz = Sizes[Scales[I + 2]];
                    Axis[0] = {(1 - 2 * (Qy * Qy + Qz * Qz)) * Sx, 2 * (Qx * Qy + Qw * Qz) * Sx, 2 * (Qx * Qz - Qw * Qy) * Sx};
                    Axis[1] = {2 * (Qx * Qy - Qw * Qz) * Sy, (1 - 2 * (Qx * Qx + Qz * Qz)) * Sy, 2 * (Qy * Qz + Qw * Qx) * Sy};
                    Axis[2] = {2 * (Qx * Qz + Qw * Qy) * Sz, 2 * (Qy * Qz - Qw * Qx) * Sz, (1 - 2 * (Qx * Qx + Qy * Qy)) * Sz};
                }
                // The covariance in pixels.
                float A = 0.0f;
                float B = 0.0f;
                float C = 0.0f;
                for (const FVec& Side : Axis)
                {
                    const float Along = Dot(Side, Face.Forward);
                    const float U = (Dot(Side, Face.Right) - X * Along) / Depth * Half;
                    const float V = (Dot(Side, Face.Up) - Y * Along) / Depth * Half;
                    A += U * U;
                    B += U * V;
                    C += V * V;
                }
                const float Before = std::max(A * C - B * B, 0.0f);
                A += BlurPixels;
                C += BlurPixels;
                const float Det = A * C - B * B;
                const float Alpha = static_cast<float>(Colors[I + 3]) / 255.0f * std::sqrt(Before / Det);
                if (!(Alpha >= MinAlpha)) continue;
                const float Px = (X + 1.0f) * Half;
                const float Py = (Y + 1.0f) * Half;
                // The picture ends at the square root of 8 deviations.
                const float ReachX = std::sqrt(8.0f * A);
                const float ReachY = std::sqrt(8.0f * C);
                const int X0 = std::max(0, static_cast<int>(std::ceil(std::max(Px - ReachX, 0.0f) - 0.5f)));
                const int X1 = static_cast<int>(std::floor(std::min(Px + ReachX, static_cast<float>(LightSide)) - 0.5f));
                const int Y0 = std::max(0, static_cast<int>(std::ceil(std::max(Py - ReachY, 0.0f) - 0.5f)));
                const int Y1 = static_cast<int>(std::floor(std::min(Py + ReachY, static_cast<float>(LightSide)) - 0.5f));
                std::vector<float>& View = Views[F];
                for (int Yi = Y0; Yi <= Y1; ++Yi)
                {
                    const float V = static_cast<float>(Yi) + 0.5f - Py;
                    for (int Xi = X0; Xi <= X1; ++Xi)
                    {
                        const float U = static_cast<float>(Xi) + 0.5f - Px;
                        const float Z2 = (C * U * U - 2.0f * B * U * V + A * V * V) / Det;
                        const size_t Cell = static_cast<size_t>(Yi * LightSide + Xi);
                        if (Z2 > 8.0f || Depth > Face.Depth[Cell]) continue;
                        const float Share = Alpha * std::exp(-0.5f * Z2);
                        if (Share < MinAlpha) continue;
                        for (size_t K = 0; K < 3; ++K)
                        {
                            float& Out = View[Cell * 3 + K];
                            Out += (Linear[Colors[I + K]] - Out) * Share;
                        }
                    }
                }
            }
        }
        return Views;
    }
}
