#include "pch.h"
#include "events.h"
#include "patcher.h"
#include "config.h"
#include "logger.h"
#include "rules.h"

using namespace DisabledReferenceIntegrityFix::Config;

namespace DisabledReferenceIntegrityFix
{
	namespace
	{
		// Runs as an SKSE task: main thread, no engine lock held. The cell can have
		// been unloaded since the event, or its memory freed, hence the lookup by ID.
		// A cell that loads again sends the event again, so skipping it loses nothing.
		void FixCellAfterLoad(RE::FormID a_cellID)
		{
			auto* cell = RE::TESForm::LookupByID<RE::TESObjectCELL>(a_cellID);
			const auto* loaded = cell ? cell->GetRuntimeData().loadedData : nullptr;
			if (!loaded || !loaded->refsFullyLoaded) {
				if (ENABLE_LOGGING)
					logger::debug("[cell] 0x{:08X} unloaded before its pass, skipped", a_cellID);
				return;
			}

			const auto fixes = FixCell(cell, AUTO_FIX_ON_CELL_LOAD);
			const auto refs  = fixes.Refs();
			if (refs > 0) {
				g_hook_stats.fallback_event_cells_fixed.fetch_add(1, std::memory_order_relaxed);
				g_hook_stats.fallback_event_refs_fixed.fetch_add(refs, std::memory_order_relaxed);
			}
			if (fixes.navmeshVertices > 0) {
				g_hook_stats.fallback_event_navmesh_cells_fixed.fetch_add(1, std::memory_order_relaxed);
				g_hook_stats.fallback_event_navmesh_vertices_fixed.fetch_add(fixes.navmeshVertices, std::memory_order_relaxed);
			}
			if (fixes.Total() > 0) FlushLog();
		}
	}

	// The engine sends this event from a job thread and holds the event source's lock
	// during the call. Disable() and the enable-parent work take other engine locks,
	// which another job thread can hold while it waits for this one: doing the work
	// here deadlocks loading. Only the cell's ID leaves this function.
	RE::BSEventNotifyControl CellFullyLoadedEventHandler::ProcessEvent(
		const RE::TESCellFullyLoadedEvent*           a_event,
		RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*)
	{
		if (!a_event || !a_event->cell) return RE::BSEventNotifyControl::kContinue;

		SKSE::GetTaskInterface()->AddTask([cellID = a_event->cell->GetFormID()] { FixCellAfterLoad(cellID); });

		return RE::BSEventNotifyControl::kContinue;
	}

	CellFullyLoadedEventHandler* CellFullyLoadedEventHandler::GetSingleton()
	{
		static CellFullyLoadedEventHandler singleton;
		return &singleton;
	}

	namespace
	{
		void InspectLoadedFile(const RE::TESFile* a_file)
		{
			if (!a_file) return;
			const auto name = a_file->GetFilename();
			if (!Rules::IsGeneratedPatch(name)) return;

			logger::info("[compat] '{}' is a generated patch: its overrides are not treated as a mod hiding objects. "
			             "If it contains a Z-Floor patch, that overlaps this plugin without being equivalent.", name);
		}
	}

	void LogOverlappingPatches()
	{
		if (!ENABLE_LOGGING) return;
		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) return;

		const auto* mods = dh->GetLoadedMods();
		const auto  modCount = dh->GetLoadedModCount();
		for (std::uint32_t i = 0; mods && i < modCount; ++i)
			InspectLoadedFile(mods[i]);

		const auto* lightMods = dh->GetLoadedLightMods();
		const auto  lightCount = dh->GetLoadedLightModCount();
		for (std::uint32_t i = 0; lightMods && i < lightCount; ++i)
			InspectLoadedFile(lightMods[i]);
	}

	void MessageHandler(SKSE::MessagingInterface::Message* a_message)
	{
		if (!a_message) {
			logger::error("[Disabled Reference Integrity Fix] Null SKSE message");
			return;
		}

		switch (a_message->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			if (ENABLE_LOGGING)
				logger::info("[Disabled Reference Integrity Fix] Data loaded | refs:{} navmesh:{} early3D:{} cellLoad:{} int:{} ext:{} deleted:{} z:{:.0f}",
					FIX_REFERENCES?"on":"off", FIX_NAVMESHES?"on":"off",
					EARLY_FIX_ON_LOAD3D?"on":"off",
					AUTO_FIX_ON_CELL_LOAD?"on":"off",
					PATCH_INTERIOR?"on":"off", PATCH_EXTERIOR?"on":"off",
					INCLUDE_DELETED?"on":"off", Z_FLOOR);

			LogHookInstrumentation("data-loaded");

			LogExclusions();
			LogOverlappingPatches();

			if ((AUTO_FIX_ON_CELL_LOAD && FIX_REFERENCES) || FIX_NAVMESHES) {
				auto* src = RE::ScriptEventSourceHolder::GetSingleton();
				if (src) {
					src->AddEventSink(CellFullyLoadedEventHandler::GetSingleton());
					if (ENABLE_LOGGING)
						logger::info("[Disabled Reference Integrity Fix] Cell-load sink registered (refs:{} navmesh:{})",
							AUTO_FIX_ON_CELL_LOAD ? "on" : "off",
							FIX_NAVMESHES ? "on" : "off");
				} else {
					logger::error("[Disabled Reference Integrity Fix] ScriptEventSourceHolder unavailable, event-driven fixes disabled");
				}
			}

			// No cell is loaded at the main menu, so there is nothing to scan here.
			// With the hooks off, the save-load / new-game scan and the cell-load
			// pass do all of the work.
			if (!EARLY_FIX_ON_LOAD3D && ENABLE_LOGGING) {
				logger::info("[Disabled Reference Integrity Fix] Early hooks disabled: fixes run on save load and cell load only");
				logger::info("[Disabled Reference Integrity Fix] Without the hooks, plugin-level 'initially disabled' state is unknown, so the init-disabled rule is skipped, deleted references are left alone, and only statics and trees are fixed below the floor");
			}
			break;

		case SKSE::MessagingInterface::kPostLoadGame:
			if (ENABLE_LOGGING) logger::info("[Disabled Reference Integrity Fix] Save loaded, scanning...");
			FixAllLoadedCells();
			LogHookInstrumentation("post-load-game");
			break;

		case SKSE::MessagingInterface::kNewGame:
			if (ENABLE_LOGGING) logger::info("[Disabled Reference Integrity Fix] New game, scanning...");
			FixAllLoadedCells();
			LogHookInstrumentation("new-game");
			break;

		default:
			if (VERBOSE_LOGGING && ENABLE_LOGGING)
				logger::trace("[Disabled Reference Integrity Fix] SKSE msg type={}", a_message->type);
			return;
		}

		FlushLog();
	}
}
