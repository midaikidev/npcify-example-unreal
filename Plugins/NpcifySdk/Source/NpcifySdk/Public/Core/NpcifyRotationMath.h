#pragma once

#include "Core/NpcifyLiveMotion.h"

#include <algorithm>
#include <cmath>

namespace Npcify
{
    /** Rotations as three.js calculates them, so that a rule of the web gives the same numbers here. */
    struct FNpcifyRotationMath
    {
        static constexpr double Pi = 3.14159265358979323846;

        static FNpcifyQuat FromAxisAngle(const FNpcifyVec3& Axis, double Angle)
        {
            const double S = std::sin(Angle / 2.0);
            return {Axis.X * S, Axis.Y * S, Axis.Z * S, std::cos(Angle / 2.0)};
        }

        /** The smallest rotation from the unit vector From to the unit vector To. */
        static FNpcifyQuat FromUnitVectors(const FNpcifyVec3& From, const FNpcifyVec3& To)
        {
            const double R = FNpcifyVec3::Dot(From, To) + 1.0;
            if (R < 1e-8)
            {
                const FNpcifyQuat Half = std::fabs(From.X) > std::fabs(From.Z)
                    ? FNpcifyQuat(-From.Y, From.X, 0.0, 0.0)
                    : FNpcifyQuat(0.0, -From.Z, From.Y, 0.0);
                return Half.Normalized();
            }
            const FNpcifyVec3 C = FNpcifyVec3::Cross(From, To);
            return FNpcifyQuat(C.X, C.Y, C.Z, R).Normalized();
        }

        /** The smallest rotation from the direction of From to the direction of To. */
        static FNpcifyQuat Between(const FNpcifyVec3& From, const FNpcifyVec3& To)
        {
            return FromUnitVectors(From.Normalized(), To.Normalized());
        }

        /** The axis times the angle, on the shorter way. */
        static FNpcifyVec3 ToVector(const FNpcifyQuat& Q)
        {
            const double Sign = Q.W < 0.0 ? -1.0 : 1.0;
            const double SinHalf = std::sqrt(Q.X * Q.X + Q.Y * Q.Y + Q.Z * Q.Z);
            const double Scale = SinHalf < 1e-9 ? 2.0 : 2.0 * std::atan2(SinHalf, Q.W * Sign) / SinHalf;
            return FNpcifyVec3(Q.X, Q.Y, Q.Z) * (Sign * Scale);
        }

        static FNpcifyQuat FromVector(const FNpcifyVec3& V)
        {
            const double Angle = V.Length();
            if (Angle < 1e-9)
            {
                return FNpcifyQuat(V.X / 2.0, V.Y / 2.0, V.Z / 2.0, 1.0).Normalized();
            }
            return FromAxisAngle(V * (1.0 / Angle), Angle);
        }
    };
}
