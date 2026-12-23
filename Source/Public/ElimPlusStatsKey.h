#pragma once

#include "CoreMinimal.h"
#include "GameFramework/OnlineReplStructs.h"

// Cache only the string used for the lookup. Stats entries can move on replication.
class FElimPlusStatsKey
{
public:
	const FString& Resolve(const FUniqueNetIdRepl& Id, const FString& PlayerName)
	{
		if (Id.IsValid())
		{
			// The immutable ID may arrive late or be replaced by another valid ID.
			if (OnlineId.Get() != Id.GetUniqueNetId().Get())
			{
				OnlineId = Id.GetUniqueNetId();
				BotName.Reset();
				Key = Id.ToString();
			}
		}
		else if (OnlineId.IsValid() || Key.IsEmpty() || !BotName.Equals(PlayerName, ESearchCase::CaseSensitive))
		{
			OnlineId.Reset();
			BotName = PlayerName;
			Key = FString::Printf(TEXT("BOT:%s"), *PlayerName);
		}
		return Key;
	}

private:
	TSharedPtr<const FUniqueNetId> OnlineId;
	FString BotName;
	FString Key;
};
