#include "NCAbsoluteElimImage.h"

#if !UE_SERVER
#include "NCPlusHUDLayout.h"
#include "Engine/Texture2D.h"
#include "Interfaces/IImageWrapper.h"
#include "Interfaces/IImageWrapperModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#endif

FNCAbsoluteElimImage::FNCAbsoluteElimImage(const TCHAR* RelativePath, bool bLogFailure)
{
#if !UE_SERVER
	const FString FilePath = FPaths::Combine(*FNCPlusHUDLayout::PluginResourcesDir(),
		TEXT("AbsoluteElimHUD"), RelativePath);
	TArray<uint8> CompressedData;
	if (!FFileHelper::LoadFileToArray(CompressedData, *FilePath) || CompressedData.Num() == 0)
	{
		if (bLogFailure)
		{
			UE_LOG(LogTemp, Warning, TEXT("[AbsoluteElimScoreboard] Missing resource: %s"), *FilePath);
		}
		return;
	}

	IImageWrapperModule& ImageWrapperModule =
		FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName("ImageWrapper"));
	IImageWrapperPtr ImageWrapper = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
	const TArray<uint8>* RawData = nullptr;
	if (!ImageWrapper.IsValid()
		|| !ImageWrapper->SetCompressed(CompressedData.GetData(), CompressedData.Num())
		|| !ImageWrapper->GetRaw(ERGBFormat::BGRA, 8, RawData) || !RawData)
	{
		if (bLogFailure)
		{
			UE_LOG(LogTemp, Warning, TEXT("[AbsoluteElimScoreboard] Could not decode: %s"), *FilePath);
		}
		return;
	}

	Width = ImageWrapper->GetWidth();
	Height = ImageWrapper->GetHeight();
	if (Width > 0 && Height > 0 && RawData->Num() % 4 == 0
		&& int64(Width) * Height == RawData->Num() / 4)
	{
		// The wrapper owns RawData. Retain only the decoded source until the last variant.
		SourcePixels = *RawData;
	}
#endif
}

UTexture2D* FNCAbsoluteElimImage::CreateTexture(EVariant Variant) const
{
#if !UE_SERVER
	if (SourcePixels.Num() == 0)
	{
		return nullptr;
	}
	UTexture2D* Texture = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
	if (!Texture || !Texture->PlatformData || Texture->PlatformData->Mips.Num() == 0)
	{
		return nullptr;
	}

	Texture->SRGB = true;
	Texture->NeverStream = true;
	FTexture2DMipMap& Mip = Texture->PlatformData->Mips[0];
	uint8* Pixels = static_cast<uint8*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
	FMemory::Memcpy(Pixels, SourcePixels.GetData(), SourcePixels.Num());
	// Transform the destination only. Every style starts from the same BGRA and alpha.
	if (Variant == EVariant::BlueTeam)
	{
		for (int32 Pixel = 0; Pixel < SourcePixels.Num(); Pixel += 4)
		{
			Swap(Pixels[Pixel], Pixels[Pixel + 2]);
		}
	}
	else if (Variant == EVariant::Dead || Variant == EVariant::Totals)
	{
		const float Saturation = Variant == EVariant::Dead ? 0.8f : 0.12f;
		const float Multiply = Variant == EVariant::Dead ? 0.5f : 0.65f;
		for (int32 Pixel = 0; Pixel < SourcePixels.Num(); Pixel += 4)
		{
			const float B = float(Pixels[Pixel]);
			const float G = float(Pixels[Pixel + 1]);
			const float R = float(Pixels[Pixel + 2]);
			const float Luma = 0.0722f * B + 0.7152f * G + 0.2126f * R;
			Pixels[Pixel] = uint8(FMath::Clamp(FMath::RoundToInt((Luma + (B - Luma) * Saturation) * Multiply), 0, 255));
			Pixels[Pixel + 1] = uint8(FMath::Clamp(FMath::RoundToInt((Luma + (G - Luma) * Saturation) * Multiply), 0, 255));
			Pixels[Pixel + 2] = uint8(FMath::Clamp(FMath::RoundToInt((Luma + (R - Luma) * Saturation) * Multiply), 0, 255));
		}
	}
	Mip.BulkData.Unlock();
	Texture->UpdateResource();
	Texture->AddToRoot();
	return Texture;
#else
	return nullptr;
#endif
}
