// A read-only preview of the same free-flight segments that ProjectileMovement
// will sweep on catch-up. Do not advance the actor during target selection.
namespace NCProjectileArc
{
    struct FContact
    {
        AUTCharacter* Target = nullptr;
        float Order = BIG_NUMBER;
        FVector Center = FVector::ZeroVector;
        FVector Velocity = FVector::ZeroVector;
        FVector Normal = FVector::ZeroVector;
    };

    struct FPath
    {
        TArray<FVector, TInlineAllocator<10>> Points;
        TArray<FVector, TInlineAllocator<10>> Velocities;

        void Preview(const UProjectileMovementComponent* Motion, FVector Position, float Remaining)
        {
            FVector Velocity = Motion->Velocity; // Spawn already added TossZ.
            Points.Add(Position);
            Velocities.Add(Velocity);
            for (int32 Iteration = 1; Remaining >= 1.e-6f && Iteration <= Motion->MaxSimulationIterations; ++Iteration)
            {
                const float Dt = Motion->ShouldUseSubStepping()
                    ? Motion->GetSimulationTimeStep(Remaining, Iteration) : Remaining;
                const FVector Next = Motion->ComputeVelocity(Velocity, Dt);
                Position += Velocity * Dt + (Next - Velocity) * (0.5f * Dt);
                Points.Add(Position);
                Velocities.Add(Next);
                Velocity = Next;
                Remaining -= Dt;
            }
        }

        // Order by first shell-centre contact, not closest approach. The
        // distance to a capsule axis is convex along a straight segment.
        void Consider(AUTCharacter* Pawn, const FVector& Bottom, const FVector& Top,
            float Radius, FContact& Best) const
        {
            const float R2 = Radius * Radius;
            for (int32 i = 1; i < Points.Num() && float(i - 1) < Best.Order; ++i)
            {
                const FVector& A = Points[i - 1];
                const FVector& B = Points[i];
                FVector OnPath, OnAxis;
                FMath::SegmentDistToSegmentSafe(A, B, Bottom, Top, OnPath, OnAxis);
                if (FVector::DistSquared(OnPath, OnAxis) > R2) continue;
                const FVector D = B - A;
                float Hi = 0.f;
                if (FVector::DistSquared(A, FMath::ClosestPointOnSegment(A, Bottom, Top)) > R2)
                {
                    Hi = FMath::Clamp(((OnPath - A) | D) / FMath::Max(D.SizeSquared(), SMALL_NUMBER), 0.f, 1.f);
                    float Lo = 0.f;
                    for (int32 k = 0; k < 14; ++k)
                    {
                        const float Mid = (Lo + Hi) * .5f;
                        const FVector P = A + D * Mid;
                        if (FVector::DistSquared(P, FMath::ClosestPointOnSegment(P, Bottom, Top)) > R2)
                            Lo = Mid;
                        else Hi = Mid;
                    }
                }
                const float Order = float(i - 1) + Hi;
                if (Order < Best.Order)
                {
                    Best.Target = Pawn;
                    Best.Order = Order;
                    Best.Center = A + D * Hi;
                    Best.Velocity = Velocities[i-1] + (Velocities[i] - Velocities[i-1]) * Hi;
                    Best.Normal = (Best.Center - FMath::ClosestPointOnSegment(Best.Center, Bottom, Top)).GetSafeNormal();
                    if (Best.Normal.IsNearlyZero()) Best.Normal = -D.GetSafeNormal();
                }
                return;
            }
        }

        // Only pay a manual rewind hit on clear flight. A blocking wall or
        // another earlier live blocker belongs to normal swept physics.
        bool Clear(AUTProjectile* Shell, AUTCharacter* Shooter, const FContact& Hit) const
        {
            const USphereComponent* Shape = Shell->CollisionComp;
            if (!Shape || !Hit.Target || Points.Num() < 2) return false;
            FCollisionQueryParams Params(TEXT("NCFlakArc"), Shape->bTraceComplexOnMove, Shell);
            FCollisionResponseParams Response;
            Shape->InitSweepCollisionParams(Params, Response);
            Params.AddIgnoredActor(Shooter);
            Params.AddIgnoredActor(Hit.Target);
            const FCollisionShape Size = Shape->GetCollisionShape();
            for (int32 i = 1; i < Points.Num(); ++i)
            {
                const bool Last = Hit.Order <= float(i);
                const FVector& End = Last ? Hit.Center : Points[i];
                if (Shell->GetWorld()->SweepTestByChannel(Points[i-1], End, FQuat::Identity,
                    Shape->GetCollisionObjectType(), Size, Params, Response)) return false;
                if (Last) return true;
            }
            return false;
        }
    };
}
