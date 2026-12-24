// Included by NCPlusHUDLayout.cpp on Windows game clients only.
// The HUD owns the peer and sample history. No UObject crosses threads.
namespace NCNetworkPing
{
	struct FProbe
	{
		TWeakObjectPtr<UNetConnection> Peer;
		uint32 Address = 0;
		double NextSend = 0.0;
		double LastSuccess = 0.0;
		bool bPending = false;
		double Sent = 0.0;
		int32 Samples[5] = {};
		int32 Count = 0;
		int32 Next = 0;
		int32 Median = INDEX_NONE;

		void ForgetSamples()
		{
			Count = Next = 0;
			Median = INDEX_NONE;
		}

		void Add(int32 Millis, double Now)
		{
			// A long pause or a blocked endpoint must not revive old samples.
			if (Now - LastSuccess > 5.0) ForgetSamples();
			LastSuccess = Now;
			Samples[Next] = Millis;
			Next = (Next + 1) % 5;
			if (Count < 5) ++Count;
			int32 Sorted[5];
			for (int32 I = 0; I < Count; ++I)
			{
				int32 J = I;
				while (J > 0 && Sorted[J - 1] > Samples[I])
				{
					Sorted[J] = Sorted[J - 1];
					--J;
				}
				Sorted[J] = Samples[I];
			}
			Median = (Sorted[(Count - 1) / 2] + Sorted[Count / 2] + 1) / 2;
		}
	};

	static FProbe Probe;

	static int32 Poll(UNetConnection* Connection)
	{
		// UIpConnection returns the peer's IPv4 address in host byte order.
		// Never take a destination from chat, a server name or a travel URL.
		const uint32 IP = static_cast<uint32>(Connection->GetAddrAsInt());
		if (Probe.Peer.Get() != Connection || Probe.Address != IP)
		{
			Probe = FProbe();
			Probe.Peer = Connection;
			Probe.Address = IP;
		}
		const double Now = FPlatformTime::Seconds();
		// Drain any in-flight echo from the previous connection, even when
		// reconnecting to the same IP. Only the submitting probe has bPending.
		int32 Millis;
		if (NCNetworkPingWorker::Consume(Millis) && Probe.bPending)
		{
			Probe.bPending = false;
			if (Now - Probe.Sent <= 2.0 && Millis >= 0 && Millis <= 1000)
				Probe.Add(Millis, Now);
		}
		if ((IP >> 24) == 0 || (IP >> 24) >= 224) return INDEX_NONE;
		if (Probe.Count && Now - Probe.LastSuccess > 5.0) Probe.ForgetSamples();
		if (!Probe.bPending && Now >= Probe.NextSend)
		{
			Probe.bPending = NCNetworkPingWorker::Submit(IP);
			Probe.Sent = Now;
			Probe.NextSend = Now + 2.0;
		}
		return Probe.Median;
	}
}
