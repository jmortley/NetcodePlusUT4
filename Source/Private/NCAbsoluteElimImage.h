#pragma once

#include "NetcodePlus.h"

class UTexture2D;

// Stack-local to one source PNG. Each variant gets its own transient texture.
class FNCAbsoluteElimImage
{
public:
	enum class EVariant : uint8 { Original, BlueTeam, Dead, Totals };

	explicit FNCAbsoluteElimImage(const TCHAR* RelativePath, bool bLogFailure = false);
	UTexture2D* CreateTexture(EVariant Variant = EVariant::Original) const;

private:
	int32 Width = 0;
	int32 Height = 0;
	TArray<uint8> SourcePixels;
};
