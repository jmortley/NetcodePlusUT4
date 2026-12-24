#pragma once

#include "CoreMinimal.h"

#if PLATFORM_WINDOWS && !UE_SERVER && !WITH_EDITOR
namespace NCNetworkPingWorker
{
	// Game thread only. One request at a time, including across level travel.
	void Startup();
	void Shutdown();
	bool Submit(uint32 HostAddress);
	bool Consume(int32& Millis); // true when complete, INDEX_NONE on failure
}
#endif
