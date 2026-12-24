#include "Core/NpcifyHandClearance.h"

#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    namespace
    {
        using FMath = FNpcifyRotationMath;
        using FBody = FNpcifyHandBody;
        using FFrame = FNpcifyHandFrame;
        using FTurns = std::vector<FNpcifyVec3>;

        constexpr double Degree = FMath::Pi / 180.0;
        /** A contact that needs a larger turn is a pose that the body cannot judge: it stays. */
        constexpr double MaxCorrection = 35.0 * Degree;
        /** Loose cloth turns an arm by no more than this. */
        constexpr double ClothCap = 10.0 * Degree;
        constexpr int MaxIterations = 6;
        /** Keys that a correction holds before and after a contact, and the width of the smoothing. */
        constexpr int HoldFrames = 2;
        constexpr double SmoothSigma = 2.0;
        constexpr const char* ArmSideNames[2] = {"left", "right"};

        double Dot(const FNpcifyVec3& A, const FNpcifyVec3& B)
        {
            return FNpcifyVec3::Dot(A, B);
        }

        struct FPose
        {
            std::vector<FNpcifyQuat> Rotation;
            std::vector<FNpcifyVec3> Position;
        };

        void SolveBone(const FBody& Body, const FFrame& Frame, size_t Bone, FPose& Pose)
        {
            const int Up = Body.Parent[Bone];
            if (Up < 0)
            {
                Pose.Rotation[Bone] = Frame[Bone];
                Pose.Position[Bone] = Body.Rest[Bone];
                return;
            }
            const size_t P = static_cast<size_t>(Up);
            Pose.Rotation[Bone] = Pose.Rotation[P] * Frame[Bone];
            Pose.Position[Bone] = Pose.Rotation[P].Rotate(Body.Rest[Bone] - Body.Rest[P]) + Pose.Position[P];
        }

        FPose Solve(const FBody& Body, const FFrame& Frame)
        {
            FPose Pose;
            Pose.Rotation.resize(Body.Bones.size());
            Pose.Position.resize(Body.Bones.size());
            for (size_t Bone = 0; Bone < Body.Bones.size(); ++Bone)
            {
                SolveBone(Body, Frame, Bone, Pose);
            }
            return Pose;
        }

        /** One arm of the body: its bones, and its pose in a frame with a turn at the shoulder. */
        struct FArm
        {
            const FBody& Body;
            int Side;
            size_t Upper;
            size_t UpperParent;
            std::vector<size_t> Chain;

            FArm(const FBody& InBody, int InSide)
                : Body(InBody)
                , Side(InSide)
                , Upper(static_cast<size_t>(InBody.Find(std::string(ArmSideNames[InSide]) + "UpperArm")))
                , UpperParent(static_cast<size_t>(InBody.Parent[Upper]))
            {
                std::vector<bool> bIn(Body.Bones.size(), false);
                for (size_t Bone = 0; Bone < Body.Bones.size(); ++Bone)
                {
                    const int Up = Body.Parent[Bone];
                    if (Bone == Upper || (Up >= 0 && bIn[static_cast<size_t>(Up)]))
                    {
                        bIn[Bone] = true;
                        Chain.push_back(Bone);
                    }
                }
            }

            /** The rotation of the upper arm with a turn in the space of the rig. */
            FNpcifyQuat Turned(const FFrame& Frame, const FPose& Pose, const FNpcifyQuat& Turn) const
            {
                const FNpcifyQuat& P = Pose.Rotation[UpperParent];
                return P.Inverse() * (Turn * (P * Frame[Upper]));
            }

            /** Pose: the frame without a turn, or with another turn of this arm. */
            void Turn(const FFrame& Frame, const FNpcifyQuat& Turn, FPose& Pose) const
            {
                Pose.Rotation[Upper] = Pose.Rotation[UpperParent] * Turned(Frame, Pose, Turn);
                for (size_t I = 1; I < Chain.size(); ++I)
                {
                    SolveBone(Body, Frame, Chain[I], Pose);
                }
            }
        };

        struct FContact
        {
            FNpcifyVec3 Point;
            FNpcifyMapHit Hit;
        };

        std::optional<FContact> Deepest(const FArm& Arm, const FPose& Pose, bool bCloth)
        {
            const FBody& Body = Arm.Body;
            const auto& Hand = Body.Hands[static_cast<size_t>(Arm.Side)];
            std::vector<FNpcifyVec3> Points;
            Points.reserve(Hand.size());
            for (const FBody::FHandPoint& Point : Hand)
            {
                const size_t Bone = static_cast<size_t>(Point.Bone);
                Points.push_back(Pose.Rotation[Bone].Rotate(Point.Rest - Body.Rest[Bone]) + Pose.Position[Bone]);
            }
            std::vector<FContact> Contacts;
            size_t Best = 0;
            for (const FNpcifyRadialMap& Map : Body.Maps)
            {
                if (Map.bCloth != bCloth)
                {
                    continue;
                }
                const size_t Bone = static_cast<size_t>(Map.Bone);
                const FNpcifyQuat& Rotation = Pose.Rotation[Bone];
                const FNpcifyQuat Inverse = Rotation.Inverse();
                const std::string& Name = Body.Bones[Bone];
                const bool bTorso = Name == "hips" || Name == "spine" || Name == "chest" || Name == "upperChest";
                std::optional<FContact> Found;
                for (const FNpcifyVec3& Point : Points)
                {
                    const FNpcifyVec3 Local = Inverse.Rotate(Point - Pose.Position[Bone]) + Body.Rest[Bone];
                    FNpcifyMapHit Hit = Map.Query(Local);
                    if (!(Hit.Depth > 0.0))
                    {
                        continue;
                    }
                    if (bTorso)
                    {
                        // In front of the torso the way out to the front is the natural one, unless it
                        // is much longer than the shortest way out.
                        FNpcifyVec3 Offset = Local - Map.Origin;
                        Offset = Offset - Map.Axis * Dot(Offset, Map.Axis);
                        if (Dot(Offset, Body.Forward) > std::sqrt(0.5) * Offset.Length())
                        {
                            const double Front = Map.EscapeAlong(Local, Body.Forward);
                            if (Front <= 1.5 * Hit.Depth + 0.01)
                            {
                                Hit.Depth = Front;
                                Hit.Direction = Body.Forward;
                            }
                        }
                    }
                    if (!Found || Hit.Depth > Found->Hit.Depth)
                    {
                        Found = FContact{Point, Hit};
                    }
                }
                if (Found)
                {
                    Found->Hit.Direction = Rotation.Rotate(Found->Hit.Direction);
                    Found->Hit.SideDirection = Rotation.Rotate(Found->Hit.SideDirection);
                    Contacts.push_back(*Found);
                    if (Found->Hit.Depth > Contacts[Best].Hit.Depth)
                    {
                        Best = Contacts.size() - 1;
                    }
                }
            }
            if (Contacts.empty())
            {
                return std::nullopt;
            }
            FContact Out = Contacts[Best];
            if (Contacts.size() < 2)
            {
                return Out;
            }
            // The hand is in several parts at once: the smallest push that clears all of them.
            const FNpcifyVec3 Way = Out.Hit.Direction;
            FNpcifyVec3 Push = Way * Out.Hit.Depth;
            for (int Pass = 0; Pass < 3; ++Pass)
            {
                for (const FContact& Contact : Contacts)
                {
                    if (Dot(Contact.Hit.Direction, Way) <= -0.25)
                    {
                        continue;
                    }
                    const double Missing = Contact.Hit.Depth - Dot(Push, Contact.Hit.Direction);
                    if (Missing > 1e-6)
                    {
                        Push = Push + Contact.Hit.Direction * Missing;
                    }
                }
            }
            if (Push.Length() >= Out.Hit.Depth * 0.5)
            {
                Out.Hit.Depth = Push.Length();
                Out.Hit.Direction = Push.Normalized();
            }
            return Out;
        }

        double DepthWith(const FArm& Arm, const FFrame& Frame, const FNpcifyVec3& Turn, FPose& Pose)
        {
            Arm.Turn(Frame, FMath::FromVector(Turn), Pose);
            const auto Contact = Deepest(Arm, Pose, false);
            return Contact ? Contact->Hit.Depth : 0.0;
        }

        /** The part of a step that keeps the whole correction within a limit; false when there is none. */
        bool CapStep(FNpcifyQuat& Step, const FNpcifyQuat& Correction, double Limit)
        {
            if (FMath::ToVector(Correction).Length() >= Limit - 1e-6)
            {
                return false;
            }
            const FNpcifyVec3 Vector = FMath::ToVector(Step);
            double Low = 0.0;
            double High = 1.0;
            for (int I = 0; I < 10; ++I)
            {
                const double Mid = (Low + High) * 0.5;
                const bool bInside = FMath::ToVector(FMath::FromVector(Vector * Mid) * Correction).Length() <= Limit;
                (bInside ? Low : High) = Mid;
            }
            Step = FMath::FromVector(Vector * Low);
            return Low > 1e-4;
        }

        /** The turn at the shoulder that takes the hand out of the body in one frame, on top of Start. */
        FNpcifyVec3 FrameCorrection(
            const FArm& Arm,
            const FFrame& Frame,
            FPose& Pose,
            const FNpcifyVec3& Start,
            bool bCloth)
        {
            FNpcifyQuat Correction = FMath::FromVector(Start);
            FNpcifyQuat Added;
            Arm.Turn(Frame, Correction, Pose);
            std::optional<FContact> Contact = Deepest(Arm, Pose, bCloth);
            const FNpcifyVec3 Shoulder = Pose.Position[Arm.Upper];
            // A step that takes the hand deeper is undone: the last better pose stays.
            const auto Attempt = [&](const FNpcifyQuat& Step)
            {
                Arm.Turn(Frame, Step * Correction, Pose);
                const auto After = Deepest(Arm, Pose, bCloth);
                if (After && After->Hit.Depth >= Contact->Hit.Depth)
                {
                    return false;
                }
                Correction = Step * Correction;
                Added = Step * Added;
                Contact = After;
                return true;
            };
            for (int I = 0; I < MaxIterations && Contact; ++I)
            {
                const FNpcifyVec3 From = Contact->Point - Shoulder;
                double Depth = Contact->Hit.Depth;
                FNpcifyVec3 Way = Contact->Hit.Direction;
                // A turn of the arm cannot reach a way out along the arm: go out sideways.
                if (Contact->Hit.bSide && std::fabs(Dot(From.Normalized(), Way)) > 0.7)
                {
                    Depth = Contact->Hit.SideDepth;
                    Way = Contact->Hit.SideDirection;
                }
                if (!std::isfinite(Depth))
                {
                    break;
                }
                const FNpcifyVec3 To = From + Way * (Depth + FNpcifyHandClearance::Margin);
                FNpcifyQuat Step = FMath::Between(From, To);
                const double Angle = FMath::ToVector(Step * Correction).Length();
                if (bCloth && Angle > ClothCap)
                {
                    if (CapStep(Step, Correction, ClothCap))
                    {
                        Attempt(Step);
                    }
                    break;
                }
                if (Angle > MaxCorrection || !Attempt(Step))
                {
                    break;
                }
            }
            return FMath::ToVector(Added);
        }

        /** Holds the strongest correction near each frame, then smooths, so that an arm eases away. */
        FTurns WidenAndSmooth(const FTurns& In, int Hold, double Sigma)
        {
            const int Count = static_cast<int>(In.size());
            FTurns Held = In;
            for (int I = 0; I < Count; ++I)
            {
                for (int K = std::max(0, I - Hold); K <= std::min(Count - 1, I + Hold); ++K)
                {
                    if (Dot(In[static_cast<size_t>(K)], In[static_cast<size_t>(K)]) >
                        Dot(Held[static_cast<size_t>(I)], Held[static_cast<size_t>(I)]))
                    {
                        Held[static_cast<size_t>(I)] = In[static_cast<size_t>(K)];
                    }
                }
            }
            const int Reach = static_cast<int>(std::ceil(3.0 * Sigma));
            FTurns Out(In.size());
            for (int I = 0; I < Count; ++I)
            {
                double Weight = 0.0;
                FNpcifyVec3 Sum;
                for (int K = std::max(-Reach, -I); K <= std::min(Reach, Count - 1 - I); ++K)
                {
                    const double W = std::exp(-0.5 * (K / Sigma) * (K / Sigma));
                    Sum = Sum + Held[static_cast<size_t>(I + K)] * W;
                    Weight += W;
                }
                Out[static_cast<size_t>(I)] = Sum * (1.0 / Weight);
            }
            return Out;
        }

        /**
         * A hand that rests beside the hip in the whole clip gets one turn outward for all frames
         * (resting-arm.ts). False: the usual contact pass is right.
         */
        bool RestingTurn(const FArm& Arm, const std::vector<FFrame>& Frames, std::vector<FPose>& Poses, FTurns& Out)
        {
            const FBody& Body = Arm.Body;
            const std::string Name = ArmSideNames[Arm.Side];
            const int LegIndex = Body.Find(Name + "UpperLeg");
            const size_t Hand = static_cast<size_t>(Body.Find(Name + "Hand"));
            if (Frames.size() < 2 || LegIndex < 0)
            {
                return false;
            }
            FNpcifyVec3 Outward = Body.Rest[static_cast<size_t>(LegIndex)] - Body.Rest[0];
            Outward.Y = 0.0;
            const double Width = Outward.Length();
            const double Length = (Body.Rest[Arm.Upper] - Body.Rest[Hand]).Length();
            if (Width < 1e-6 || Length < 1e-6)
            {
                return false;
            }
            Outward = Outward.Normalized();
            const FNpcifyVec3 Axis = FNpcifyVec3::Cross(Outward, {0.0, 1.0, 0.0});
            FTurns Axes;
            FNpcifyVec3 First;
            for (size_t I = 0; I < Frames.size(); ++I)
            {
                Arm.Turn(Frames[I], FNpcifyQuat(), Poses[I]);
                const FNpcifyQuat Rotation = Poses[I].Rotation[0];
                const FNpcifyVec3 Wrist = Rotation.Inverse().Rotate(Poses[I].Position[Hand] - Poses[I].Position[0]);
                if (I == 0)
                {
                    First = Wrist;
                }
                const double Across = Dot(Wrist, Outward);
                if (Across < Width * 0.5 || std::fabs(Dot(Wrist, Axis)) > Across || std::fabs(Wrist.Y) > Length * 0.3 ||
                    (Wrist - First).Length() > Length * 0.1 || !Deepest(Arm, Poses[I], false))
                {
                    return false;
                }
                Axes.push_back(Rotation.Rotate(Axis));
            }
            double Angle = Degree;
            for (size_t I = 0; I < Frames.size(); ++I)
            {
                while (DepthWith(Arm, Frames[I], Axes[I] * Angle, Poses[I]) > 0.0)
                {
                    Angle += Degree;
                    if (Angle > MaxCorrection)
                    {
                        return false;
                    }
                }
            }
            Angle = std::min(MaxCorrection, Angle + std::atan2(FNpcifyHandClearance::Margin, Length));
            for (size_t I = 0; I < Frames.size(); ++I)
            {
                Axes[I] = Axes[I] * Angle;
                if (DepthWith(Arm, Frames[I], Axes[I], Poses[I]) > 0.0)
                {
                    return false;
                }
            }
            Out = std::move(Axes);
            return true;
        }

        /** The smoothing can take a hand deeper than no turn at all: then a part of the turn is better. */
        void KeepNoDeeper(const FArm& Arm, const std::vector<FFrame>& Frames, std::vector<FPose>& Poses, FTurns& Total)
        {
            for (size_t I = 0; I < Total.size(); ++I)
            {
                const FNpcifyVec3 Turn = Total[I];
                if (Turn.Length() < 0.5 * Degree)
                {
                    continue;
                }
                const double Untouched = DepthWith(Arm, Frames[I], {}, Poses[I]);
                double Best = DepthWith(Arm, Frames[I], Turn, Poses[I]);
                if (Best <= Untouched + 0.002)
                {
                    continue;
                }
                for (const double Scale : {0.75, 0.5, 0.25, 0.0})
                {
                    const double Depth = DepthWith(Arm, Frames[I], Turn * Scale, Poses[I]);
                    if (Depth < Best - 0.001)
                    {
                        Best = Depth;
                        Total[I] = Turn * Scale;
                    }
                }
            }
        }

        void KeepShortWay(std::vector<FFrame>& Frames, size_t Bone)
        {
            for (size_t I = 0; I < Frames.size(); ++I)
            {
                FNpcifyQuat& Q = Frames[I][Bone];
                Q = Q.Normalized();
                if (I > 0)
                {
                    const FNpcifyQuat& P = Frames[I - 1][Bone];
                    if (P.X * Q.X + P.Y * Q.Y + P.Z * Q.Z + P.W * Q.W < 0.0)
                    {
                        Q = {-Q.X, -Q.Y, -Q.Z, -Q.W};
                    }
                }
            }
        }

        // --- Face reach: the skeleton of the motion generator (SOMA, T-pose, metres, +Z forward) ---

        struct FSourceBone
        {
            const char* Name;
            int Parent;
            FNpcifyVec3 Rest;
        };

        const FSourceBone SourceBones[] = {
            {"hips", -1, {0, 1, 0}},
            {"spine", 0, {-0.0001, 1.05, -0.0005}},
            {"chest", 1, {-0.0001, 1.1213, -0.0008}},
            {"upperChest", 2, {-0.0001, 1.1968, -0.009}},
            {"neck", 3, {-0.002, 1.4599, -0.0145}},
            {"head", 4, {-0.0011, 1.5994, 0.0241}},
            {"leftShoulder", 3, {0.0161, 1.4292, 0.0421}},
            {"leftUpperArm", 6, {0.1653, 1.4292, -0.0129}},
            {"leftLowerArm", 7, {0.4527, 1.4292, -0.0129}},
            {"leftHand", 8, {0.7236, 1.4292, -0.0129}},
            {"rightShoulder", 3, {-0.0139, 1.4286, 0.0431}},
            {"rightUpperArm", 10, {-0.1643, 1.4286, -0.0123}},
            {"rightLowerArm", 11, {-0.4517, 1.4286, -0.0123}},
            {"rightHand", 12, {-0.723, 1.4286, -0.0123}},
        };
        constexpr size_t SourceCount = sizeof(SourceBones) / sizeof(SourceBones[0]);
        constexpr size_t SourceHead = 5;
        const FNpcifyVec3 SourceMouth(0.0002, -0.0257, 0.1011);
        constexpr double SourceHandLength = 0.19;
        /** The middle of the palm as a share of the hand's length from the wrist. */
        constexpr double PalmShare = 0.45;
        /** Full reach within this distance of the source's palm from its mouth, none beyond FaceFar. */
        constexpr double FaceNear = 0.05;
        constexpr double FaceFar = 0.09;

        struct FReach
        {
            double Weight = 0.0;
            FNpcifyVec3 Target;
        };

        FReach ReachTarget(const FBody& Body, const std::array<int, SourceCount>& BoneOf, const FFrame& Frame, const FPose& Pose, int Side)
        {
            std::array<FNpcifyQuat, SourceCount> Rotation;
            std::array<FNpcifyVec3, SourceCount> Position;
            for (size_t I = 0; I < SourceCount; ++I)
            {
                const FSourceBone& Bone = SourceBones[I];
                const FNpcifyQuat Local = BoneOf[I] >= 0 ? Frame[static_cast<size_t>(BoneOf[I])] : FNpcifyQuat();
                if (Bone.Parent < 0)
                {
                    Rotation[I] = Local;
                    Position[I] = Bone.Rest;
                    continue;
                }
                const size_t P = static_cast<size_t>(Bone.Parent);
                Rotation[I] = Rotation[P] * Local;
                Position[I] = Rotation[P].Rotate(Bone.Rest - SourceBones[P].Rest) + Position[P];
            }
            const size_t Hand = Side == 0 ? 9 : 13;
            const FNpcifyVec3 Along = (SourceBones[Hand].Rest - SourceBones[Hand - 1].Rest).Normalized();
            const FNpcifyVec3 Palm = Rotation[Hand].Rotate(Along * (PalmShare * SourceHandLength)) + Position[Hand];
            const FNpcifyVec3 Mouth = Rotation[SourceHead].Rotate(SourceMouth) + Position[SourceHead];
            const double T = std::min(std::max(((Palm - Mouth).Length() - FaceNear) / (FaceFar - FaceNear), 0.0), 1.0);
            FReach Out;
            Out.Weight = 1.0 - T * T * (3.0 - 2.0 * T);
            if (Out.Weight <= 0.0)
            {
                return Out;
            }
            // The palm at the same place of the character's face, by the size of the face.
            const size_t Head = static_cast<size_t>(Body.Find("head"));
            const FNpcifyVec3 Face = *Body.Mouth - Body.Rest[Head];
            const FNpcifyVec3 Relative =
                Rotation[SourceHead].Inverse().Rotate(Palm - Mouth) * (Face.Length() / SourceMouth.Length());
            Out.Target = Pose.Rotation[Head].Rotate(Relative) + Pose.Rotation[Head].Rotate(Face) + Pose.Position[Head];
            return Out;
        }

        /** Bends the elbow so that the palm can reach the target, then turns the arm toward it. */
        void SolveReach(const FBody& Body, const FPose& Pose, int Side, const FNpcifyVec3& Target, FNpcifyVec3& Shoulder, FNpcifyVec3& Elbow)
        {
            const std::string Name = ArmSideNames[Side];
            const size_t Lower = static_cast<size_t>(Body.Find(Name + "LowerArm"));
            const size_t Hand = static_cast<size_t>(Body.Find(Name + "Hand"));
            const FNpcifyVec3 S = Pose.Position[static_cast<size_t>(Body.Find(Name + "UpperArm"))];
            const FNpcifyVec3 E = Pose.Position[Lower];
            const FNpcifyVec3 Along = (Body.Rest[Hand] - Body.Rest[Lower]).Normalized();
            const FNpcifyVec3 Palm =
                Pose.Rotation[Hand].Rotate(Along * (PalmShare * Body.HandLength[static_cast<size_t>(Side)])) + Pose.Position[Hand];
            const FNpcifyVec3 Forearm = Palm - E;
            const double A = (E - S).Length();
            const double B = Forearm.Length();
            const double Wanted = std::max(std::fabs(A - B) + 1e-4, std::min(A + B - 1e-4, (Target - S).Length()));
            const auto AngleFor = [A, B](double C)
            {
                return std::acos(std::min(std::max((A * A + B * B - C * C) / (2.0 * A * B), -1.0), 1.0));
            };
            const double Bend = AngleFor(Wanted) - AngleFor((Palm - S).Length());
            FNpcifyVec3 Axis = FNpcifyVec3::Cross(E - S, Forearm);
            if (Dot(Axis, Axis) < 1e-10)
            {
                // A straight arm: bend toward the front of the body.
                Axis = FNpcifyVec3::Cross(E - S, Body.Forward);
            }
            const FNpcifyQuat Turn = FMath::FromAxisAngle(Axis.Normalized(), -Bend);
            Elbow = FMath::ToVector(Turn);
            Shoulder = FMath::ToVector(FMath::Between(Turn.Rotate(Forearm) + E - S, Target - S));
        }

        void TurnBone(const FBody& Body, std::vector<FFrame>& Frames, size_t Bone, const FTurns& Turns)
        {
            for (size_t I = 0; I < Frames.size(); ++I)
            {
                const FNpcifyQuat P = Solve(Body, Frames[I]).Rotation[static_cast<size_t>(Body.Parent[Bone])];
                Frames[I][Bone] = P.Inverse() * (FMath::FromVector(Turns[I]) * (P * Frames[I][Bone]));
            }
            KeepShortWay(Frames, Bone);
        }
    }

    bool FNpcifyHandClearance::IsGeneratedMotion(const FNpcifyVec3& RestHips)
    {
        return std::fabs(RestHips.X) < 0.001 && std::fabs(RestHips.Y - 1.0) < 0.001 && std::fabs(RestHips.Z) < 0.001;
    }

    double FNpcifyHandClearance::Depth(const FNpcifyHandBody& Body, const FNpcifyHandFrame& Frame, int Side)
    {
        const auto Contact = Deepest(FArm(Body, Side), Solve(Body, Frame), false);
        return Contact ? Contact->Hit.Depth : 0.0;
    }

    std::vector<int> FNpcifyHandClearance::ReachFace(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames)
    {
        std::vector<int> Changed;
        if (!Body.Mouth || Body.Find("head") < 0)
        {
            return Changed;
        }
        std::array<int, SourceCount> BoneOf{};
        for (size_t I = 0; I < SourceCount; ++I)
        {
            BoneOf[I] = Body.Find(SourceBones[I].Name);
        }
        const std::vector<FNpcifyHandFrame> Source = Frames;
        for (int Side = 0; Side < 2; ++Side)
        {
            const int Upper = Body.Find(std::string(ArmSideNames[Side]) + "UpperArm");
            const int Lower = Body.Find(std::string(ArmSideNames[Side]) + "LowerArm");
            if (Lower < 0 || Upper < 0 || Body.Parent[static_cast<size_t>(Upper)] < 0)
            {
                continue;
            }
            FTurns Elbows(Source.size());
            FTurns Shoulders(Source.size());
            bool bAny = false;
            for (size_t I = 0; I < Source.size(); ++I)
            {
                const FPose Pose = Solve(Body, Source[I]);
                const FReach Reach = ReachTarget(Body, BoneOf, Source[I], Pose, Side);
                if (Reach.Weight > 0.0)
                {
                    bAny = true;
                    SolveReach(Body, Pose, Side, Reach.Target, Shoulders[I], Elbows[I]);
                    Elbows[I] = Elbows[I] * Reach.Weight;
                    Shoulders[I] = Shoulders[I] * Reach.Weight;
                }
            }
            if (!bAny)
            {
                continue;
            }
            TurnBone(Body, Frames, static_cast<size_t>(Lower), WidenAndSmooth(Elbows, 0, 2.0));
            TurnBone(Body, Frames, static_cast<size_t>(Upper), WidenAndSmooth(Shoulders, 0, 2.0));
            Changed.push_back(Lower);
            Changed.push_back(Upper);
        }
        return Changed;
    }

    std::vector<int> FNpcifyHandClearance::ClearHands(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames)
    {
        std::vector<int> Changed;
        std::vector<FPose> Poses;
        Poses.reserve(Frames.size());
        for (const FNpcifyHandFrame& Frame : Frames)
        {
            Poses.push_back(Solve(Body, Frame));
        }
        for (int Side = 0; Side < 2; ++Side)
        {
            const FArm Arm(Body, Side);
            FTurns Total(Frames.size());
            const bool bResting = RestingTurn(Arm, Frames, Poses, Total);
            bool bChanged = bResting;
            // Body: two passes, the second removes what the smoothing of the first left. Cloth: one.
            for (int Pass = bResting ? 2 : 0; Pass < 3; ++Pass)
            {
                FTurns Raw(Frames.size());
                bool bAny = false;
                for (size_t I = 0; I < Frames.size(); ++I)
                {
                    Raw[I] = FrameCorrection(Arm, Frames[I], Poses[I], Total[I], Pass == 2);
                    bAny = bAny || Dot(Raw[I], Raw[I]) >= 1e-10;
                }
                if (!bAny)
                {
                    continue;
                }
                bChanged = true;
                const FTurns Smooth = WidenAndSmooth(Raw, HoldFrames, SmoothSigma);
                for (size_t I = 0; I < Frames.size(); ++I)
                {
                    Total[I] = FMath::ToVector(FMath::FromVector(Smooth[I]) * FMath::FromVector(Total[I]));
                }
            }
            if (bChanged)
            {
                KeepNoDeeper(Arm, Frames, Poses, Total);
                for (size_t I = 0; I < Frames.size(); ++I)
                {
                    Frames[I][Arm.Upper] = Arm.Turned(Frames[I], Poses[I], FMath::FromVector(Total[I]));
                }
                KeepShortWay(Frames, Arm.Upper);
                Changed.push_back(static_cast<int>(Arm.Upper));
            }
        }
        return Changed;
    }

    std::vector<int> FNpcifyHandClearance::Apply(const FNpcifyHandBody& Body, std::vector<FNpcifyHandFrame>& Frames, bool bFaceReach)
    {
        std::vector<int> Changed = bFaceReach ? ReachFace(Body, Frames) : std::vector<int>();
        for (const int Bone : ClearHands(Body, Frames))
        {
            if (std::find(Changed.begin(), Changed.end(), Bone) == Changed.end())
            {
                Changed.push_back(Bone);
            }
        }
        return Changed;
    }
}
