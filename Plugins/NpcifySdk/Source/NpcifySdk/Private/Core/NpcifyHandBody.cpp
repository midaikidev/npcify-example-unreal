#include "Core/NpcifyHandClearance.h"

#include "Core/NpcifyGlb.h"
#include "Core/NpcifyRotationMath.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <set>

namespace Npcify
{
    namespace
    {
        constexpr double ArmWeightLimit = 0.05;
        constexpr double HandSkinDistance = 0.035;
        constexpr double TriangleSampleEdge = 0.02;
        constexpr size_t MaxHandPoints = 48;
        /** Each third vertex near the hips can touch a seat. */
        constexpr size_t SeatStep = 3;
        constexpr double SeatReach = 0.45;
        constexpr double SeatRadius = 0.16;
        constexpr const char* SideNames[2] = {"left", "right"};
        constexpr const char* Fingers[] = {"Thumb", "Index", "Middle", "Ring", "Little"};

        using FJsonValue = FNpcifyMsgPackValue;
        using FSegment = std::pair<FNpcifyVec3, FNpcifyVec3>;

        bool StartsWith(const std::string& Text, const std::string& Start)
        {
            return Text.compare(0, Start.size(), Start) == 0;
        }

        bool IsHandBone(const std::string& Name, const std::string& Side)
        {
            if (!StartsWith(Name, Side))
            {
                return false;
            }
            const std::string Rest = Name.substr(Side.size());
            return Rest == "Hand" || std::any_of(std::begin(Fingers), std::end(Fingers), [&Rest](const char* Finger) {
                return StartsWith(Rest, Finger);
            });
        }

        bool IsArmBone(const std::string& Name)
        {
            for (const char* Side : SideNames)
            {
                if (IsHandBone(Name, Side) || StartsWith(Name, std::string(Side) + "UpperArm") ||
                    StartsWith(Name, std::string(Side) + "LowerArm") || StartsWith(Name, std::string(Side) + "Hand"))
                {
                    return true;
                }
            }
            return false;
        }

        std::string Lower(std::string Text)
        {
            std::transform(Text.begin(), Text.end(), Text.begin(), [](unsigned char C) {
                return static_cast<char>(std::tolower(C));
            });
            return Text;
        }

        bool IsBust(const std::string& Name)
        {
            const std::string Text = Lower(Name);
            return Text.find("bust") != std::string::npos || Text.find("breast") != std::string::npos ||
                Text.find("oppai") != std::string::npos;
        }

        /** A bone of a wing or a tail: it swings beside the body, and the arms push it. */
        bool IsAppendage(const std::string& Name)
        {
            std::set<std::string> Words;
            std::string Word;
            char Before = 0;
            for (const char C : Name + ' ')
            {
                const bool bUpper = C >= 'A' && C <= 'Z';
                const bool bLower = C >= 'a' && C <= 'z';
                const bool bBreak = bUpper && ((Before >= 'a' && Before <= 'z') || (Before >= '0' && Before <= '9'));
                if ((!bUpper && !bLower) || bBreak)
                {
                    Words.insert(Word);
                    Word.clear();
                }
                if (bUpper || bLower)
                {
                    Word += bUpper ? static_cast<char>(C - 'A' + 'a') : C;
                }
                Before = C;
            }
            return Words.count("appendage") || Words.count("wing") || Words.count("wings") ||
                (Words.count("tail") && !Words.count("coat"));
        }

        double DistanceToSegment(const FNpcifyVec3& P, const FSegment& S)
        {
            const FNpcifyVec3 AB = S.second - S.first;
            const double T = FNpcifyVec3::Dot(P - S.first, AB) / std::max(FNpcifyVec3::Dot(AB, AB), 1e-12);
            return (P - (S.first + AB * std::min(std::max(T, 0.0), 1.0))).Length();
        }

        /** The VRM bone names and the nodes of a VRM 1.0 or 0.x file. */
        std::map<std::string, int> HumanBones(const FNpcifyGlb& Glb, bool& bVrm0)
        {
            std::map<std::string, int> Out;
            const size_t Nodes = Glb.Count("nodes");
            const auto Add = [&](const std::string& Name, int64_t Node)
            {
                if (!Name.empty() && Node >= 0 && static_cast<size_t>(Node) < Nodes)
                {
                    Out[Name] = static_cast<int>(Node);
                }
            };
            bVrm0 = false;
            const FJsonValue* Extensions = Glb.Json().FindField("extensions");
            const FJsonValue* Vrm1 = Extensions ? Extensions->FindField("VRMC_vrm") : nullptr;
            const FJsonValue* Vrm = Vrm1 ? Vrm1 : (Extensions ? Extensions->FindField("VRM") : nullptr);
            const FJsonValue* Humanoid = Vrm ? Vrm->FindField("humanoid") : nullptr;
            if (!Humanoid)
            {
                return Out;
            }
            if (Vrm1)
            {
                const FJsonValue* Bones = Humanoid->FindField("humanBones");
                for (const auto& Pair : Bones ? Bones->MapValue : std::map<std::string, FJsonValue>())
                {
                    Add(Pair.first, FNpcifyGlb::Integer(Pair.second, "node"));
                }
                return Out;
            }
            bVrm0 = true;
            for (const FJsonValue& Bone : FNpcifyGlb::Array(*Humanoid, "humanBones"))
            {
                const FJsonValue* NameField = Bone.FindField("bone");
                std::string Name = NameField ? NameField->AsString() : "";
                // VRM 1.0 names the joints of the thumb one joint nearer to the wrist.
                for (const char* Side : SideNames)
                {
                    const std::string Thumb = std::string(Side) + "Thumb";
                    if (Name == Thumb + "Proximal") Name = Thumb + "Metacarpal";
                    else if (Name == Thumb + "Intermediate") Name = Thumb + "Proximal";
                }
                Add(Name, FNpcifyGlb::Integer(Bone, "node"));
            }
            return Out;
        }

        /** The mesh nodes and morph targets of the open mouth ("aa", VRM 0.x "a"). */
        std::vector<std::pair<int, int64_t>> MouthMorphs(const FNpcifyGlb& Glb, bool bVrm0)
        {
            std::vector<std::pair<int, int64_t>> Out;
            const FJsonValue* Extensions = Glb.Json().FindField("extensions");
            const auto Path = [](const FJsonValue* Value, std::initializer_list<const char*> Keys)
            {
                for (const char* Key : Keys)
                {
                    Value = Value ? Value->FindField(Key) : nullptr;
                }
                return Value;
            };
            if (!bVrm0)
            {
                const FJsonValue* Mouth = Path(Extensions, {"VRMC_vrm", "expressions", "preset", "aa"});
                for (const FJsonValue& Bind : Mouth ? FNpcifyGlb::Array(*Mouth, "morphTargetBinds") : std::vector<FJsonValue>())
                {
                    Out.emplace_back(static_cast<int>(FNpcifyGlb::Integer(Bind, "node")), FNpcifyGlb::Integer(Bind, "index"));
                }
                return Out;
            }
            const FJsonValue* Master = Path(Extensions, {"VRM", "blendShapeMaster"});
            if (!Master)
            {
                return Out;
            }
            for (const FJsonValue& Group : FNpcifyGlb::Array(*Master, "blendShapeGroups"))
            {
                const FJsonValue* Preset = Group.FindField("presetName");
                if (!Preset || Lower(Preset->AsString()) != "a")
                {
                    continue;
                }
                for (const FJsonValue& Bind : FNpcifyGlb::Array(Group, "binds"))
                {
                    const int64_t Mesh = FNpcifyGlb::Integer(Bind, "mesh");
                    for (const int Node : Glb.SceneOrder())
                    {
                        if (Mesh >= 0 && FNpcifyGlb::Integer(*Glb.Item("nodes", Node), "mesh") == Mesh)
                        {
                            Out.emplace_back(Node, FNpcifyGlb::Integer(Bind, "index"));
                        }
                    }
                }
            }
            return Out;
        }

        /** One drawn part of a skinned mesh at rest. */
        struct FSkinned
        {
            const FJsonValue* Primitive = nullptr;
            std::vector<FNpcifyVec3> Rest;
            /** Four joints (as nodes) and weights for each vertex. */
            std::vector<int> Joints;
            std::vector<float> Weights;
        };

        bool ReadSkinned(const FNpcifyGlb& Glb, const FJsonValue& Primitive, const FJsonValue& Skin, FSkinned& Out)
        {
            const FJsonValue* Attributes = Primitive.FindField("attributes");
            if (!Attributes)
            {
                return false;
            }
            std::vector<float> Position;
            std::vector<float> Joint;
            std::vector<float> Inverse;
            int PerPosition = 0;
            int PerJoint = 0;
            int PerWeight = 0;
            int PerMatrix = 0;
            if (!Glb.ReadAccessor(FNpcifyGlb::Integer(*Attributes, "POSITION"), Position, PerPosition) || PerPosition != 3 ||
                !Glb.ReadAccessor(FNpcifyGlb::Integer(*Attributes, "JOINTS_0"), Joint, PerJoint) || PerJoint != 4 ||
                !Glb.ReadAccessor(FNpcifyGlb::Integer(*Attributes, "WEIGHTS_0"), Out.Weights, PerWeight) || PerWeight != 4)
            {
                return false;
            }
            const size_t Count = Position.size() / 3;
            if (Joint.size() != Count * 4 || Out.Weights.size() != Count * 4)
            {
                return false;
            }
            const auto& Bones = FNpcifyGlb::Array(Skin, "joints");
            const bool bInverse = Glb.ReadAccessor(FNpcifyGlb::Integer(Skin, "inverseBindMatrices"), Inverse, PerMatrix) &&
                PerMatrix == 16 && Inverse.size() >= Bones.size() * 16;
            std::vector<int> NodeOf(Bones.size(), -1);
            std::vector<FNpcifyTransform> ToRest(Bones.size());
            for (size_t I = 0; I < Bones.size(); ++I)
            {
                const int64_t Node = static_cast<int64_t>(Bones[I].AsDouble(-1.0));
                if (Node < 0 || static_cast<size_t>(Node) >= Glb.Worlds().size())
                {
                    return false;
                }
                NodeOf[I] = static_cast<int>(Node);
                ToRest[I] = Glb.Worlds()[static_cast<size_t>(Node)];
                if (bInverse)
                {
                    const float* M = &Inverse[I * 16];
                    ToRest[I] = ToRest[I] * FNpcifyTransform{
                        {M[0], M[1], M[2]}, {M[4], M[5], M[6]}, {M[8], M[9], M[10]}, {M[12], M[13], M[14]}};
                }
            }
            Out.Primitive = &Primitive;
            Out.Rest.resize(Count);
            Out.Joints.assign(Count * 4, -1);
            for (size_t V = 0; V < Count; ++V)
            {
                const FNpcifyVec3 P(Position[V * 3], Position[V * 3 + 1], Position[V * 3 + 2]);
                float Sum = 0.0f;
                for (size_t K = 0; K < 4; ++K)
                {
                    Sum += Out.Weights[V * 4 + K];
                }
                FNpcifyVec3 Rest;
                for (size_t K = 0; K < 4; ++K)
                {
                    const size_t Bone = static_cast<size_t>(std::max(Joint[V * 4 + K], 0.0f));
                    if (Bone >= NodeOf.size())
                    {
                        return false;
                    }
                    Out.Joints[V * 4 + K] = NodeOf[Bone];
                    const float Weight = Sum > 0.0f ? Out.Weights[V * 4 + K] / Sum : (K == 0 ? 1.0f : 0.0f);
                    Out.Weights[V * 4 + K] = Weight;
                    if (Weight != 0.0f)
                    {
                        Rest = Rest + ToRest[Bone].Point(P) * Weight;
                    }
                }
                Out.Rest[V] = Rest;
            }
            return true;
        }
    }

    // --- Body ---

    int FNpcifyHandBody::Find(const std::string& Bone) const
    {
        const auto It = std::find(Bones.begin(), Bones.end(), Bone);
        return It == Bones.end() ? -1 : static_cast<int>(It - Bones.begin());
    }

    namespace
    {
        /** Half a turn about the vertical axis. */
        FNpcifyVec3 Turned(const FNpcifyVec3& V)
        {
            return {-V.X, V.Y, -V.Z};
        }
    }

    std::shared_ptr<const FNpcifyHandBody> FNpcifyHandBody::Build(const FNpcifyGlb& Glb)
    {
        bool bVrm0 = false;
        const std::map<std::string, int> Human = HumanBones(Glb, bVrm0);
        for (const char* Needed : {"hips", "leftUpperArm", "rightUpperArm", "leftHand", "rightHand"})
        {
            if (!Human.count(Needed))
            {
                return nullptr;
            }
        }
        auto Out = std::make_shared<FNpcifyHandBody>();
        const size_t Nodes = Glb.Parents().size();
        std::map<int, std::string> NameOfNode;
        for (const auto& Pair : Human)
        {
            NameOfNode[Pair.second] = Pair.first;
        }
        std::vector<int> BoneOfNode(Nodes, -1);
        // The nearest bone of the body above each node, or the node itself.
        std::vector<int> Attach(Nodes, -1);
        for (const int Node : Glb.SceneOrder())
        {
            const size_t N = static_cast<size_t>(Node);
            const int Up = Glb.Parents()[N];
            Attach[N] = Up >= 0 ? Attach[static_cast<size_t>(Up)] : -1;
            const auto Found = NameOfNode.find(Node);
            if (Found == NameOfNode.end())
            {
                continue;
            }
            BoneOfNode[N] = static_cast<int>(Out->Bones.size());
            Out->Bones.push_back(Found->second);
            Out->Parent.push_back(Attach[N]);
            Out->Rest.push_back(Glb.Worlds()[N].Origin);
            Attach[N] = BoneOfNode[N];
        }
        const int Hips = Out->Find("hips");
        for (int Side = 0; Side < 2; ++Side)
        {
            const std::string Name = SideNames[Side];
            if (Hips != 0 || Out->Find(Name + "Hand") < 0 || Out->Find(Name + "UpperArm") < 0 ||
                Out->Parent[static_cast<size_t>(Out->Find(Name + "UpperArm"))] < 0)
            {
                return nullptr;
            }
        }
        const auto RestOf = [&Out](const std::string& Bone) -> std::optional<FNpcifyVec3>
        {
            const int Index = Out->Find(Bone);
            return Index >= 0 ? std::optional<FNpcifyVec3>(Out->Rest[static_cast<size_t>(Index)]) : std::nullopt;
        };

        std::array<std::vector<FSegment>, 2> Segments;
        for (int Side = 0; Side < 2; ++Side)
        {
            const std::string Name = SideNames[Side];
            const FNpcifyVec3 Wrist = *RestOf(Name + "Hand");
            const FNpcifyVec3 Elbow = RestOf(Name + "LowerArm").value_or(Wrist);
            for (const char* Finger : Fingers)
            {
                std::vector<FNpcifyVec3> Chain;
                for (const char* Part : {"Metacarpal", "Proximal", "Intermediate", "Distal"})
                {
                    if (const auto Joint = RestOf(Name + Finger + Part))
                    {
                        Chain.push_back(*Joint);
                    }
                }
                FNpcifyVec3 Previous = Wrist;
                for (const FNpcifyVec3& Joint : Chain)
                {
                    Segments[static_cast<size_t>(Side)].emplace_back(Previous, Joint);
                    Previous = Joint;
                }
                if (Chain.size() >= 2)
                {
                    const FNpcifyVec3 End = Chain.back();
                    Segments[static_cast<size_t>(Side)].emplace_back(End, End + (End - Chain[Chain.size() - 2]));
                }
            }
            if (Segments[static_cast<size_t>(Side)].empty())
            {
                Segments[static_cast<size_t>(Side)].emplace_back(Wrist, Wrist + (Wrist - Elbow).Normalized() * 0.15);
            }
        }

        // What each bone of the body is, once.
        std::vector<int> HandSide(Out->Bones.size(), -1);
        std::vector<bool> bArm(Out->Bones.size(), false);
        for (size_t I = 0; I < Out->Bones.size(); ++I)
        {
            bArm[I] = IsArmBone(Out->Bones[I]);
            for (int Side = 0; Side < 2; ++Side)
            {
                if (IsHandBone(Out->Bones[I], SideNames[Side]))
                {
                    HandSide[I] = Side;
                }
            }
        }
        std::vector<bool> bBust(Nodes, false);
        std::vector<bool> bAppendage(Nodes, false);
        for (size_t N = 0; N < Nodes; ++N)
        {
            const FJsonValue* Name = Glb.Item("nodes", static_cast<int64_t>(N))->FindField("name");
            if (Name && Name->IsString())
            {
                bBust[N] = IsBust(Name->StringValue);
                bAppendage[N] = IsAppendage(Name->StringValue);
            }
        }

        // The points of each part: twice the bone, plus 1 for loose cloth.
        std::vector<std::vector<FNpcifyVec3>> Parts(Out->Bones.size() * 2);
        std::array<std::vector<FHandPoint>, 2> HandPoints;
        // The parts of a mesh can share their vertices.
        std::set<int64_t> SeatParts;
        const std::vector<std::pair<int, int64_t>> Mouths = MouthMorphs(Glb, bVrm0);
        FNpcifyVec3 MouthSum;
        int MouthCount = 0;
        for (const int Node : Glb.SceneOrder())
        {
            const FJsonValue& Entry = *Glb.Item("nodes", Node);
            const FJsonValue* Mesh = Glb.Item("meshes", FNpcifyGlb::Integer(Entry, "mesh"));
            const FJsonValue* Skin = Glb.Item("skins", FNpcifyGlb::Integer(Entry, "skin"));
            if (!Mesh || !Skin)
            {
                continue;
            }
            for (const FJsonValue& Primitive : FNpcifyGlb::Array(*Mesh, "primitives"))
            {
                FSkinned Part;
                if (!ReadSkinned(Glb, Primitive, *Skin, Part))
                {
                    continue;
                }
                const size_t Count = Part.Rest.size();
                const bool bSeat = SeatParts.insert(FNpcifyGlb::Integer(*Primitive.FindField("attributes"), "POSITION")).second;
                for (size_t V = 0; bSeat && V < Count; V += SeatStep)
                {
                    if ((Part.Rest[V] - Out->Rest[static_cast<size_t>(Hips)]).Length() > SeatReach)
                    {
                        continue;
                    }
                    FSeatPoint Point{Part.Rest[V], {}, {}};
                    for (size_t K = 0; K < 4; ++K)
                    {
                        Point.Bones[K] = std::max(Attach[static_cast<size_t>(Part.Joints[V * 4 + K])], 0);
                        Point.Weights[K] = Part.Weights[V * 4 + K];
                    }
                    Out->Seat.push_back(Point);
                }
                std::vector<int> Keys(Count, -1);
                for (size_t V = 0; V < Count; ++V)
                {
                    int Best = -1;
                    float BestWeight = -1.0f;
                    double ArmWeight = 0.0;
                    for (size_t K = 0; K < 4; ++K)
                    {
                        const int Joint = Part.Joints[V * 4 + K];
                        const float Weight = Part.Weights[V * 4 + K];
                        if (Weight > BestWeight)
                        {
                            BestWeight = Weight;
                            Best = Joint;
                        }
                        const int Bone = Weight > 0.0f ? Attach[static_cast<size_t>(Joint)] : -1;
                        if (Bone >= 0 && bArm[static_cast<size_t>(Bone)])
                        {
                            ArmWeight += Weight;
                        }
                    }
                    const size_t B = static_cast<size_t>(Best);
                    const int Bone = Attach[B];
                    if (Bone < 0)
                    {
                        continue;
                    }
                    const int Side = HandSide[static_cast<size_t>(Bone)];
                    if (Side >= 0)
                    {
                        // The skin of the hand: not a cuff on its own bones, not a sleeve.
                        const auto& Lines = Segments[static_cast<size_t>(Side)];
                        if (BoneOfNode[B] == Bone && std::any_of(Lines.begin(), Lines.end(), [&](const FSegment& Line) {
                                return DistanceToSegment(Part.Rest[V], Line) <= HandSkinDistance;
                            }))
                        {
                            HandPoints[static_cast<size_t>(Side)].push_back({Bone, Part.Rest[V]});
                        }
                        continue;
                    }
                    if (ArmWeight > ArmWeightLimit)
                    {
                        // A sleeve moves in with the arm: no part of the outline.
                        continue;
                    }
                    const bool bBody = BoneOfNode[B] == Bone || bBust[B];
                    if (!bBody && bAppendage[B])
                    {
                        continue;
                    }
                    Keys[V] = Bone * 2 + (bBody ? 0 : 1);
                    Parts[static_cast<size_t>(Keys[V])].push_back(Part.Rest[V]);
                }

                // A large triangle spans bins that hold no vertex of it: sample inside it.
                std::vector<float> Index;
                int PerIndex = 0;
                const int64_t IndexAccessor = FNpcifyGlb::Integer(Primitive, "indices");
                const bool bIndexed = IndexAccessor >= 0;
                if (bIndexed && !Glb.ReadAccessor(IndexAccessor, Index, PerIndex))
                {
                    Index.clear();
                }
                const size_t Corners = FNpcifyGlb::Integer(Primitive, "mode", 4) != 4 ? 0 : (bIndexed ? Index.size() : Count);
                for (size_t T = 0; T + 2 < Corners; T += 3)
                {
                    size_t C[3];
                    bool bInside = true;
                    for (size_t K = 0; K < 3; ++K)
                    {
                        C[K] = bIndexed ? static_cast<size_t>(Index[T + K]) : T + K;
                        bInside = bInside && C[K] < Count;
                    }
                    if (!bInside || Keys[C[0]] < 0 || Keys[C[0]] != Keys[C[1]] || Keys[C[0]] != Keys[C[2]])
                    {
                        continue;
                    }
                    const FNpcifyVec3& P0 = Part.Rest[C[0]];
                    const FNpcifyVec3& P1 = Part.Rest[C[1]];
                    const FNpcifyVec3& P2 = Part.Rest[C[2]];
                    if (std::max({(P0 - P1).Length(), (P1 - P2).Length(), (P2 - P0).Length()}) < TriangleSampleEdge)
                    {
                        continue;
                    }
                    auto& Points = Parts[static_cast<size_t>(Keys[C[0]])];
                    Points.push_back((P0 + P1 + P2) * (1.0 / 3.0));
                    Points.push_back((P0 + P1) * 0.5);
                    Points.push_back((P1 + P2) * 0.5);
                    Points.push_back((P2 + P0) * 0.5);
                }

                // The middle of what the open mouth moves.
                for (const auto& Morph : Mouths)
                {
                    const auto& Targets = FNpcifyGlb::Array(Primitive, "targets");
                    if (Morph.first != Node || Morph.second < 0 || static_cast<size_t>(Morph.second) >= Targets.size())
                    {
                        continue;
                    }
                    std::vector<float> Moves;
                    int PerMove = 0;
                    if (!Glb.ReadAccessor(FNpcifyGlb::Integer(Targets[static_cast<size_t>(Morph.second)], "POSITION"), Moves, PerMove) ||
                        PerMove != 3)
                    {
                        continue;
                    }
                    for (size_t V = 0; V < std::min(Count, Moves.size() / 3); ++V)
                    {
                        if (FNpcifyVec3(Moves[V * 3], Moves[V * 3 + 1], Moves[V * 3 + 2]).Length() > 0.002)
                        {
                            MouthSum = MouthSum + Part.Rest[V];
                            ++MouthCount;
                        }
                    }
                }
            }
        }
        if (MouthCount > 0)
        {
            Out->Mouth = MouthSum * (1.0 / MouthCount);
        }

        static const std::pair<const char*, const char*> Limbs[] = {
            {"leftUpperLeg", "leftLowerLeg"},
            {"rightUpperLeg", "rightLowerLeg"},
            {"leftLowerLeg", "leftFoot"},
            {"rightLowerLeg", "rightFoot"},
            {"leftShoulder", "leftUpperArm"},
            {"rightShoulder", "rightUpperArm"},
        };
        for (const bool bCloth : {false, true})
        {
            const auto Make = [&](const std::string& Bone, const std::optional<FNpcifyVec3>& Axis, FNpcifyRadialMap& Map)
            {
                const int Index = Out->Find(Bone);
                if (Index < 0 || !Axis ||
                    !FNpcifyRadialMap::Build(
                        Out->Rest[static_cast<size_t>(Index)], *Axis, Parts[static_cast<size_t>(Index * 2 + (bCloth ? 1 : 0))], Map))
                {
                    return false;
                }
                Map.Bone = Index;
                Map.bCloth = bCloth;
                return true;
            };
            std::vector<FNpcifyRadialMap> Torso;
            for (const char* Bone : {"hips", "spine", "chest", "upperChest"})
            {
                FNpcifyRadialMap Map;
                if (Make(Bone, FNpcifyVec3(0.0, 1.0, 0.0), Map))
                {
                    const std::string Name = Bone;
                    Map.bOpenBottom = bCloth;
                    Map.bOpenTop = bCloth && (Name == "chest" || Name == "upperChest");
                    Torso.push_back(std::move(Map));
                }
            }
            if (!bCloth && !Torso.empty())
            {
                Torso.front().bOpenBottom = true;
                Torso.back().bOpenTop = true;
            }
            std::map<std::string, FNpcifyRadialMap> Made;
            for (const auto& Limb : Limbs)
            {
                const auto From = RestOf(Limb.first);
                const auto To = RestOf(Limb.second);
                FNpcifyRadialMap Map;
                if (From && To && Make(Limb.first, *To - *From, Map))
                {
                    Made[Limb.first] = std::move(Map);
                }
            }
            std::move(Torso.begin(), Torso.end(), std::back_inserter(Out->Maps));
            for (const auto& Limb : Limbs)
            {
                const auto Found = Made.find(Limb.first);
                if (Found == Made.end())
                {
                    continue;
                }
                const bool bShoulder = std::string(Limb.first).find("Shoulder") != std::string::npos;
                Found->second.bOpenBottom = false;
                Found->second.bOpenTop = !bShoulder && (bCloth || !Made.count(Limb.second));
                Out->Maps.push_back(Found->second);
            }
        }
        if (Out->Maps.empty())
        {
            return nullptr;
        }

        for (int Side = 0; Side < 2; ++Side)
        {
            const auto& List = HandPoints[static_cast<size_t>(Side)];
            auto& Points = Out->Hands[static_cast<size_t>(Side)];
            const size_t Step = std::max<size_t>(1, List.size() / MaxHandPoints);
            for (size_t I = 0; I < List.size(); I += Step)
            {
                Points.push_back(List[I]);
            }
            const int Wrist = Out->Find(std::string(SideNames[Side]) + "Hand");
            Points.push_back({Wrist, Out->Rest[static_cast<size_t>(Wrist)]});
            for (const FHandPoint& Point : Points)
            {
                Out->HandLength[static_cast<size_t>(Side)] = std::max(
                    Out->HandLength[static_cast<size_t>(Side)],
                    (Point.Rest - Out->Rest[static_cast<size_t>(Wrist)]).Length());
            }
        }
        bool bFeet = false;
        const auto Foot = RestOf("leftFoot");
        const auto Toes = RestOf("leftToes");
        if (Foot && Toes)
        {
            const FNpcifyVec3 Step(Toes->X - Foot->X, 0.0, Toes->Z - Foot->Z);
            if (FNpcifyVec3::Dot(Step, Step) > 1e-6)
            {
                Out->Forward = Step.Normalized();
                bFeet = true;
            }
        }
        if (bVrm0 && (!bFeet || Out->Forward.Z < 0.0))
        {
            Out->Forward = bFeet ? Turned(Out->Forward) : Out->Forward;
            Out->bTurned = true;
            for (FNpcifyVec3& Place : Out->Rest)
            {
                Place = Turned(Place);
            }
            for (auto& Points : Out->Hands)
            {
                for (FHandPoint& Point : Points)
                {
                    Point.Rest = Turned(Point.Rest);
                }
            }
            for (FSeatPoint& Point : Out->Seat)
            {
                Point.Rest = Turned(Point.Rest);
            }
            for (FNpcifyRadialMap& Map : Out->Maps)
            {
                Map.Origin = Turned(Map.Origin);
                Map.Axis = Turned(Map.Axis);
                Map.Reference = Turned(Map.Reference);
                Map.Binormal = Turned(Map.Binormal);
            }
            if (Out->Mouth)
            {
                Out->Mouth = Turned(*Out->Mouth);
            }
        }
        return Out;
    }

    std::optional<double> FNpcifyHandBody::SeatContact(const std::vector<FNpcifyQuat>& Turns, const FNpcifyVec3& Hips) const
    {
        if (Turns.size() != Bones.size() || Bones.empty())
        {
            return std::nullopt;
        }
        std::vector<FNpcifyVec3> Places(Bones.size(), Hips);
        for (size_t I = 1; I < Bones.size(); ++I)
        {
            const size_t Up = static_cast<size_t>(std::max(Parent[I], 0));
            Places[I] = Places[Up] + Turns[Up].Rotate(Rest[I] - Rest[Up]);
        }
        std::optional<double> Lowest;
        for (const FSeatPoint& Point : Seat)
        {
            FNpcifyVec3 At;
            for (size_t K = 0; K < 4; ++K)
            {
                const size_t Bone = static_cast<size_t>(Point.Bones[K]);
                if (Point.Weights[K] > 0.0f)
                {
                    At = At + (Places[Bone] + Turns[Bone].Rotate(Point.Rest - Rest[Bone])) * Point.Weights[K];
                }
            }
            if (At.Y < Hips.Y && std::hypot(At.X - Hips.X, At.Z - Hips.Z) < SeatRadius)
            {
                Lowest = std::min(Lowest.value_or(At.Y), At.Y);
            }
        }
        return Lowest;
    }
}
