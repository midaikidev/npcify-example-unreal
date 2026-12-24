#include "Core/NpcifyRoom.h"

#include "NpcifyCameraMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        /** Degrees of a look drag over one height of the view. */
        constexpr double DragDegrees = 90.0;
        constexpr double TurnSpeed = 140.0;
        constexpr double SharpDegrees = 0.001;
        constexpr double SameEyeSquared = 1e-12;

        double Wrap(double Degrees)
        {
            double Out = std::fmod(Finite(Degrees, 0.0), 360.0);
            if (Out > 180.0) Out -= 360.0;
            if (Out < -180.0) Out += 360.0;
            return Out;
        }

        /** The camera box and the shapes of the room, and a sphere round each point of the body. */
        struct FLeanField
        {
            const FNpcifyRoomShape& Shape;
            FNpcifyCameraBody Body;

            double FreeDistance(const FNpcifyVec3& P, FNpcifyVec3& Normal) const
            {
                FNpcifyVec3 Other;
                const double Room = Shape.FreeDistance(P, Normal);
                const double Person = Body.FreeDistance(P, Other);
                if (Person < Room) Normal = Other;
                return std::min(Room, Person);
            }
        };
    }

    void FNpcifyEyeView::Axes(FNpcifyVec3& Right, FNpcifyVec3& Up, FNpcifyVec3& Back) const
    {
        const double Sy = std::sin(Yaw * RadiansOfDegree), Cy = std::cos(Yaw * RadiansOfDegree);
        const double Sp = std::sin(Pitch * RadiansOfDegree), Cp = std::cos(Pitch * RadiansOfDegree);
        Right = {Cy, 0.0, -Sy};
        Up = {Sy * Sp, Cp, Cy * Sp};
        Back = {Sy * Cp, -Sp, Cy * Cp};
    }

    FNpcifyRoomEyes::FNpcifyRoomEyes(std::shared_ptr<const FNpcifyRoomShape> InShape, const FNpcifyRoomPlaces& InPlaces)
        : Shape(std::move(InShape)), Places(InPlaces)
    {
        const FNpcifyEyeView View = Goal();
        Yaw = View.Yaw;
        Pitch = View.Pitch;
    }

    FNpcifyEyeView FNpcifyRoomEyes::Goal() const
    {
        const FNpcifyVec3 Way = (Places.LookPoint(Places.Eyes) - Places.Eyes).Normalized();
        const double Middle = (1.0 + Bottom) / 2.0;
        const double Lower = Middle > 0.0 ? std::atan(Middle * HalfTangent()) / RadiansOfDegree : 0.0;
        // Eyes do not look steeply at a near target.
        return {Places.Eyes, std::atan2(-Way.X, -Way.Z) / RadiansOfDegree, Clamp(std::asin(Clamp(Way.Y, -1.0, 1.0)) / RadiansOfDegree - Lower, -35.0, 30.0)};
    }

    void FNpcifyRoomEyes::SetCovered(double Share) { Bottom = -1.0 + 2.0 * Clamp(Finite(Share, 0.0), 0.0, 0.7); }

    void FNpcifyRoomEyes::Drag(double DX, double DY, double ViewHeight)
    {
        const double PerPixel = ViewHeight > 0.0 && std::isfinite(ViewHeight) ? DragDegrees / ViewHeight : 0.15;
        const double Side = Finite(DX, 0.0);
        const double High = Finite(DY, 0.0);
        if (Side == 0.0 && High == 0.0) return;
        Back = -1.0;
        bFree = true;
        Yaw = Wrap(Yaw + Side * PerPixel);
        Pitch = Clamp(Pitch + Device.Pitch + High * PerPixel, -PitchLimit, PitchLimit) - Device.Pitch;
    }

    FNpcifyVec3 FNpcifyRoomEyes::SlideLean(const FNpcifyRoomShape& Shape, const FNpcifyVec3& Eyes, const std::array<FNpcifyVec3, 7>& Body, const FNpcifyVec3& From, const FNpcifyVec3& To)
    {
        double Nearest = NearestToBody;
        std::vector<FNpcifyCameraCapsule> Points;
        for (const FNpcifyVec3& P : Body)
        {
            Nearest = std::min(Nearest, Distance(Eyes, P));
            Points.push_back({P, P, 0.0});
        }
        return SlideIn(FLeanField{Shape, FNpcifyCameraBody(std::move(Points), Nearest - 1e-6)}, From, To);
    }

    void FNpcifyRoomEyes::Lean(double Forward)
    {
        if (!std::isfinite(Forward) || Forward == 0.0) return;
        Back = -1.0;
        const auto Inside = [](const FNpcifyVec3& V) { return V.Length() > LeanReach ? V * (LeanReach / V.Length()) : V; };
        const double Way = GetView().Yaw * RadiansOfDegree;
        const FNpcifyVec3 Wanted = Inside(Offset + FNpcifyVec3(-std::sin(Way), 0.0, -std::cos(Way)) * Forward);
        Offset = Inside(SlideLean(*Shape, Places.Eyes, Places.BodyPoints(), Places.Eyes + Offset, Places.Eyes + Wanted) - Places.Eyes);
    }

    void FNpcifyRoomEyes::Recenter(bool bAnimate)
    {
        bFree = false;
        Back = bAnimate ? 0.0 : ReturnSeconds;
        BackOffset = Offset;
        BackYaw = Yaw;
        BackPitch = Pitch;
        Update(0.0);
    }

    void FNpcifyRoomEyes::Update(double DeltaSeconds)
    {
        const double Delta = std::max(Finite(DeltaSeconds, 0.0), 0.0);
        const FNpcifyEyeView To = Goal();
        if (Back >= 0.0)
        {
            Back += Delta;
            const double Share = std::min(1.0, Back / ReturnSeconds);
            const double T = Share < 0.5 ? 2.0 * Share * Share : 1.0 - std::pow(2.0 - 2.0 * Share, 2.0) / 2.0;
            Yaw = Wrap(BackYaw + Wrap(To.Yaw - BackYaw) * T);
            Pitch = BackPitch + (To.Pitch - BackPitch) * T;
            Offset = BackOffset * (1.0 - T);
            if (Share >= 1.0) Back = -1.0;
        }
        else if (!bFree)
        {
            // The app covers more or less of the picture: the view follows.
            const double Ease = 1.0 - std::exp(-8.0 * Delta);
            const auto Turn = [&](double Angle) {
                const double Size = std::min(TurnSpeed * Delta, std::fabs(Angle) * (std::fabs(Angle) < SharpDegrees ? 1.0 : Ease));
                return Angle < 0.0 ? -Size : Size;
            };
            Yaw += Turn(Wrap(To.Yaw - Yaw));
            Pitch += Turn(To.Pitch - Pitch);
        }
    }

    FNpcifyEyeView FNpcifyRoomEyes::GetView() const { return {Places.Eyes + Offset, Yaw + Device.Yaw, Clamp(Pitch + Device.Pitch, -PitchLimit, PitchLimit)}; }

    void FNpcifyRoomEyes::SetDevice(const FNpcifyDeviceTurn& Turn)
    {
        Device = Turn;
        Pitch = Clamp(Pitch + Turn.Pitch, -PitchLimit, PitchLimit) - Turn.Pitch;
    }

    void FNpcifyRoomEyes::AbsorbDevice()
    {
        // The view stays: nothing leads it back until the reset.
        bFree = bFree || std::max(std::fabs(Device.Yaw), std::fabs(Device.Pitch)) > 1e-6;
        Yaw = Wrap(Yaw + Device.Yaw);
        Pitch += Device.Pitch;
        Device = {};
    }

    // --- Wide picture ---

    FNpcifyWideView FNpcifyWideView::For(const FNpcifyEyeView& View, double FovDegrees, double Aspect, double ScreenHeight)
    {
        FNpcifyWideView Out;
        Out.View = View;
        const double Top = std::tan(Clamp(Finite(FovDegrees, 45.0), 1.0, 120.0) * RadiansOfDegree / 2.0);
        Out.HalfHeight = std::max(0.88, Top * 1.3);
        Out.HalfWidth = std::max(0.94, Top * Clamp(Finite(Aspect, 1.0), 0.1, 10.0) * 1.3);
        const double Scale = std::min(std::max(Finite(ScreenHeight, 1.0), 1.0) / Top, MaxSide / std::max(Out.HalfWidth, Out.HalfHeight));
        // The size is a whole number: a rounding error must not add one pixel to the longest side.
        Out.PixelsWide = std::max(1, static_cast<int>(std::ceil(Out.HalfWidth * Scale - 1e-6)));
        Out.PixelsHigh = std::max(1, static_cast<int>(std::ceil(Out.HalfHeight * Scale - 1e-6)));
        return Out;
    }

    double FNpcifyWideView::Reach(const FNpcifyEyeView& Other, double FovDegrees, double Aspect) const
    {
        const FNpcifyVec3 Moved = Other.Position - View.Position;
        if (FNpcifyVec3::Dot(Moved, Moved) > SameEyeSquared) return Infinity;
        FNpcifyVec3 Right, Up, Back, OtherRight, OtherUp, OtherBack;
        View.Axes(Right, Up, Back);
        Other.Axes(OtherRight, OtherUp, OtherBack);
        const double Top = std::tan(FovDegrees * RadiansOfDegree / 2.0);
        double Out = 0.0;
        for (const double X : {-1.0, 1.0})
        {
            for (const double Y : {-1.0, 1.0})
            {
                const FNpcifyVec3 Way = OtherRight * (X * Top * Aspect) + OtherUp * (Y * Top) - OtherBack;
                const double Ahead = -FNpcifyVec3::Dot(Way, Back);
                if (Ahead <= 1e-6) return Infinity;
                Out = std::max({Out, std::fabs(FNpcifyVec3::Dot(Way, Right)) / (Ahead * HalfWidth), std::fabs(FNpcifyVec3::Dot(Way, Up)) / (Ahead * HalfHeight)});
            }
        }
        return Out;
    }

    FNpcifyWideView FNpcifyWideView::Around(const FNpcifyVec3& Eye, int Face, int Side)
    {
        FNpcifyWideView Out;
        Out.View = {Eye, Face < 4 ? Face * 90.0 : 0.0, Face == 4 ? 90.0 : Face == 5 ? -90.0 : 0.0};
        Out.PixelsWide = Out.PixelsHigh = Side;
        return Out;
    }

    double FNpcifyWideView::ConeCosine(double Margin) const
    {
        return std::cos(std::min(std::atan(std::hypot(HalfWidth, HalfHeight)) + Margin, FNpcifyRotationMath::Pi));
    }
}
