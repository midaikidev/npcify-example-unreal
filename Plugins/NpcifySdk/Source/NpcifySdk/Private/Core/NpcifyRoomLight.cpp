#include "Core/NpcifyRoomLight.h"

#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    namespace
    {
        constexpr double Pi = FNpcifyRotationMath::Pi;

        std::array<double, 9> Basis(const FNpcifyVec3& D)
        {
            return {
                0.282095, 0.488603 * D.Y, 0.488603 * D.Z, 0.488603 * D.X, 1.092548 * D.X * D.Y, 1.092548 * D.Y * D.Z,
                0.315392 * (3 * D.Z * D.Z - 1), 1.092548 * D.X * D.Z, 0.546274 * (D.X * D.X - D.Y * D.Y)};
        }

        double Luma(const FNpcifyVec3& C) { return 0.2126 * C.X + 0.7152 * C.Y + 0.0722 * C.Z; }
        double Largest(const FNpcifyVec3& C) { return std::max({C.X, C.Y, C.Z}); }
        double Smallest(const FNpcifyVec3& C) { return std::min({C.X, C.Y, C.Z}); }
        double Ratio(const FNpcifyVec3& C) { return Largest(C) / std::max(1e-6, Smallest(C)); }

        FNpcifyVec3 Positive(const FNpcifyVec3& C)
        {
            return {std::max(C.X, 0.0), std::max(C.Y, 0.0), std::max(C.Z, 0.0)};
        }

        /** K 1: the colour, K 0: its grey. */
        FNpcifyVec3 GreyPull(const FNpcifyVec3& C, double K)
        {
            const double G = (C.X + C.Y + C.Z) / 3.0;
            return {G + K * (C.X - G), G + K * (C.Y - G), G + K * (C.Z - G)};
        }
    }

    FNpcifyVec3 FNpcifyRoomLight::IrradianceAt(const std::array<FNpcifyVec3, 9>& C, const FNpcifyVec3& N)
    {
        return C[0] * 0.886227 + C[1] * (2 * 0.511664 * N.Y) + C[2] * (2 * 0.511664 * N.Z) + C[3] * (2 * 0.511664 * N.X) +
            C[4] * (2 * 0.429043 * N.X * N.Y) + C[5] * (2 * 0.429043 * N.Y * N.Z) + C[6] * (0.743125 * N.Z * N.Z - 0.247708) +
            C[7] * (2 * 0.429043 * N.X * N.Z) + C[8] * (0.429043 * (N.X * N.X - N.Y * N.Y));
    }

    FNpcifyRoomLight FNpcifyRoomLight::FromViews(const FNpcifySplatCloud::FLightViews& Views)
    {
        constexpr int Side = FNpcifySplatCloud::LightSide;
        constexpr double Step = 2.0 / Side;
        std::array<FNpcifyVec3, 9> Terms{};
        for (int F = 0; F < 6; ++F)
        {
            const std::vector<float>& View = Views[static_cast<size_t>(F)];
            if (View.size() < static_cast<size_t>(Side) * Side * 3) continue;
            FNpcifyVec3 Forward, Up;
            FNpcifySplatCloud::LightFace(F, Forward, Up);
            const FNpcifyVec3 Right = FNpcifyVec3::Cross(Forward, Up);
            for (int Py = 0; Py < Side; ++Py)
            {
                for (int Px = 0; Px < Side; ++Px)
                {
                    const double X = -1.0 + (Px + 0.5) * Step;
                    const double Y = -1.0 + (Py + 0.5) * Step;
                    const float* L = &View[static_cast<size_t>(Py * Side + Px) * 3];
                    // The solid angle of the pixel.
                    const double Weight = Step * Step / std::pow(1.0 + X * X + Y * Y, 1.5);
                    const std::array<double, 9> B = Basis((Forward + Right * X + Up * Y).Normalized());
                    for (size_t K = 0; K < 9; ++K) Terms[K] = Terms[K] + FNpcifyVec3(L[0], L[1], L[2]) * (B[K] * Weight);
                }
            }
        }
        FNpcifyRoomLight Out;
        const FNpcifyVec3 Strong(Luma(Terms[3]), Luma(Terms[1]), Luma(Terms[2]));
        FNpcifyVec3 Way = Strong.Length() > 0.0 ? Strong.Normalized() : FNpcifyVec3(0.0, 1.0, 0.0);
        // At least 20 degrees up: the shadow of the character stays near its feet.
        const double Lowest = std::sin(20.0 * Pi / 180.0);
        if (Way.Y < Lowest)
        {
            const double Flat = std::hypot(Way.X, Way.Z) > 0.0 ? std::hypot(Way.X, Way.Z) : 1.0;
            const double Cosine = std::cos(std::asin(Lowest));
            Way = {Way.X / Flat * Cosine, Lowest, Way.Z / Flat * Cosine};
        }
        const FNpcifyVec3 Along = Positive((Terms[3] * Way.X + Terms[1] * Way.Y + Terms[2] * Way.Z) * (1.0 / 0.488603));
        const std::array<double, 9> B = Basis(Way);
        const auto Cap = [&B](double Sum, double Color) { return 0.8 * Sum / (B[0] * 1.0001 + 1e-9) / std::max(Color, 1e-9); };
        const double Share = std::max(0.0, std::min({Cap(Terms[0].X, Along.X), Cap(Terms[0].Y, Along.Y), Cap(Terms[0].Z, Along.Z), 1.0}));
        Out.KeyDirection = Way;
        Out.KeyColor = Along * Share;
        for (size_t K = 0; K < 9; ++K) Out.Rest[K] = Terms[K] - Out.KeyColor * B[K];
        const FNpcifyVec3 Shadow = IrradianceAt(Out.Rest, {0.0, 1.0, 0.0});
        const FNpcifyVec3 Lit = Shadow + Out.KeyColor * std::max(0.0, Way.Y);
        Out.Tint = {Shadow.X / std::max(Lit.X, 1e-6), Shadow.Y / std::max(Lit.Y, 1e-6), Shadow.Z / std::max(Lit.Z, 1e-6)};
        Out.Mean = Terms[0] * (1.0 / (0.282095 * 4.0 * Pi));
        return Out;
    }

    FNpcifyRoomLight FNpcifyRoomLight::Limited(double MaxTint, double Low, double High) const
    {
        double K = 1.0;
        if (Ratio(Mean) > MaxTint)
        {
            double From = 0.0;
            double To = 1.0;
            for (int I = 0; I < 40; ++I)
            {
                const double Middle = (From + To) / 2.0;
                (Ratio(GreyPull(Mean, Middle)) > MaxTint ? To : From) = Middle;
            }
            K = From;
        }
        const double Brightness = (Mean.X + Mean.Y + Mean.Z) / 3.0;
        const double S = std::min(std::max(Brightness, Low), High) / std::max(Brightness, 1e-6);
        FNpcifyRoomLight Out = *this;
        for (FNpcifyVec3& Term : Out.Rest) Term = GreyPull(Term, K) * S;
        Out.KeyColor = Positive(GreyPull(KeyColor, K)) * S;
        Out.Mean = GreyPull(Mean, K) * S;
        return Out;
    }

    FNpcifyCharacterLight FNpcifyCharacterLight::From(
        const std::optional<FNpcifyRoomLight>& Light,
        const FNpcifyRoomLightFallback& Fallback,
        double Floor)
    {
        FNpcifyCharacterLight Out;
        double Elevation = 0.5;
        if (Light)
        {
            Out.Sky = FNpcifyRoomLight::IrradianceAt(Light->Rest, {0.0, 1.0, 0.0});
            Out.Ground = Positive(FNpcifyRoomLight::IrradianceAt(Light->Rest, {0.0, -1.0, 0.0}));
            Out.KeyColor = Light->KeyColor;
            Out.KeyDirection = Light->KeyDirection;
            Elevation = std::max(0.0, std::min(1.0, Light->KeyDirection.Y));
        }
        else
        {
            Out.Sky = Fallback.Sky * Fallback.HemisphereIntensity;
            Out.Ground = Fallback.Ground * Fallback.HemisphereIntensity;
            Out.KeyColor = Fallback.KeyColor * Fallback.KeyIntensity;
            Out.KeyDirection = Fallback.KeyDirection;
        }
        // The light on a face that looks to the side of the room: a quarter of the key light.
        const double Face = (Luma(Out.Sky) + Luma(Out.Ground)) / 2.0 + Luma(Out.KeyColor) * std::sqrt(1.0 - Elevation * Elevation) * 0.25;
        const double Plain = 0.7 * Pi / 1.9 + 1.2 * Pi / 1.9 / std::sqrt(1.0 + 1.5 * 1.5 + 1.0);
        Out.FaceLevel = Face / Plain;
        Out.Gain = Out.FaceLevel > 0.0 && Out.FaceLevel < Floor ? Floor / Out.FaceLevel : 1.0;
        Out.Sky = Out.Sky * Out.Gain;
        Out.Ground = Out.Ground * Out.Gain;
        Out.KeyColor = Out.KeyColor * Out.Gain;
        return Out;
    }
}
