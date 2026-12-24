#include "Core/NpcifyDirector.h"

#include "NpcifyCameraMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        constexpr double PlayerWalkSpeed = 1.0;
        constexpr double TurnLimit = 140.0;
        constexpr double RiseSpeed = 0.7;
        constexpr double PushReach = 0.25;
        constexpr double PushNearest = 0.6;
        constexpr double BlockedSeconds = 1.5;
        constexpr double PlayerDragDegrees = 90.0;
        /** A smaller turn of the phone is the tremor of the hand. */
        constexpr double DeviceTakes = 2.0;

        double WrapPlayer(double Degrees) { return FNpcifySceneSpace::ShortAngle(Degrees * RadiansOfDegree) / RadiansOfDegree; }
    }

    FNpcifyPlayerEyes::FNpcifyPlayerEyes(std::shared_ptr<const FNpcifyRoomShape> InShape, const FNpcifyPlayerSpot& Spot, const FNpcifyVec3& First, FTarget Target, double Covered)
        : Shape(std::move(InShape)), Eye(Spot.EyePoint()), EyeGoal(Spot.Eye), TurnSpeed(TurnLimit)
    {
        SetCovered(Covered);
        const FNpcifyEyeView To = Look(First);
        Yaw = To.Yaw;
        Pitch = To.Pitch;
        View.Target = std::move(Target);
    }

    void FNpcifyPlayerEyes::SetCovered(double Share) { Bottom = -1.0 + 2.0 * Clamp(Finite(Share, 0.0), 0.0, 0.7); }

    FNpcifyEyeView FNpcifyPlayerEyes::Look(const FNpcifyVec3& At) const
    {
        const FNpcifyVec3 Way = At - Eye;
        const double Length = Way.Length();
        const double Middle = (1.0 + Bottom) / 2.0;
        const double Lower = Middle > 0.0 ? std::atan(Middle * HalfTangent()) / RadiansOfDegree : 0.0;
        return {Eye, std::atan2(-Way.X, -Way.Z) / RadiansOfDegree, std::asin(Clamp(Way.Y / (Length > 0.0 ? Length : 1.0), -1.0, 1.0)) / RadiansOfDegree - Lower};
    }

    bool FNpcifyPlayerEyes::Goal(FNpcifyEyeView& Out) const
    {
        if (!View.Target || View.bHold || bFree) return false;
        Out = Look(View.Target(Eye));
        // Eyes do not look steeply at a near target.
        Out.Pitch = Clamp(Out.Pitch, -35.0, 30.0) - Device.Pitch;
        Out.Yaw = WrapPlayer(Out.Yaw - Device.Yaw);
        return true;
    }

    bool FNpcifyPlayerEyes::IsTurned() const
    {
        FNpcifyEyeView To;
        return !Goal(To) || (std::fabs(WrapPlayer(To.Yaw - Yaw)) < 1.5 && std::fabs(To.Pitch - Pitch) < 1.5);
    }

    bool FNpcifyPlayerEyes::IsSettled() const
    {
        return Path.empty() && std::fabs(Eye.Y - EyeGoal) < 0.01 && PushLeft <= 0.0 && (bFree || IsTurned());
    }

    FNpcifyEyeView FNpcifyPlayerEyes::GetView() const
    {
        return {Eye + Offset, Yaw + Device.Yaw, Clamp(Pitch + Device.Pitch, -FNpcifyRoomEyes::PitchLimit, FNpcifyRoomEyes::PitchLimit)};
    }

    void FNpcifyPlayerEyes::SetDevice(const FNpcifyDeviceTurn& Turn)
    {
        if (!bFree && !View.bHold && View.Target && std::max(std::fabs(WrapPlayer(Turn.Yaw - DeviceAtAim.Yaw)), std::fabs(Turn.Pitch - DeviceAtAim.Pitch)) > DeviceTakes) bFree = true;
        Device = Turn;
        Pitch = Clamp(Pitch + Turn.Pitch, -FNpcifyRoomEyes::PitchLimit, FNpcifyRoomEyes::PitchLimit) - Turn.Pitch;
    }

    void FNpcifyPlayerEyes::AbsorbDevice()
    {
        Yaw = WrapPlayer(Yaw + Device.Yaw);
        Pitch += Device.Pitch;
        DeviceAtAim = {DeviceAtAim.Yaw - Device.Yaw, DeviceAtAim.Pitch - Device.Pitch};
        Device = {};
    }

    void FNpcifyPlayerEyes::Walk(const std::vector<FNpcifyVec3>& Points, double InEye)
    {
        Blocked = 0.0;
        Slide = 0.0;
        Path = Points;
        EyeGoal = InEye;
        Offset = {};
    }

    void FNpcifyPlayerEyes::Aim(FView InView)
    {
        const bool bGentle = bFree;
        View = std::move(InView);
        const FTarget Target = View.Target;
        if (View.bHold && bFree) View.Target = nullptr;
        if (!View.bHold)
        {
            bFree = false;
            DeviceAtAim = Device;
        }
        TurnSpeed = bGentle ? TurnLimit / 2.0 : TurnLimit;
        if (Target && View.TurnSeconds > 0.0)
        {
            const FNpcifyEyeView To = Look(Target(Eye));
            const FNpcifyEyeView Now = GetView();
            const double Angle = std::max(std::fabs(WrapPlayer(To.Yaw - Now.Yaw)), std::fabs(To.Pitch - Now.Pitch));
            TurnSpeed = std::max(std::min(Angle / View.TurnSeconds, TurnLimit), 5.0);
        }
        PushLeft = View.PushSeconds > 0.0 ? PushReach : 0.0;
        if (View.PushSeconds > 0.0) PushSpeed = PushReach / View.PushSeconds;
    }

    bool FNpcifyPlayerEyes::Avoid(const FNpcifyVec3& Next, const FPartner& Partner, double Limit, FNpcifyVec3& Out)
    {
        const FNpcifyVec3 From = Floor();
        const FNpcifyVec3& Her = Partner.Position;
        const double Dx = Next.X - Her.X, Dz = Next.Z - Her.Z;
        const double Apart = std::hypot(Dx, Dz);
        if (Apart >= Partner.Clearance - 1e-9) return false;
        const double Angle = Apart > 1e-6 ? std::atan2(Dx, Dz) : GetView().Yaw * RadiansOfDegree;
        const double Nx = std::sin(Angle), Nz = std::cos(Angle);
        const double X = Her.X + Nx * Partner.Clearance - From.X, Z = Her.Z + Nz * Partner.Clearance - From.Z;
        const double Share = std::min(1.0, Limit / std::max(std::hypot(X, Z), 1e-9));
        Out = {From.X + X * Share, 0.0, From.Z + Z * Share};
        if (IsFree(Out)) return true;
        // At a wall the step goes along it, on the side of the planned walk, and it keeps that side.
        const double Preferred = (Next.X - From.X) * Nz - (Next.Z - From.Z) * Nx < 0.0 ? -1.0 : 1.0;
        for (const double Side : {Slide != 0.0 ? Slide : Preferred, Slide != 0.0 ? Slide : -Preferred})
        {
            Out = {From.X + Nz * Side * Limit, 0.0, From.Z - Nx * Side * Limit};
            if (!IsFree(Out)) continue;
            Slide = Side;
            return true;
        }
        Out = From;
        return true;
    }

    void FNpcifyPlayerEyes::Step(double Delta, const FPartner& Partner)
    {
        const FNpcifyVec3 From = Floor();
        const double Limit = PlayerWalkSpeed * Delta;
        // Both arrive at the same time when the player has the shorter way.
        double Rest = Partner.SecondsLeft > 0.0 ? std::min(Limit, FNpcifySceneSpace::WalkLength(From, Path) * Delta / (Partner.SecondsLeft + Delta)) : Limit;
        FNpcifyVec3 Next = From;
        size_t Reached = 0;
        for (const FNpcifyVec3& To : Path)
        {
            const double Dx = To.X - Next.X, Dz = To.Z - Next.Z;
            const double Length = std::hypot(Dx, Dz);
            if (Length > Rest)
            {
                Next = {Next.X + Dx * Rest / Length, 0.0, Next.Z + Dz * Rest / Length};
                break;
            }
            Next = To;
            ++Reached;
            Rest -= Length;
        }
        FNpcifyVec3 Other;
        if (!Avoid(Next, Partner, Limit, Other))
        {
            Path.erase(Path.begin(), Path.begin() + static_cast<std::ptrdiff_t>(Reached));
            Blocked = 0.0;
            Slide = 0.0;
        }
        else
        {
            Next = Other;
            if (!Path.empty() && Partner.SecondsLeft == 0.0 && (Blocked += Delta) > BlockedSeconds)
            {
                Path.clear();
                Blocked = 0.0;
            }
        }
        Eye.X = Next.X;
        Eye.Z = Next.Z;
    }

    void FNpcifyPlayerEyes::Push(double Delta, const FPartner& Partner)
    {
        const double Length = std::min(PushLeft, PushSpeed * Delta);
        if (!View.Target)
        {
            PushLeft = 0.0;
            return;
        }
        const FNpcifyVec3 To = View.Target(Eye);
        const double Far = std::hypot(To.X - Eye.X, To.Z - Eye.Z);
        if (Far - Length < PushNearest)
        {
            PushLeft = 0.0;
            return;
        }
        const FNpcifyVec3 Next(Eye.X + (To.X - Eye.X) / Far * Length, 0.0, Eye.Z + (To.Z - Eye.Z) / Far * Length);
        if (FNpcifySceneSpace::Flat(Next, Partner.Position) < Partner.Clearance || !IsFree(Next))
        {
            PushLeft = 0.0;
            return;
        }
        Eye.X = Next.X;
        Eye.Z = Next.Z;
        PushLeft -= Length;
    }

    void FNpcifyPlayerEyes::Update(double Delta, const FPartner& Partner)
    {
        const bool bWalking = !Path.empty() || Partner.SecondsLeft > 0.0;
        Step(Delta, Partner);
        // The eyes go down to a seat or up from it at the end of the walk.
        if (Path.empty() && std::fabs(Eye.Y - EyeGoal) > 1e-3) Eye.Y += Clamp(EyeGoal - Eye.Y, -RiseSpeed * Delta, RiseSpeed * Delta);
        FNpcifyEyeView To;
        const bool bGoal = Goal(To);
        if (Back >= 0.0)
        {
            Back += Delta;
            const double Share = std::min(1.0, Back / ReturnSeconds);
            const double T = Share < 0.5 ? 2.0 * Share * Share : 1.0 - std::pow(2.0 - 2.0 * Share, 2.0) / 2.0;
            if (bGoal)
            {
                Yaw = WrapPlayer(BackYaw + WrapPlayer(To.Yaw - BackYaw) * T);
                Pitch = BackPitch + (To.Pitch - BackPitch) * T;
            }
            Offset = BackOffset * (1.0 - T);
            if (Share >= 1.0) Back = -1.0;
        }
        else if (bGoal)
        {
            const double Ease = 1.0 - std::exp(-8.0 * Delta);
            const auto Turn = [&](double Angle) {
                const double Size = std::min(TurnSpeed * Delta, std::fabs(Angle) * (std::fabs(Angle) < 0.001 ? 1.0 : Ease));
                return Angle < 0.0 ? -Size : Size;
            };
            Yaw += Turn(WrapPlayer(To.Yaw - Yaw));
            Pitch += Turn(To.Pitch - Pitch);
        }
        if (PushLeft > 0.0 && !bWalking && IsTurned()) Push(Delta, Partner);
    }

    void FNpcifyPlayerEyes::Drag(double DX, double DY, double ViewHeight)
    {
        const double PerPixel = ViewHeight > 0.0 && std::isfinite(ViewHeight) ? PlayerDragDegrees / ViewHeight : 0.15;
        const double Side = Finite(DX, 0.0), High = Finite(DY, 0.0);
        if (Side == 0.0 && High == 0.0) return;
        Back = -1.0;
        bFree = true;
        Yaw = WrapPlayer(Yaw + Side * PerPixel);
        Pitch = Clamp(Pitch + Device.Pitch + High * PerPixel, -FNpcifyRoomEyes::PitchLimit, FNpcifyRoomEyes::PitchLimit) - Device.Pitch;
    }

    void FNpcifyPlayerEyes::Lean(double Forward, const std::array<FNpcifyVec3, 7>& Body)
    {
        if (!std::isfinite(Forward) || Forward == 0.0 || !Path.empty()) return;
        Back = -1.0;
        const double Reach = FNpcifyRoomEyes::LeanReach;
        const auto Inside = [Reach](const FNpcifyVec3& V) { return V.Length() > Reach ? V * (Reach / V.Length()) : V; };
        const double Way = GetView().Yaw * RadiansOfDegree;
        const FNpcifyVec3 Wanted = Inside(Offset + FNpcifyVec3(-std::sin(Way), 0.0, -std::cos(Way)) * Forward);
        Offset = Inside(FNpcifyRoomEyes::SlideLean(*Shape, Eye, Body, Eye + Offset, Eye + Wanted) - Eye);
    }

    void FNpcifyPlayerEyes::Recenter(bool bAnimate)
    {
        bFree = false;
        // The turn of the phone before the reset is not a new turn of the player.
        DeviceAtAim = Device;
        FNpcifyEyeView To;
        if (bAnimate)
        {
            Back = 0.0;
            BackOffset = Offset;
            BackYaw = Yaw;
            BackPitch = Pitch;
            return;
        }
        Back = -1.0;
        Offset = {};
        if (!Goal(To)) return;
        Yaw = To.Yaw;
        Pitch = To.Pitch;
    }

    void FNpcifyPlayerEyes::Restore(double InYaw, double InPitch)
    {
        Back = -1.0;
        Yaw = WrapPlayer(Finite(InYaw, 0.0) - Device.Yaw);
        Pitch = Clamp(Finite(InPitch, 0.0), -FNpcifyRoomEyes::PitchLimit, FNpcifyRoomEyes::PitchLimit) - Device.Pitch;
        bFree = true;
    }
}
