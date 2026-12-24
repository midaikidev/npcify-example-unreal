#include "Core/NpcifyDirector.h"

#include "NpcifyCameraMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    using namespace CameraNumbers;

    namespace
    {
        /** The mean speed of the walk clip. */
        constexpr double BodyWalkSpeed = 0.926;
        constexpr double BodyTurnSpeed = FNpcifyRotationMath::Pi * 1.2;
        /** A larger turn has a clip, so that the feet do not slide. */
        constexpr double TurnClipFrom = 20.0 * FNpcifyRotationMath::Pi / 180.0;
        /** The idle clip starts this much before the end of a turn clip: its last frame does not show two times. */
        constexpr double ClipJoin = 0.02;
        /** A sit-down clip starts this far in front of the seat, and a stand-up clip ends there. */
        constexpr double SeatEntry = 0.3;
        constexpr double MostRise = 0.04;
        constexpr double SettleSeconds = 0.3;

        constexpr double LookSmoothSeconds = 0.22;
        constexpr double LookSpeed = 160.0;
        constexpr double HeadYaw = 70.0;
        constexpr double ChestYaw = 110.0;
        constexpr double LookPitch = 35.0;
        const char* const LookBones[FNpcifyLookLayer::BoneCount] = {"spine", "chest", "upperChest", "neck", "head"};
        constexpr double HeadShares[FNpcifyLookLayer::BoneCount] = {0.0, 0.0, 0.0, 0.4, 0.6};
        constexpr double ChestShares[FNpcifyLookLayer::BoneCount] = {0.15, 0.2, 0.15, 0.2, 0.3};
    }

    void FNpcifySceneBody::Put(const FNpcifyBodyPlace& Place)
    {
        Queue.clear();
        Clock = 0.0;
        Goal = Place;
        Root = Place.Position;
        Heading = Place.Heading;
        Up = 0.0;
        if (Place.bSit)
        {
            FTask Task;
            Task.Kind = EKind::Sit;
            Task.Heading = Place.Heading;
            Task.bDirect = true;
            Queue.push_back(Task);
        }
        Play("", 0.0, true);
    }

    void FNpcifySceneBody::SetMeasures(FMeasure Hips, FMeasure Lowest)
    {
        MeasureHips = std::move(Hips);
        MeasureLowest = std::move(Lowest);
    }

    FNpcifyBodyPlace FNpcifySceneBody::Now() const
    {
        // A body that moves has the height of a standing one.
        const bool bStill = Queue.empty();
        return {Goal.Anchor, Root, Heading, bStill && Goal.bSit, bStill ? Goal.Hips : 0.0};
    }

    std::string FNpcifySceneBody::SeatClip(const char* Name, const FNpcifySceneScript::FAnchor* Seat) const
    {
        return std::string(Name) + (Seat && Seat->bBed ? "_bed" : "_chair");
    }

    double FNpcifySceneBody::JoinSeconds(const std::string& Clip) const
    {
        const auto Seconds = ClipSeconds.find(Clip);
        return Seconds == ClipSeconds.end() ? 0.0 : std::max(Seconds->second - ClipJoin, 0.01);
    }

    bool FNpcifySceneBody::PlanMove(const FNpcifyBodyPlace& Target, const std::vector<FNpcifyVec3>& Players)
    {
        Queue.clear();
        FNpcifySceneSpace::FWalk Walk;
        const auto Before = [](const FNpcifyBodyPlace& Seat, double Angle) {
            return FNpcifyVec3(Seat.Position.X + std::sin(Angle) * SeatEntry, 0.0, Seat.Position.Z + std::cos(Angle) * SeatEntry);
        };
        const FNpcifyVec3 From = Goal.bSit ? Before({"", Root}, Heading) : Root;
        const FNpcifyVec3 To = Target.bSit ? Before(Target, Target.Heading) : Target.Position;
        // The long way round the player when necessary, then nearer, then any walk: the player steps back.
        if (!Space->FindWalk(From, To, FNpcifySceneSpace::KeepsAway(Players, FNpcifySceneSpace::PassDistance), Walk) &&
            !Space->FindWalk(From, To, FNpcifySceneSpace::KeepsAway(Players, 0.5), Walk) &&
            !Space->FindWalk(From, To, FNpcifySceneSpace::KeepsAway({}, 0.0), Walk)) return false;
        if (Goal.bSit)
        {
            Left = Goal.Anchor;
            FTask Task;
            Task.Kind = EKind::StandUp;
            Queue.push_back(Task);
        }
        for (const FNpcifyVec3& Point : Walk)
        {
            FTask Task;
            Task.Kind = EKind::Walk;
            Task.To = Point;
            Queue.push_back(Task);
        }
        Turn(Target);
        if (Target.bSit)
        {
            FTask Task;
            Task.Kind = EKind::Sit;
            Task.Heading = Target.Heading;
            Queue.push_back(Task);
        }
        return true;
    }

    void FNpcifySceneBody::Turn(const FNpcifyBodyPlace& Target)
    {
        Goal = Target;
        FTask Task;
        Task.Heading = Target.Heading;
        Queue.push_back(Task);
    }

    void FNpcifySceneBody::FaceAtEnd(double InHeading)
    {
        Goal.Heading = InHeading;
        const auto Last = std::find_if(Queue.rbegin(), Queue.rend(), [](const FTask& Task) { return Task.Kind == EKind::Turn; });
        if (Last != Queue.rend()) Last->Heading = InHeading;
        else Turn(Goal);
    }

    double FNpcifySceneBody::WalkMetres() const
    {
        double Metres = 0.0;
        FNpcifyVec3 From = Root;
        for (const FTask& Task : Queue)
        {
            if (Task.Kind != EKind::Walk) continue;
            Metres += FNpcifySceneSpace::Flat(Task.To, From);
            From = Task.To;
        }
        return Metres;
    }

    double FNpcifySceneBody::WalkSeconds() const { return WalkMetres() / BodyWalkSpeed; }

    void FNpcifySceneBody::Update(double Delta)
    {
        if (Queue.empty())
        {
            if (Goal.bSit && bUnmeasured) Up = RiseAt();
            return;
        }
        Clock += Delta;
        FTask& Task = Queue.front();
        switch (Task.Kind)
        {
        case EKind::Walk:
            return UpdateWalk(Task, Delta);
        case EKind::Turn:
            return UpdateTurn(Task, Delta);
        case EKind::Sit:
            return UpdateSit(Task);
        case EKind::Settle:
            return UpdateSettle(Task, Delta);
        case EKind::StandUp:
            return UpdateStandUp(Task);
        }
    }

    void FNpcifySceneBody::Next()
    {
        Queue.pop_front();
        Clock = 0.0;
    }

    void FNpcifySceneBody::UpdateWalk(FTask& Task, double Delta)
    {
        const double Dx = Task.To.X - Root.X, Dz = Task.To.Z - Root.Z;
        const double Far = std::hypot(Dx, Dz);
        if (!Task.bStarted)
        {
            Task.bStarted = true;
            Play("walk_loop", 0.3, true);
        }
        Heading += FNpcifySceneSpace::ShortAngle(std::atan2(Dx, Dz) - Heading) * std::min(1.0, Delta * 8.0);
        const double Step = BodyWalkSpeed * Delta;
        if (Far > Step)
        {
            Root.X += Dx / Far * Step;
            Root.Z += Dz / Far * Step;
            return;
        }
        // Each walk has a turn after it, which takes the body over.
        Root = Task.To;
        Next();
    }

    void FNpcifySceneBody::UpdateTurn(FTask& Task, double Delta)
    {
        const double Way = FNpcifySceneSpace::ShortAngle(Task.Heading - Heading);
        if (!Task.bStarted)
        {
            Task.bStarted = true;
            const bool bBack = std::fabs(Way) > FNpcifyRotationMath::Pi * 3.0 / 4.0;
            const std::string Clip = std::string(Way > 0.0 ? "turn_l" : "turn_r") + (bBack ? "180" : "90");
            const auto Seconds = ClipSeconds.find(Clip);
            if (std::fabs(Way) > TurnClipFrom && Seconds != ClipSeconds.end())
            {
                Task.Clip = Clip;
                Task.ClipYaw = (bBack ? FNpcifyRotationMath::Pi : FNpcifyRotationMath::Pi / 2.0) * (Way > 0.0 ? 1.0 : -1.0);
                Task.From = Heading;
                Task.Until = std::max(Seconds->second - ClipJoin, 0.01);
                Play(Task.Clip, 0.2, false);
            }
            else
            {
                Play("", 0.3, true);
            }
        }
        if (!Task.Clip.empty())
        {
            // The clip turns the hips by ClipYaw; the root takes the rest during the clip, and all of it at its end.
            const double Rest = FNpcifySceneSpace::ShortAngle(Task.Heading - Task.From - Task.ClipYaw);
            Heading = Task.From + Rest * std::min(1.0, Clock / Task.Until);
            if (Clock < Task.Until) return;
            Heading = Task.From + Rest + Task.ClipYaw;
            Play("", 0.0, true);
            Next();
            return;
        }
        const double Step = BodyTurnSpeed * Delta;
        if (std::fabs(Way) > Step)
        {
            Heading += Way < 0.0 ? -Step : Step;
            return;
        }
        Heading = Task.Heading;
        Next();
    }

    // --- Seats ---

    void FNpcifySceneBody::SitAt()
    {
        // The hips of the idle on a seat are over the root: the root goes to the seat in the same frame.
        Root = Goal.Position;
        Play(SeatClip("sit_idle", GoalSeat()), 0.0, true);
        FTask Task;
        Task.Kind = EKind::Settle;
        Queue.front() = Task;
        Clock = 0.0;
    }

    void FNpcifySceneBody::UpdateSit(FTask& Task)
    {
        if (!Task.bStarted) Heading = Task.Heading;
        if (Task.bDirect) return SitAt();
        if (!Task.bStarted)
        {
            Task.bStarted = true;
            Task.Clip = SeatClip("sit_down", GoalSeat());
            Task.Until = Clock + JoinSeconds(Task.Clip);
            Play(Task.Clip, 0.25, false);
            return;
        }
        if (Clock >= Task.Until) SitAt();
    }

    double FNpcifySceneBody::RiseAt()
    {
        const FNpcifySceneScript::FAnchor* Seat = GoalSeat();
        FNpcifyVec3 Lowest;
        bUnmeasured = false;
        if (!Seat || !Seat->bSeatTop) return 0.0;
        bUnmeasured = !MeasureLowest || !MeasureLowest(Lowest);
        return bUnmeasured ? 0.0 : Clamp(Finite(Seat->SeatTop - Seat->Sink - Lowest.Y, 0.0), -MostRise, MostRise);
    }

    void FNpcifySceneBody::UpdateSettle(FTask& Task, double Delta)
    {
        if (!Task.bStarted)
        {
            Task.bStarted = true;
            Task.Rise = RiseAt();
        }
        Up += (Task.Rise - Up) * std::min(1.0, Delta * 10.0);
        if (Clock <= SettleSeconds) return;
        Up = Task.Rise;
        Next();
    }

    void FNpcifySceneBody::UpdateStandUp(FTask& Task)
    {
        if (!Task.bStarted)
        {
            Task.bStarted = true;
            Up = 0.0;
            Task.Clip = SeatClip("stand_up", Space->GetScript().FindUsable(Left));
            Task.Until = Clock + JoinSeconds(Task.Clip);
            Play(Task.Clip, 0.2, false);
            return;
        }
        if (Clock < Task.Until) return;
        // The clip ends in front of the seat: the root goes to where the hips are.
        FNpcifyVec3 Hips(0.0, 0.0, SeatEntry);
        if (JoinSeconds(Task.Clip) > 0.0 && (!MeasureHips || !MeasureHips(Hips))) Hips = {};
        const double C = std::cos(Heading), S = std::sin(Heading);
        Root.X += Hips.X * C + Hips.Z * S;
        Root.Z += Hips.Z * C - Hips.X * S;
        Play("", 0.0, true);
        Next();
    }

    // --- The turn of the head ---

    const char* FNpcifyLookLayer::BoneName(size_t Bone) { return LookBones[Bone]; }

    void FNpcifyLookLayer::Set(double InYaw, double InPitch, bool bChest)
    {
        const double Limit = bChest ? ChestYaw : HeadYaw;
        GoalYaw = Clamp(InYaw, -Limit, Limit);
        GoalPitch = Clamp(InPitch, -LookPitch, LookPitch);
        GoalChest = bChest ? 1.0 : 0.0;
    }

    void FNpcifyLookLayer::Update(double Delta)
    {
        const double K = 1.0 - std::exp(-Delta / LookSmoothSeconds);
        const double Limit = LookSpeed * Delta;
        Yaw += Clamp((GoalYaw - Yaw) * K, -Limit, Limit);
        Pitch += Clamp((GoalPitch - Pitch) * K, -Limit, Limit);
        Chest += (GoalChest - Chest) * K;
        Weight += (WeightGoal - Weight) * std::min(1.0, Delta * 6.0);
    }

    std::array<double, FNpcifyLookLayer::BoneCount> FNpcifyLookLayer::Shares(const std::array<bool, BoneCount>& Present) const
    {
        std::array<double, BoneCount> Out{};
        double Total = 0.0;
        for (size_t I = 0; I < BoneCount; ++I)
        {
            if (Present[I]) Out[I] = HeadShares[I] * (1.0 - Chest) + ChestShares[I] * Chest;
            Total += Out[I];
        }
        for (double& Share : Out) Share = Total > 0.0 ? Share / Total : 0.0;
        return Out;
    }
}
