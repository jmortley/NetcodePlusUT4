#pragma once

// Pure client presentation policy. These limits never extend a server rewind,
// certify a hit or relax the projectile match used for gameplay.
namespace NCShotPresentation
{
    inline bool FreshTime(float Age, double Elapsed, float Step, bool bDirectionOnly)
    {
        // One submitted frame only. A long render frame can supply the player's
        // direction, never old target poses or a historical muzzle.
        const float MaxAge = bDirectionOnly ? .100f : .025f;
        const double MaxElapsed = bDirectionOnly ? .100 : .050;
        const float Error = Age - Step;
        return Age > 0.f && Age <= MaxAge && Elapsed >= 0. && Elapsed <= MaxElapsed &&
            Step > 0.f && Error >= -.002f && Error <= .002f;
    }

    inline bool PossibleDuplicate(float Age, float Dot, float Phase, float Residual, float VelocityError)
    {
        // Substantially shorter than a Flak refire. Only a near-parallel,
        // same-phase shot can replace a rejected cosmetic prediction.
        return Age >= 0.f && Age <= .45f && Dot >= .999f &&
            Phase >= -.15f && Phase <= .15f && Residual >= 0.f && Residual <= 640.f &&
            VelocityError >= 0.f && VelocityError <= 200.f;
    }

    inline float CorrectionTime(float Distance)
    {
        // Limit the rate of a backward correction so a fast shell keeps
        // travelling forward. Large trajectory changes must snap to truth.
        return Distance > 1.f && Distance <= 160.f ?
            (Distance < 72.f ? .045f : Distance / 1600.f) : 0.f;
    }
}
