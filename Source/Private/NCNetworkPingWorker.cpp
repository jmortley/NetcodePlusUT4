#include "NCNetworkPingWorker.h"

#if PLATFORM_WINDOWS && !UE_SERVER && !WITH_EDITOR
#include "HAL/Runnable.h"
#include "HAL/RunnableThread.h"
#include "HAL/ThreadSafeCounter.h"
#include "HAL/Event.h"
#include "WindowsHWrapper.h"
#include "AllowWindowsPlatformTypes.h"
#include "WinSock2.h"
#include "iphlpapi.h"
#include "IcmpAPI.h"
#include "HideWindowsPlatformTypes.h"

namespace NCNetworkPingWorker
{
	// FIcmp creates a thread per echo. This version of UE waits and sleeps
	// while naming that thread, so create one worker at module startup instead.
	static const int32 Waiting = -2;
	struct FWorker final : FRunnable
	{
		FEvent* Wake = nullptr;
		FRunnableThread* Thread = nullptr;
		bool bBusy = false; // game thread only
		FThreadSafeCounter Address, Result, Stopping;

		static int32 Echo(HANDLE Handle, uint32 IP)
		{
#if PLATFORM_64BITS
			using FReply = ICMP_ECHO_REPLY32;
#else
			using FReply = ICMP_ECHO_REPLY;
#endif
			uint8 Payload[32] = {};
			alignas(16) uint8 Buffer[1024] = {};
			const DWORD Count = IcmpSendEcho(Handle, IP, Payload, sizeof(Payload),
				nullptr, Buffer, sizeof(Buffer), 1000);
			const FReply* Replies = reinterpret_cast<const FReply*>(Buffer);
			for (DWORD I = 0; I < Count && I < sizeof(Buffer) / sizeof(FReply); ++I)
			{
				const FReply& R = Replies[I];
				if (R.Address == IP && R.Status == IP_SUCCESS && R.RoundTripTime <= 1000)
					return static_cast<int32>(R.RoundTripTime);
			}
			return INDEX_NONE;
		}

		uint32 Run() override
		{
			HANDLE Handle = INVALID_HANDLE_VALUE;
			while (Wake->Wait() && !Stopping.GetValue())
			{
				if (Handle == INVALID_HANDLE_VALUE) Handle = IcmpCreateFile();
				const uint32 IP = htonl(static_cast<uint32>(Address.GetValue()));
				Result.Set(Handle == INVALID_HANDLE_VALUE ? INDEX_NONE : Echo(Handle, IP));
			}
			if (Handle != INVALID_HANDLE_VALUE) IcmpCloseHandle(Handle);
			return 0;
		}
	};

	static FWorker* Worker = nullptr;

	void Startup()
	{
		if (Worker || !FPlatformProcess::SupportsMultithreading()) return;
		Worker = new FWorker;
		Worker->Wake = FPlatformProcess::GetSynchEventFromPool(false);
		if (Worker->Wake)
			Worker->Thread = FRunnableThread::Create(Worker, TEXT("NCPScoreboardPing"));
		if (!Worker->Thread) Shutdown(); // Keep using Packet RTT.
	}

	void Shutdown()
	{
		if (!Worker) return;
		if (Worker->Thread)
		{
			// The only join. An in-flight echo has a one-second timeout.
			Worker->Stopping.Set(1);
			Worker->Wake->Trigger();
			Worker->Thread->WaitForCompletion();
			delete Worker->Thread;
		}
		if (Worker->Wake) FPlatformProcess::ReturnSynchEventToPool(Worker->Wake);
		delete Worker;
		Worker = nullptr;
	}

	bool Submit(uint32 HostAddress)
	{
		if (!Worker || Worker->bBusy) return false;
		Worker->bBusy = true;
		Worker->Result.Set(Waiting);
		Worker->Address.Set(static_cast<int32>(HostAddress));
		Worker->Wake->Trigger();
		return true;
	}

	bool Consume(int32& Millis)
	{
		if (!Worker || !Worker->bBusy) return false;
		Millis = Worker->Result.GetValue();
		if (Millis == Waiting) return false;
		Worker->bBusy = false;
		return true;
	}
}
#endif
