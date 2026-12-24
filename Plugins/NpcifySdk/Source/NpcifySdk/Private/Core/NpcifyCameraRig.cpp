#include "Core/NpcifyCamera.h"

#include "NpcifyCameraMath.h"

namespace Npcify
{
    using namespace CameraNumbers;

    // --- Rig ---

    void FNpcifyCameraRig::SetHome(const FNpcifyCameraView& View)
    {
        Home = View;
        ReturnHome(false);
    }

    void FNpcifyCameraRig::SetLimits(double InMinDistance, double InMaxDistance)
    {
        MinDistance = std::max(0.0, InMinDistance);
        MaxDistance = std::max(MinDistance, InMaxDistance);
    }

    void FNpcifyCameraRig::SetFree(bool bInFree)
    {
        bFree = bInFree;
        if (!bFree)
        {
            Held = {};
            Velocity = {};
            PanLeft = {};
        }
    }

    double FNpcifyCameraRig::MinLimit() const
    {
        return bFree ? FreeMinDistance : MinDistance;
    }

    double FNpcifyCameraRig::MaxLimit() const
    {
        return bFree
            ? std::max(FNpcifyCameraViews::MaxDistance(ENpcifyCameraMode::Galgame), Distance(Home.Position, Home.Target))
            : MaxDistance;
    }

    void FNpcifyCameraRig::Drag(double DX, double DY, double ViewHeight)
    {
        if (!std::isfinite(DX) || !std::isfinite(DY))
        {
            return;
        }
        const double PerPixel = ViewHeight > 0.0 ? 2.0 * FNpcifyRotationMath::Pi / ViewHeight : 0.005;
        TurnLeft += DX * PerPixel;
        TurnUp += DY * PerPixel;
        bInput = true;
        Flight.reset();
    }

    void FNpcifyCameraRig::Pan(double DX, double DY, double ViewHeight)
    {
        if (!bFree || !(ViewHeight > 0.0) || !std::isfinite(DX) || !std::isfinite(DY))
        {
            return;
        }
        FNpcifyCameraFrame Frame;
        Axes((Intent - Target).Normalized(), {1.0, 0.0, 0.0}, Frame);
        const double PerPixel = 2.0 * Distance(Intent, Target) * HalfTangent() / ViewHeight;
        PanLeft = PanLeft + Frame.Right * (-DX * PerPixel) + Frame.Up * (DY * PerPixel);
        bInput = true;
        Flight.reset();
    }

    double FNpcifyCameraRig::WheelFactor(double Stretch)
    {
        return std::pow(0.95, -Finite(Stretch, 0.0) * 0.01);
    }

    void FNpcifyCameraRig::Zoom(double Factor, double X, double Y)
    {
        if (!std::isfinite(Factor) || Factor <= 0.0)
        {
            return;
        }
        Scale *= Factor;
        ZoomX = Clamp(Finite(X, 0.5), 0.0, 1.0);
        ZoomY = Clamp(Finite(Y, 0.5), 0.0, 1.0);
        bInput = true;
        Flight.reset();
    }

    void FNpcifyCameraRig::Move(double Forward, double Right, double Up)
    {
        Held = bFree
            ? FNpcifyVec3(
                  Clamp(Finite(Forward, 0.0), -1.0, 1.0),
                  Clamp(Finite(Right, 0.0), -1.0, 1.0),
                  Clamp(Finite(Up, 0.0), -1.0, 1.0))
            : FNpcifyVec3();
    }

    void FNpcifyCameraRig::Stop()
    {
        TurnLeft = 0.0;
        TurnUp = 0.0;
        PanLeft = {};
        Scale = 1.0;
        Held = {};
        Velocity = {};
        bInput = false;
        Flight.reset();
    }

    void FNpcifyCameraRig::ReturnHome(bool bAnimate)
    {
        Stop();
        if (!bAnimate)
        {
            Intent = Home.Position;
            Target = Home.Target;
            Last.reset();
            Solver.Reset();
            return;
        }
        if (!IsAway())
        {
            return;
        }
        FFlight New;
        New.FromTarget = Target;
        const FNpcifyVec3 Offset = Intent - Target;
        New.FromDistance = std::max(Offset.Length(), 0.001);
        New.FromDirection = Offset * (1.0 / New.FromDistance);
        New.Turn = FNpcifyRotationMath::Between(New.FromDirection, Home.Position - Home.Target);
        Flight = New;
    }

    bool FNpcifyCameraRig::IsAway() const
    {
        return Distance(Intent, Home.Position) > AwayMetres || Distance(Target, Home.Target) > AwayMetres;
    }

    bool FNpcifyCameraRig::IsMoving() const
    {
        return Flight || bInput || Held.Length() > 0.0 || Velocity.Length() > 0.0 ||
            std::fabs(TurnLeft) + std::fabs(TurnUp) > 1e-4 || PanLeft.Length() > 1e-4;
    }

    void FNpcifyCameraRig::Fly(double DeltaSeconds)
    {
        Flight->Elapsed += DeltaSeconds;
        const double Part = Clamp(Flight->Elapsed / ReturnSeconds, 0.0, 1.0);
        if (Part >= 1.0)
        {
            Intent = Home.Position;
            Target = Home.Target;
            Flight.reset();
            return;
        }
        const double T = Part < 0.5 ? 2.0 * Part * Part : 1.0 - std::pow(-2.0 * Part + 2.0, 2.0) / 2.0;
        Target = Lerp(Flight->FromTarget, Home.Target, T);
        const double Away =
            Flight->FromDistance + (Distance(Home.Position, Home.Target) - Flight->FromDistance) * T;
        Intent = Target + FNpcifyQuat::Slerp(FNpcifyQuat(), Flight->Turn, T).Rotate(Flight->FromDirection) * Away;
    }

    void FNpcifyCameraRig::Navigate(double DeltaSeconds)
    {
        const double Dt = std::min(DeltaSeconds, MaxStepSeconds);
        const bool bHeld = Held.Length() > 0.0;
        if (Dt <= 0.0 || (!bHeld && Velocity.Length() == 0.0))
        {
            return;
        }
        FNpcifyCameraFrame Frame;
        Axes((Intent - Target).Normalized(), {1.0, 0.0, 0.0}, Frame);
        FNpcifyVec3 Wish = Frame.Back * -Held.X + Frame.Right * Held.Y + FNpcifyVec3(0.0, Held.Z, 0.0);
        if (Wish.Length() > 1.0)
        {
            Wish = Wish.Normalized();
        }
        Velocity = Lerp(Velocity, Wish * MoveSpeed, 1.0 - std::exp(-Dt / AccelerationSeconds));
        if (!bHeld && Velocity.Length() < StopSpeed)
        {
            Velocity = {};
            return;
        }
        FNpcifyVec3 Step = Velocity * Dt;
        // The camera stays in a sphere round the character (or where it already is).
        const FNpcifyVec3 Center(0.0, FNpcifyCameraViews::CharacterHeight / 2.0, 0.0);
        const double Radius = std::max(
            std::max(FNpcifyCameraViews::MaxDistance(ENpcifyCameraMode::Galgame), Distance(Home.Position, Center)),
            Distance(Intent, Center));
        const FNpcifyVec3 Next = Intent + Step - Center;
        if (Next.Length() > Radius)
        {
            Step = Center + Next.Normalized() * Radius - Intent;
        }
        Intent = Intent + Step;
        Target = Target + Step;
    }

    void FNpcifyCameraRig::ReleaseWindUp()
    {
        // A drag that a limit stopped is dropped, so that a drag back turns the camera at once.
        const FNpcifyVec3 Way = (Intent - Target).Normalized();
        const double Polar = std::acos(Clamp(Way.Y, -1.0, 1.0));
        if ((Polar <= PoleMargin + 1e-4 && TurnUp > 0.0) ||
            (Polar >= FNpcifyRotationMath::Pi - PoleMargin - 1e-4 && TurnUp < 0.0))
        {
            TurnUp = 0.0;
        }
        const FNpcifyVec3 Out = Target - FNpcifyVec3(0.0, FNpcifyCameraViews::CharacterHeight / 2.0, 0.0);
        if (bFree && Out.Length() >= FreeTargetRadius - 1e-4)
        {
            const FNpcifyVec3 Unit = Out.Normalized();
            const double Outward = FNpcifyVec3::Dot(PanLeft, Unit);
            if (Outward > 0.0)
            {
                PanLeft = PanLeft - Unit * Outward;
            }
        }
    }

    void FNpcifyCameraRig::Orbit(double Share, double Aspect)
    {
        const FNpcifyVec3 Offset = Intent - Target;
        double Radius = Offset.Length();
        if (Radius < 1e-9)
        {
            return;
        }
        double Yaw = std::atan2(Offset.X, Offset.Z);
        double Polar = std::acos(Clamp(Offset.Y / Radius, -1.0, 1.0));
        Yaw -= TurnLeft * Share;
        Polar = Clamp(Polar - TurnUp * Share, PoleMargin, FNpcifyRotationMath::Pi - PoleMargin);
        Target = Target + PanLeft * Share;
        if (bFree)
        {
            const FNpcifyVec3 Center(0.0, FNpcifyCameraViews::CharacterHeight / 2.0, 0.0);
            const FNpcifyVec3 Out = Target - Center;
            if (Out.Length() > FreeTargetRadius)
            {
                Target = Center + Out.Normalized() * FreeTargetRadius;
            }
        }
        const double Low = MinLimit();
        const double High = std::max(Low, MaxLimit());
        const FNpcifyVec3 Way(std::sin(Polar) * std::sin(Yaw), std::cos(Polar), std::sin(Polar) * std::cos(Yaw));
        const bool bToPoint = bFree && Scale != 1.0;
        Radius = Clamp(bToPoint ? Radius : Radius * Scale, Low, High);
        Intent = Target + Way * Radius;
        if (bToPoint)
        {
            // Down the ray of the pointer; the target stays in front of the camera.
            FNpcifyCameraFrame Frame;
            Axes(Way, {std::cos(Yaw), 0.0, -std::sin(Yaw)}, Frame);
            const double Next = Clamp(Radius * Scale, Low, High);
            const FNpcifyVec3 Ray =
                (Frame.Right * ((ZoomX * 2.0 - 1.0) * HalfTangent() * Aspect) +
                 Frame.Up * ((1.0 - ZoomY * 2.0) * HalfTangent()) - Frame.Back)
                    .Normalized();
            Intent = Intent + Ray * (Radius - Next);
            Target = Intent - Frame.Back * Next;
        }
        Scale = 1.0;
        TurnLeft *= 1.0 - Share;
        TurnUp *= 1.0 - Share;
        PanLeft = PanLeft * (1.0 - Share);
    }

    FNpcifyCameraFrame FNpcifyCameraRig::Update(
        double DeltaSeconds,
        double Aspect,
        const std::vector<FNpcifyCameraCapsule>* Body)
    {
        const double Dt = std::max(0.0, Finite(DeltaSeconds, 0.0));
        const double Shape = Aspect > 0.0 && std::isfinite(Aspect) ? Aspect : 1.0;
        if (Held.Length() > 0.0)
        {
            Flight.reset();
        }
        if (Flight)
        {
            Fly(Dt);
        }
        else
        {
            Navigate(Dt);
        }
        // OrbitControls takes one step at an input event and one at each frame.
        const double Steps = Dt * DampingRate * (bInput ? 2.0 : 1.0);
        Orbit(1.0 - std::pow(1.0 - DampingShare, Steps), Shape);
        bInput = false;
        return Resolve(Dt, Shape, Body);
    }

    FNpcifyCameraFrame FNpcifyCameraRig::Resolve(
        double DeltaSeconds,
        double Aspect,
        const std::vector<FNpcifyCameraCapsule>* Capsules)
    {
        ReleaseWindUp();
        const FNpcifyVec3 Way = (Intent - Target).Normalized();
        const double Wanted = Distance(Intent, Target);
        // A zoom while the body holds the camera starts from the distance that the picture shows.
        if (Last && DeltaSeconds > 0.0 && std::fabs(Last->Shown - Last->Wanted) > 1e-3 &&
            std::fabs(Wanted - Last->Wanted) > 1e-6 && Wanted > 1e-6 &&
            FNpcifyVec3::Dot(Way, Last->Direction) > 0.99995)
        {
            const double Rebased = std::min(std::max(Last->Shown * (Wanted / Last->Wanted), MinLimit()), MaxLimit());
            Intent = Target + Way * Rebased;
        }
        std::optional<FNpcifyCameraBody> Body;
        if (Capsules)
        {
            Body.emplace(*Capsules, FNpcifyCameraViews::CollisionRadius(NearPlane, Aspect));
        }
        if (Last && Body && DeltaSeconds > 0.0)
        {
            const FNpcifyVec3 Moved = Target - Last->Target;
            if (Moved.Length() > 1e-6 && Distance(Intent - Last->Intent, Moved) < 1e-6)
            {
                // A move of the whole camera goes along the body.
                const FNpcifyVec3 Correction = Body->Slide(Last->Intent, Intent) - Intent;
                Intent = Intent + Correction;
                Target = Target + Correction;
            }
        }
        FNpcifyOrbitInput Input;
        Input.Target = Target;
        Input.Wanted = Intent;
        Input.DeltaSeconds = DeltaSeconds;
        Input.Body = Body ? &*Body : nullptr;
        const FNpcifyOrbitResult Result = Solver.Solve(Input);
        if (Distance(Result.Wanted, Intent) > 1e-6)
        {
            Intent = Result.Wanted;
            TurnLeft = 0.0;
            TurnUp = 0.0;
        }
        const double Shown = Distance(Result.Position, Target);
        Last = FLast{Distance(Intent, Target), Shown, (Intent - Target).Normalized(), Intent, Target};

        FNpcifyCameraFrame Frame;
        const double Yaw = std::atan2(Way.X, Way.Z);
        Axes(
            Shown > 1e-9 ? (Result.Position - Target) * (1.0 / Shown) : Way,
            {std::cos(Yaw), 0.0, -std::sin(Yaw)},
            Frame);
        Frame.Position = Result.Position;
        Frame.Near = std::min(NearPlane, std::max(0.005, Shown / 20.0));
        return Frame;
    }
}
