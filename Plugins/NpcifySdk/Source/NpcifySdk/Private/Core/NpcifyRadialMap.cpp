#include "Core/NpcifyHandClearance.h"

#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Npcify
{
    namespace
    {
        constexpr double Unlimited = std::numeric_limits<double>::infinity();
        constexpr int Bins = FNpcifyRadialMap::AngleBins;

        double AngleBin(double Angle)
        {
            const double Turn = Angle / (2.0 * FNpcifyRotationMath::Pi);
            return (Turn - std::floor(Turn)) * Bins;
        }
    }

    bool FNpcifyRadialMap::Build(
        const FNpcifyVec3& InOrigin,
        const FNpcifyVec3& InAxis,
        const std::vector<FNpcifyVec3>& Points,
        FNpcifyRadialMap& Out)
    {
        if (Points.size() < 16)
        {
            return false;
        }
        Out.Origin = InOrigin;
        Out.Axis = InAxis.Normalized();
        const FNpcifyVec3 Helper = std::fabs(Out.Axis.Z) < 0.9 ? FNpcifyVec3(0, 0, 1) : FNpcifyVec3(1, 0, 0);
        Out.Reference = (Helper - Out.Axis * FNpcifyVec3::Dot(Helper, Out.Axis)).Normalized();
        Out.Binormal = FNpcifyVec3::Cross(Out.Axis, Out.Reference);
        double Low = Unlimited;
        double High = -Unlimited;
        for (const FNpcifyVec3& Point : Points)
        {
            const double Height = FNpcifyVec3::Dot(Point - InOrigin, Out.Axis);
            Low = std::min(Low, Height);
            High = std::max(High, Height);
        }
        // A damaged file: a part of 100 m or more is no body.
        if (!(High - Low < 100.0))
        {
            return false;
        }
        Out.Start = std::floor(Low / HeightStep) * HeightStep;
        Out.Heights = std::max(1, static_cast<int>(std::ceil((High - Out.Start) / HeightStep)) + 1);
        std::vector<float> Raw(static_cast<size_t>(Out.Heights * Bins), 0.0f);
        Out.Top.fill(-std::numeric_limits<float>::infinity());
        Out.Bottom.fill(std::numeric_limits<float>::infinity());
        for (const FNpcifyVec3& Point : Points)
        {
            const FNpcifyVec3 Offset = Point - InOrigin;
            const double Height = FNpcifyVec3::Dot(Offset, Out.Axis);
            const double X = FNpcifyVec3::Dot(Offset, Out.Reference);
            const double Y = FNpcifyVec3::Dot(Offset, Out.Binormal);
            const int Row = std::min(Out.Heights - 1, std::max(0, static_cast<int>(std::floor((Height - Out.Start) / HeightStep + 0.5))));
            const int Column = static_cast<int>(std::floor(AngleBin(std::atan2(Y, X)))) % Bins;
            float& Bin = Raw[static_cast<size_t>(Row * Bins + Column)];
            Bin = std::max(Bin, static_cast<float>(std::hypot(X, Y)));
            Out.Top[static_cast<size_t>(Column)] = std::max(Out.Top[static_cast<size_t>(Column)], static_cast<float>(Height));
            Out.Bottom[static_cast<size_t>(Column)] = std::min(Out.Bottom[static_cast<size_t>(Column)], static_cast<float>(Height));
        }
        for (size_t Column = 0; Column < static_cast<size_t>(Bins); ++Column)
        {
            if (!std::isfinite(Out.Top[Column]))
            {
                Out.Top[Column] = static_cast<float>(Low);
                Out.Bottom[Column] = static_cast<float>(Low);
            }
        }
        const auto At = [](const std::vector<float>& From, int Row, int Column)
        {
            return From[static_cast<size_t>(Row * Bins + (Column + Bins) % Bins)];
        };
        // A narrow spike (a strap, a flap) takes the height of the surface beside it.
        std::vector<float> Smooth = Raw;
        for (int Row = 0; Row < Out.Heights; ++Row)
        {
            for (int Column = 0; Column < Bins; ++Column)
            {
                const double Value = At(Raw, Row, Column);
                const double Support = std::max(
                    std::max(At(Raw, Row, Column - 2), At(Raw, Row, Column - 3)),
                    std::max(At(Raw, Row, Column + 2), At(Raw, Row, Column + 3)));
                if (Support > 0.0 && Value > Support * 1.35 && Value - Support > 0.05)
                {
                    Smooth[static_cast<size_t>(Row * Bins + Column)] = static_cast<float>(Support);
                }
            }
        }
        // An empty bin takes the larger of its neighbours on the same height.
        Out.Radius = Smooth;
        for (int Row = 0; Row < Out.Heights; ++Row)
        {
            for (int Column = 0; Column < Bins; ++Column)
            {
                float& Bin = Out.Radius[static_cast<size_t>(Row * Bins + Column)];
                if (!(Bin > 0.0f))
                {
                    Bin = std::max(At(Smooth, Row, Column - 1), At(Smooth, Row, Column + 1));
                }
            }
        }
        Out.MaxRadius = *std::max_element(Out.Radius.begin(), Out.Radius.end());
        return true;
    }

    FNpcifyMapHit FNpcifyRadialMap::Query(const FNpcifyVec3& Point) const
    {
        FNpcifyMapHit Hit;
        const FNpcifyVec3 Offset = Point - Origin;
        const double Height = FNpcifyVec3::Dot(Offset, Axis);
        const double Row = (Height - Start) / HeightStep;
        if (!(Row >= -0.5 && Row <= Heights - 0.5))
        {
            Hit.Depth = -Unlimited;
            return Hit;
        }
        const double X = FNpcifyVec3::Dot(Offset, Reference);
        const double Y = FNpcifyVec3::Dot(Offset, Binormal);
        const double Distance = std::hypot(X, Y);
        if (!(Distance < MaxRadius))
        {
            Hit.Depth = MaxRadius - Distance;
            return Hit;
        }
        const double Angle = AngleBin(std::atan2(Y, X)) - 0.5;
        const int R0 = std::max(0, std::min(Heights - 1, static_cast<int>(std::floor(Row))));
        const int R1 = std::min(Heights - 1, R0 + 1);
        const int C0 = (static_cast<int>(std::floor(Angle)) % Bins + Bins) % Bins;
        const int C1 = (C0 + 1) % Bins;
        const double FC = Angle - std::floor(Angle);
        const double FR = std::min(std::max(Row - R0, 0.0), 1.0);
        const auto At = [this](int R, int C) { return static_cast<double>(Radius[static_cast<size_t>(R * Bins + C)]); };
        const double Surface = (1 - FR) * ((1 - FC) * At(R0, C0) + FC * At(R0, C1)) +
            FR * ((1 - FC) * At(R1, C0) + FC * At(R1, C1));
        const double Radial = Surface - Distance;
        Hit.Depth = Radial;
        if (Radial <= 0.0)
        {
            return Hit;
        }
        // The point can also leave through an open end of the part: take the shortest way out.
        const auto Blend = [&](const std::array<float, AngleBins>& From)
        {
            return (1 - FC) * From[static_cast<size_t>(C0)] + FC * From[static_cast<size_t>(C1)];
        };
        const double Up = bOpenTop ? Blend(Top) - Height : Unlimited;
        const double Down = bOpenBottom ? Height - Blend(Bottom) : Unlimited;
        Hit.Direction = Distance > 1e-6 ? Reference * (X / Distance) + Binormal * (Y / Distance) : Reference;
        const bool bUp = Up < Radial && Up <= Down;
        if (bUp || Down < Radial)
        {
            Hit.bSide = true;
            Hit.SideDepth = Radial;
            Hit.SideDirection = Hit.Direction;
            Hit.Depth = std::max(0.0, bUp ? Up : Down);
            Hit.Direction = bUp ? Axis : Axis * -1.0;
        }
        return Hit;
    }

    double FNpcifyRadialMap::EscapeAlong(const FNpcifyVec3& Point, const FNpcifyVec3& Direction) const
    {
        constexpr double Step = 0.005;
        for (double Distance = Step; Distance <= 0.3; Distance += Step)
        {
            if (Query(Point + Direction * Distance).Depth <= 0.0)
            {
                return Distance;
            }
        }
        return Unlimited;
    }
}
