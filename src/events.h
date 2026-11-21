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

	// Logs plugins that already fix the same records ahead of time (Z-Floor
	// patches), since users regularly ask whether to keep both.
	void LogOverlappingPatches();

	void MessageHandler(SKSE::MessagingInterface::Message* a_message);
}
