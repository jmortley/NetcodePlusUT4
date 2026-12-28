// Client-only ElimPlus markers. A sweep samples each surviving pawn once,
// then leaves a fading signal at its last position instead of tracking forever.
#pragma once

#include "Components/CapsuleComponent.h"
#include "GameFramework/PlayerStart.h"

struct FElimPlusOvertimeScan
{
	struct FMarker
	{
		TWeakObjectPtr<AUTCharacter> Pawn;
		uint8 Team = 255;
		int32 LastSweep = INDEX_NONE;
		float RevealedAt = 0.f;
		FVector Position = FVector::ZeroVector;
	};

	TWeakObjectPtr<AUTGameState> Round;
	TArray<FMarker> Players;
	TArray<FCanvasUVTri> Triangles;
	FVector Origin = FVector::ZeroVector;
	float FirstSweep = 0.f;

	void Reset()
	{
		Round.Reset();
		Players.Reset();
		FirstSweep = 0.f;
	}

	static bool IsLive(AUTCharacter* Pawn, uint8 Team)
	{
		AUTPlayerState* PS = Pawn ? Cast<AUTPlayerState>(Pawn->PlayerState) : nullptr;
		return PS && !PS->bOnlySpectator && !PS->bIsInactive && PS->GetTeamNum() == Team
			&& !Pawn->IsDead() && Pawn->Health > 0 && !Pawn->IsPendingKillPending();
	}

	void Begin(AUTGameState* GS, float Now)
	{
		FirstSweep = Now + 2.f;
		Origin = FVector::ZeroVector;
		int32 Starts = 0;
		for (TActorIterator<APlayerStart> It(GS->GetWorld()); It; ++It)
		{
			Origin += It->GetActorLocation();
			++Starts;
		}
		if (Starts) Origin /= float(Starts);

		// Pin this round's pawn identities. Never discover replacement pawns while
		// the previous round's clock or match state is still in flight.
		for (APlayerState* Base : GS->PlayerArray)
		{
			AUTPlayerState* PS = Cast<AUTPlayerState>(Base);
			if (!PS || PS->bOnlySpectator || PS->bIsInactive || PS->GetTeamNum() > 1) continue;
			AUTCharacter* Pawn = PS->GetUTCharacter();
			if (!IsLive(Pawn, PS->GetTeamNum())) continue;
			FMarker& Marker = Players[Players.AddDefaulted()];
			Marker.Pawn = Pawn;
			Marker.Team = PS->GetTeamNum();
		}
	}

	static bool Reached(const AUTCharacter* Pawn, const FVector& Delta, float SweepAge)
	{
		// The expanding sphere touches the vertical capsule. At the end of
		// expansion also reveal anyone outside the beam on very large maps.
		const float Travel = 5.15f;
		if (SweepAge >= Travel) return true;
		float Radius, Half;
		Pawn->GetCapsuleComponent()->GetScaledCapsuleSize(Radius, Half);
		const float Z = FMath::Max(0.f, FMath::Abs(Delta.Z) - (Half - Radius));
		const float Reach = 300.f + 7500.f * (SweepAge / Travel) + Radius;
		return Delta.SizeSquared2D() + Z * Z <= Reach * Reach;
	}

	void Chevron(FVector2D Center, float Width, float Depth, float Thickness, FLinearColor Color)
	{
		const FVector2D Tip = Center + FVector2D(0.f, Depth * .5f);
		const FVector2D Top = Tip - FVector2D(0.f, Thickness);
		for (int32 Side : {-1, 1})
		{
			const FVector2D End = Tip + FVector2D(Side * Width * .5f, -Depth);
			const int32 Index = Triangles.AddDefaulted(2);
			FCanvasUVTri& A = Triangles[Index];
			A.V0_Color = A.V1_Color = A.V2_Color = Color;
			A.V0_UV = A.V1_UV = A.V2_UV = FVector2D::ZeroVector;
			A.V0_Pos = Tip;
			A.V1_Pos = Top;
			A.V2_Pos = End;
			FCanvasUVTri& B = Triangles[Index + 1];
			B = A;
			B.V1_Pos = End;
			B.V2_Pos = End + FVector2D(0.f, Thickness);
		}
	}

	void DrawArrow(UCanvas* Canvas, const FMarker& Marker, float Age, float Alpha)
	{
		const FVector Screen = Canvas->Project(Marker.Position + FVector(0.f, 0.f, 300.f));
		if (Screen.Z <= 0.f || Screen.X < 0.f || Screen.X > Canvas->ClipX
			|| Screen.Y < 0.f || Screen.Y > Canvas->ClipY) return;
		// Match the screen-space footprint of the Absolute marker, including its rim.
		const float Scale = Canvas->ClipY / 1080.f;
		const float Flash = FMath::Max(0.f, 1.f - Age * 3.f);
		const FVector2D Center(Screen.X, Screen.Y);
		const FLinearColor Team = Marker.Team == 0
			? FLinearColor(1.f, .055f, .025f) : FLinearColor(.035f, .33f, 1.f);
		FLinearColor Ink = FMath::Lerp(Team, FLinearColor::White, Flash * .35f);
		Ink.A = Alpha;
		Chevron(Center, 24.f * Scale, 9.5f * Scale, 5.5f * Scale, FLinearColor(0.f, 0.f, 0.f, Alpha * .85f));
		Chevron(Center, 22.f * Scale, 7.5f * Scale, 4.f * Scale, Ink);
	}

	int32 Update(AUTGameState* GS, int32 Seconds, AActor* Own, UCanvas* Canvas, bool bDebug)
	{
		// A zero on its own also occurs during startup, warmup and untimed
		// rounds. Require a positive clock on this same live round first.
		if (!GS || GS->GetMatchState() != MatchState::InProgress || Seconds < 0)
		{
			Reset();
			return 0;
		}
		if (Seconds > 0)
		{
			if (Round.Get() != GS || FirstSweep > 0.f)
			{
				Reset();
				Round = GS;
			}
			return 0;
		}
		if (Round.Get() != GS) return 0;
		const float Now = GS->GetWorld()->GetTimeSeconds();
		if (FirstSweep == 0.f)
		{
			const AElimPlusGame* Mode = GS->GetDefaultGameMode<AElimPlusGame>();
			if (!Mode || !Mode->bOvertimeEnabled)
			{
				Reset();
				return 0;
			}
			Begin(GS, Now);
			if (bDebug) UE_LOG(LogTemp, Warning, TEXT("[ElimBeacon] start t=%.3f players=%d origin=%s"),
				Now, Players.Num(), *Origin.ToString());
		}
		uint8 Teams = 0;
		for (int32 i = Players.Num() - 1; i >= 0; --i)
		{
			if (!IsLive(Players[i].Pawn.Get(), Players[i].Team))
				Players.RemoveAtSwap(i, 1, false);
			else
				Teams |= 1 << Players[i].Team;
		}
		if (Teams != 3)
		{
			Reset();
			return 0;
		}
		if (Now < FirstSweep) return 0;

		const float Elapsed = Now - FirstSweep;
		const int32 Sweep = FMath::FloorToInt(Elapsed / 7.f);
		const float SweepAge = Elapsed - 7.f * Sweep;
		const float Follow = 1.25f;
		const float Fade = 1.85f;
		int32 Active = 0;
		Triangles.Reset();
		for (FMarker& Marker : Players)
		{
			AUTCharacter* Pawn = Marker.Pawn.Get();
			if (Pawn == Own) continue;
			const FVector Position = Pawn->GetActorLocation();
			if (Marker.LastSweep != Sweep && Reached(Pawn, Position - Origin, SweepAge))
			{
				Marker.LastSweep = Sweep;
				Marker.RevealedAt = Now;
				Marker.Position = Position;
				if (bDebug) UE_LOG(LogTemp, Warning, TEXT("[ElimBeacon] reveal t=%.3f sweep=%d pawn=%s team=%d"),
					Now, Sweep, *Pawn->GetName(), Marker.Team);
			}
			if (Marker.LastSweep == INDEX_NONE) continue;
			const float Age = Now - Marker.RevealedAt;
			if (Age >= Follow + Fade) continue;
			if (Age < Follow) Marker.Position = Position;
			++Active;
			if (Canvas)
			{
				// Keep the detached marker bright early, then lose the last tint quickly.
				const float T = FMath::Max(0.f, Age - Follow) / Fade;
				DrawArrow(Canvas, Marker, Age, FMath::SmoothStep(0.f, 1.f, 1.f - T * T));
			}
		}
		if (Triangles.Num())
		{
			FCanvasTriangleItem Item(FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector,
				Canvas->DefaultTexture ? Canvas->DefaultTexture->Resource : GWhiteTexture);
			Item.TriangleList = MoveTemp(Triangles);
			Item.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Item);
			Triangles = MoveTemp(Item.TriangleList);
		}
		return Active;
	}
};
