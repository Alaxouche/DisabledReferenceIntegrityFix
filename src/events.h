#pragma once

namespace DisabledReferenceIntegrityFix
{
	class CellFullyLoadedEventHandler
		: public RE::BSTEventSink<RE::TESCellFullyLoadedEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(
			const RE::TESCellFullyLoadedEvent*           a_event,
			RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*) override;

		static CellFullyLoadedEventHandler* GetSingleton();
	};

	// Logs generated patches (Synthesis, Z-Floor). They overlap this plugin but
	// are not equivalent to it.
	void LogOverlappingPatches();

	void MessageHandler(SKSE::MessagingInterface::Message* a_message);
}
