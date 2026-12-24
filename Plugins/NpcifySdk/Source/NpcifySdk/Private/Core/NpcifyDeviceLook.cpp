#include "Core/NpcifyDeviceLook.h"

#include "NpcifyCameraMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        constexpr double SlowestCutoff = 2.0;
        constexpr double CutoffPerDegree = 0.05;
        constexpr double RateCutoff = 1.0;
        /** Nearer to straight up or down the direction to the side is noise. */
        constexpr double SteepestYaw = 80.0;
        constexpr double LongFrame = 0.25;

        double WrapDevice(double Degrees) { return std::remainder(Degrees, 360.0); }

        double Share(double Cutoff, double Delta) { return 1.0 / (1.0 + 1.0 / (2.0 * FNpcifyRotationMath::Pi * Cutoff * Delta)); }

        bool IsFinite(const FNpcifyVec3& V) { return std::isfinite(V.X) && std::isfinite(V.Y) && std::isfinite(V.Z); }
    }

    double FNpcifyOneEuroFilter::Filter(double Value, double Seconds)
    {
        if (!bValue)
        {
            bValue = true;
            return Last = Value;
        }
        const double Delta = std::max(Seconds, 1e-3);
        Rate += Share(RateCutoff, Delta) * ((Value - Last) / Delta - Rate);
        Last += Share(SlowestCutoff + CutoffPerDegree * std::fabs(Rate), Delta) * (Value - Last);
        return Last;
    }

    bool FNpcifyDeviceAttitude::Move(const FNpcifyVec3& Velocity, const FNpcifyVec3& Gravity, double Delta, double GravityShare)
    {
        const FNpcifyVec3 WorldUp(0.0, 1.0, 0.0);
        const bool bDown = IsFinite(Gravity) && Gravity.Length() > 0.1;
        const FNpcifyVec3 ScreenUp = bDown ? Gravity.Normalized() * -1.0 : FNpcifyVec3();
        if (!bKnown)
        {
            if (!bDown) return false;
            Turn = FNpcifyRotationMath::FromUnitVectors(ScreenUp, WorldUp);
            bKnown = true;
            return true;
        }
        if (IsFinite(Velocity)) Turn = (Turn * FNpcifyRotationMath::FromVector(Velocity * Delta)).Normalized();
        if (!bDown) return true;
        const FNpcifyVec3 Error = FNpcifyRotationMath::ToVector(FNpcifyRotationMath::FromUnitVectors(Turn.Rotate(ScreenUp), WorldUp));
        Turn = (FNpcifyRotationMath::FromVector(Error * std::min(1.0, GravityShare * Delta)) * Turn).Normalized();
        return true;
    }

    FNpcifyDeviceTurn FNpcifyDeviceAttitude::View() const
    {
        const FNpcifyVec3 Ahead = Turn.Rotate({0.0, 0.0, -1.0});
        return {std::atan2(-Ahead.X, -Ahead.Z) * DegreesOfRadian, std::asin(Clamp(Ahead.Y, -1.0, 1.0)) * DegreesOfRadian};
    }

    void FNpcifyDeviceLook::Move(const FNpcifyVec3& Velocity, const FNpcifyVec3& Gravity, double DeltaSeconds, double GravityShare)
    {
        const double Delta = std::max(Finite(DeltaSeconds, 0.0), 0.0);
        if (Delta > LongFrame) Pause();
        if (!Attitude.Move(Velocity, Gravity, Delta, GravityShare)) return;
        const FNpcifyDeviceTurn View = Attitude.View();
        if (!bView)
        {
            Raw.Yaw = View.Yaw;
            LastYaw = View.Yaw;
        }
        else if (std::fabs(View.Pitch) < SteepestYaw)
        {
            Raw.Yaw += WrapDevice(View.Yaw - LastYaw);
            LastYaw = View.Yaw;
        }
        Raw.Pitch = View.Pitch;
        bView = true;
        if (!bZero)
        {
            Rebase();
            return;
        }
        Smooth = {YawFilter.Filter(Raw.Yaw, Delta), PitchFilter.Filter(Raw.Pitch, Delta)};
    }

    void FNpcifyDeviceLook::Pause()
    {
        Held = Turn();
        Attitude.Reset();
        bView = bZero = false;
    }

    void FNpcifyDeviceLook::Rebase()
    {
        bZero = bView;
        if (!bView) return;
        // The filter can still lag behind a turn: the zero takes the direction itself.
        YawFilter.Reset();
        PitchFilter.Reset();
        Smooth = {YawFilter.Filter(Raw.Yaw, 0.0), PitchFilter.Filter(Raw.Pitch, 0.0)};
        Zero = {Smooth.Yaw - Held.Yaw, Smooth.Pitch - Held.Pitch};
    }

    void FNpcifyDeviceLook::Recenter()
    {
        Held = {};
        Rebase();
    }

    FNpcifyDeviceTurn FNpcifyDeviceLook::Turn() const
    {
        return bZero ? FNpcifyDeviceTurn{WrapDevice(Smooth.Yaw - Zero.Yaw), Smooth.Pitch - Zero.Pitch} : Held;
    }
}
