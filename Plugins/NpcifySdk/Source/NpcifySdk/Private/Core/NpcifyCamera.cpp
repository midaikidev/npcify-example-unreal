#include "Core/NpcifyCamera.h"

#include "NpcifyCameraMath.h"

namespace Npcify
{
    using namespace CameraNumbers;

    // --- Views ---

    FNpcifyCameraView FNpcifyCameraViews::Preset(ENpcifyCameraMode Mode, const FNpcifyCameraTransform& T)
    {
        const FNpcifyCameraView Numbers = PresetNumbers(Mode);
        const FNpcifyVec3 Offset = Numbers.Position - Numbers.Target;
        const FNpcifyVec3 Scaled(Offset.X * T.Scale.X, Offset.Y * T.Scale.Y, Offset.Z * T.Scale.Z);
        return {Numbers.Target + T.Quaternion.Rotate(Scaled) + T.Translation, Numbers.Target};
    }

    FNpcifyCameraTransform FNpcifyCameraViews::TransformFromPosition(ENpcifyCameraMode Mode, const FNpcifyVec3& Position)
    {
        const FNpcifyCameraView Numbers = PresetNumbers(Mode);
        const FNpcifyVec3 Base = Numbers.Position - Numbers.Target;
        const FNpcifyVec3 Offset = Position - Numbers.Target;
        const double Length = Offset.Length();
        if (!std::isfinite(Length) || Length == 0.0)
        {
            return {};
        }
        const double Scale = Length / Base.Length();
        FNpcifyCameraTransform Out;
        Out.Scale = {Scale, Scale, Scale};
        Out.Quaternion = FNpcifyRotationMath::Between(Base, Offset);
        Out.Translation = Offset - Out.Quaternion.Rotate(Base * Scale);
        return Out;
    }

    double FNpcifyCameraViews::MaxDistance(ENpcifyCameraMode Mode)
    {
        const FNpcifyCameraView Numbers = PresetNumbers(Mode);
        const double Reach = std::max(std::fabs(Numbers.Target.Y), std::fabs(CharacterHeight - Numbers.Target.Y));
        return std::max(Distance(Numbers.Position, Numbers.Target), Reach / HalfTangent() + FootDepth);
    }

    FNpcifyModelPlace FNpcifyCameraViews::PlaceOf(const FNpcifyBounds& Bounds)
    {
        const FNpcifyVec3 Center = (Bounds.Min + Bounds.Max) * 0.5;
        return {{Center.X, Bounds.Min.Y, Center.Z}, std::max(Bounds.Max.Y - Bounds.Min.Y, 0.1) / CharacterHeight};
    }

    FNpcifyCameraView FNpcifyCameraViews::FullBody(const FNpcifyBounds& Bounds, double Aspect)
    {
        const double Width = Bounds.Max.X - Bounds.Min.X + 2.0 * SwingRoom;
        const double Height = std::max(Bounds.Max.Y - Bounds.Min.Y, 0.1);
        const double Depth = Bounds.Max.Z - Bounds.Min.Z;
        const double Shape = std::max(Finite(Aspect, 1.0) > 0.0 ? Finite(Aspect, 1.0) : 1.0, 0.2);
        const double Share = (1.0 - 2.0 * FrameMargin) * 2.0 * HalfTangent();
        const double Away = std::max(Height / Share, Width / (Share * Shape)) + Depth / 2.0;
        const FNpcifyVec3 Center = (Bounds.Min + Bounds.Max) * 0.5;
        return {{Center.X, Center.Y, Center.Z + Away}, Center};
    }

    FNpcifyBounds FNpcifyCameraViews::WithTravel(const FNpcifyBounds& Bounds, const FNpcifyBounds& Travel)
    {
        return {Bounds.Min + Travel.Min, Bounds.Max + Travel.Max};
    }

    double FNpcifyCameraViews::CollisionRadius(double Near, double Aspect)
    {
        const double Vertical = std::max(Near, 0.001) * HalfTangent();
        return std::max(0.06, std::hypot(Vertical * std::max(Aspect, 0.001), Vertical));
    }

    // --- Body ---

    FNpcifyCameraBody::FNpcifyCameraBody(std::vector<FNpcifyCameraCapsule> InCapsules, double Padding)
        : Capsules(std::move(InCapsules))
    {
        for (FNpcifyCameraCapsule& Capsule : Capsules)
        {
            Capsule.Radius += Padding;
        }
    }

    std::vector<FNpcifyCameraCapsule> FNpcifyCameraBody::FromJoints(const FNpcifyCameraJoints& J)
    {
        std::vector<FNpcifyCameraCapsule> Out;
        const auto Add = [&Out](
            const std::optional<FNpcifyVec3>& Start,
            const std::optional<FNpcifyVec3>& End,
            double Share,
            double Smallest)
        {
            if (Start && End)
            {
                Out.push_back({*Start, *End, std::max(Smallest, CameraNumbers::Distance(*Start, *End) * Share)});
            }
        };
        Add(J.Hips, J.Chest, 0.28, 0.16);
        Add(J.Chest, J.Neck, 0.26, 0.14);
        Add(J.LeftUpperArm, J.LeftLowerArm, 0.18, 0.06);
        Add(J.RightUpperArm, J.RightLowerArm, 0.18, 0.06);
        Add(J.LeftUpperLeg, J.LeftLowerLeg, 0.2, 0.08);
        Add(J.RightUpperLeg, J.RightLowerLeg, 0.2, 0.08);
        if (J.Head)
        {
            const double Radius = J.Neck ? Clamp(Distance(*J.Head, *J.Neck) * 1.15, 0.12, 0.24) : 0.16;
            Out.push_back({*J.Head, *J.Head, Radius});
        }
        if (Out.empty())
        {
            Out.push_back({{0.0, 0.25, 0.0}, {0.0, 1.45, 0.0}, 0.28});
            Out.push_back({{0.0, 1.62, 0.0}, {0.0, 1.62, 0.0}, 0.2});
        }
        return Out;
    }

    double FNpcifyCameraBody::FreeDistance(const FNpcifyVec3& P, FNpcifyVec3& Normal) const
    {
        double Best = Infinity;
        for (const FNpcifyCameraCapsule& Capsule : Capsules)
        {
            const FNpcifyVec3 S = Capsule.End - Capsule.Start;
            const double LengthSquared = FNpcifyVec3::Dot(S, S);
            const double K = LengthSquared > 1e-12
                ? Clamp(FNpcifyVec3::Dot(P - Capsule.Start, S) / LengthSquared, 0.0, 1.0)
                : 0.0;
            const FNpcifyVec3 D = P - (Capsule.Start + S * K);
            const double Length = D.Length();
            if (Length - Capsule.Radius >= Best)
            {
                continue;
            }
            Best = Length - Capsule.Radius;
            if (Length > 1e-9)
            {
                Normal = D * (1.0 / Length);
            }
            else
            {
                // On the axis: out along any side across it.
                const bool bUp = std::fabs(S.Y) < 0.9 * std::sqrt(LengthSquared > 0.0 ? LengthSquared : 1.0);
                Normal = bUp ? FNpcifyVec3(0.0, 1.0, 0.0) : FNpcifyVec3(1.0, 0.0, 0.0);
            }
        }
        return Best;
    }

    FNpcifyVec3 FNpcifyCameraBody::Settle(const FNpcifyVec3& P) const
    {
        FNpcifyVec3 Out = P;
        FNpcifyVec3 Normal;
        PushOut(*this, Out, Normal);
        return Out;
    }

    FNpcifyVec3 FNpcifyCameraBody::Slide(const FNpcifyVec3& From, const FNpcifyVec3& To) const
    {
        return IsEmpty() ? To : SlideIn(*this, From, To);
    }

    // --- Orbit ---

    bool FNpcifyOrbitSolver::IsFree(const FNpcifyOrbitInput& Input, const FNpcifyVec3& Way, double Radius)
    {
        FNpcifyVec3 Normal;
        return Radius >= MinMetres &&
            (!Input.Body || Input.Body->FreeDistance(Input.Target + Way * Radius, Normal) >= 0.0);
    }

    std::optional<double> FNpcifyOrbitSolver::Place(
        const FNpcifyOrbitInput& Input,
        const FNpcifyVec3& Way,
        double Wanted,
        double Push)
    {
        // The body takes the camera no farther than this, or than it already is.
        const double Far = std::max(Wanted + Push, ShownDistance.value_or(0.0));
        const double Low = MinMetres;
        const double High = std::max(Far, Low);
        const double R = std::max(Wanted, Low);
        const int OldSide = Side;
        Side = 0;
        if (!Input.Body || Input.Body->IsEmpty() || !(High > Low))
        {
            return R;
        }

        FNpcifyVec3 Normal;
        const auto Inside = [&](double T)
        {
            return Input.Body->FreeDistance(Input.Target + Way * T, Normal) < 0.0;
        };
        const auto Border = [&](double A, double B)
        {
            const bool bFrom = Inside(A);
            for (int K = 0; K < 14; ++K)
            {
                const double Mid = (A + B) / 2.0;
                (Inside(Mid) == bFrom ? A : B) = Mid;
            }
            return (A + B) / 2.0;
        };
        const auto Choose = [&](double Entry, double Exit) -> std::optional<double>
        {
            const bool bFront = Entry > Low + 1e-6;
            const bool bPast = Exit < High - 1e-6 && Exit + Edge <= Far + 1e-9;
            if (!bFront && !bPast)
            {
                Side = OldSide;
                return std::nullopt;
            }
            // The side of the last frame, while the camera stays at the same part.
            int Pick = bFront ? -1 : 1;
            if (bFront && bPast)
            {
                Pick = OldSide != 0 ? OldSide : (R - Entry <= Exit - R ? -1 : 1);
            }
            Side = Pick;
            return Pick < 0 ? Entry - Edge : Exit + Edge;
        };

        const int Count = std::max(1, static_cast<int>(std::ceil(std::min((High - Low) / BodyStep, 1.0e5))));
        double Before = Low;
        bool bWas = Inside(Low);
        double Entry = Low;
        for (int I = 1; I <= Count; ++I)
        {
            const double T = Low + (High - Low) * I / Count;
            const bool bNow = Inside(T);
            if (bNow != bWas)
            {
                const double Border1 = Border(Before, T);
                if (bNow)
                {
                    Entry = Border1;
                    if (Entry > R)
                    {
                        return R;
                    }
                }
                else if (R >= Entry && R <= Border1)
                {
                    return Choose(Entry, Border1);
                }
                bWas = bNow;
            }
            Before = T;
        }
        if (bWas && R >= Entry && R <= High)
        {
            return Choose(Entry, High);
        }
        return R;
    }

    FNpcifyOrbitResult FNpcifyOrbitSolver::Solve(const FNpcifyOrbitInput& Input)
    {
        const FNpcifyVec3& Target = Input.Target;
        const FNpcifyVec3& Wanted = Input.Wanted;
        const double Dt = Input.DeltaSeconds;
        const FNpcifyVec3 Offset = Wanted - Target;
        const double Far = Offset.Length();
        const bool bSnap = Input.Snap || !Shown || !(Dt > 0.0) || Distance(Target, LastTarget) > CutMetres ||
            Distance(Wanted, LastWanted) > CutMetres;
        ShownDistance.reset();
        if (!bSnap)
        {
            ShownDistance = Distance(*Shown, Target);
        }
        const auto Settle = [&Input](const FNpcifyVec3& P) { return Input.Body ? Input.Body->Settle(P) : P; };
        const auto Finish = [&](
            const FNpcifyVec3& Position,
            const FNpcifyVec3& Way,
            double InRadial,
            double Reachable,
            bool bHeld)
        {
            const FNpcifyVec3 Kept = bHeld ? Target + Way * Far : Wanted;
            Shown = Position;
            Direction = Way;
            Radial = InRadial;
            WantedDistance = Far;
            LastTarget = Target;
            LastWanted = Kept;
            FNpcifyOrbitResult Out;
            Out.Position = Position;
            Out.Wanted = Kept;
            Out.Reachable = Reachable;
            Out.Limited = Distance(Position, Kept) > 1e-4;
            Out.Held = bHeld;
            return Out;
        };
        if (Far < 1e-6)
        {
            return Finish(Settle(Wanted), Direction, 0.0, 0.0, false);
        }

        // The turn: in full, else by its parts, else none.
        const FNpcifyVec3 Want = Offset * (1.0 / Far);
        std::vector<FNpcifyVec3> Candidates{Want};
        if (!bSnap)
        {
            Candidates.push_back(WayOf(Azimuth(Want), Elevation(Direction)));
            Candidates.push_back(WayOf(Azimuth(Direction), Elevation(Want)));
            Candidates.push_back(Direction);
        }
        std::optional<double> Found;
        FNpcifyVec3 Way = Want;
        size_t Index = 0;
        for (; Index < Candidates.size(); ++Index)
        {
            Found = Place(Input, Candidates[Index], Far, PushMetres);
            if (Found)
            {
                Way = Candidates[Index];
                break;
            }
        }
        if (!Found && !bSnap)
        {
            // The body moved into the held place: the camera stays on its ray.
            Way = Direction;
            Found = Place(Input, Way, Far, FallbackPushMetres);
            if (!Found && IsFree(Input, Direction, Radial))
            {
                return Finish(*Shown, Direction, Radial, Radial, true);
            }
        }
        if (!Found)
        {
            const FNpcifyVec3 Position = Settle(bSnap ? Wanted : *Shown);
            const FNpcifyVec3 Away = Position - Target;
            const double Length = Away.Length() > 0.0 ? Away.Length() : 1.0;
            return Finish(Position, Away * (1.0 / Length), Length, Length, true);
        }

        const double Goal = *Found;
        const bool bHeld = Index > 0 && Distance(Way, Want) > 1e-9;
        double NewRadial = Goal;
        // A zoom moves at once; a body that no longer holds the distance eases.
        const bool bZoom = std::fabs(Far - WantedDistance) > 1e-6;
        if (!bSnap && !bZoom && Goal <= Far)
        {
            const double Start = std::fabs(Radial - WantedDistance) > 1e-4 ? std::min(Radial, Far) : Far;
            if (std::fabs(Start - Goal) > 1e-6)
            {
                const double Tau = Goal > Start ? RecoverSeconds : PullSeconds;
                const double Step = SolverSpeed * Dt;
                const double Eased = Goal + (Start - Goal) * std::exp(-Dt / Tau);
                const double Bounded = Clamp(Eased, Start - Step, Start + Step);
                NewRadial = (Bounded - Goal) * (Start - Goal) > 0.0 && IsFree(Input, Way, Bounded)
                    ? std::min(Bounded, Far)
                    : Goal;
            }
        }
        const FNpcifyVec3 End = Target + Way * NewRadial;
        if (bSnap)
        {
            return Finish(End, Way, NewRadial, Goal, bHeld);
        }
        // Along a free path, at most as far as the input moved plus the solver's speed.
        const double Reach =
            std::max(Distance(Wanted, LastWanted), Distance(Target, LastTarget)) + SolverSpeed * Dt;
        const double Gap = Distance(*Shown, End);
        const FNpcifyVec3 Aim = Gap > Reach ? Lerp(*Shown, End, Reach / Gap) : End;
        const FNpcifyVec3 Position = Gap > 1e-9 ? (Input.Body ? Input.Body->Slide(*Shown, Aim) : Aim) : *Shown;
        return Finish(Position, Way, NewRadial, Goal, bHeld);
    }
}
