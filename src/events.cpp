#include "pch.h"
#include "events.h"
#include "patcher.h"
#include "config.h"

using namespace DisabledReferenceIntegrityFix::Config;

namespace DisabledReferenceIntegrityFix
{
	RE::BSEventNotifyControl CellFullyLoadedEventHandler::ProcessEvent(
		const RE::TESCellFullyLoadedEvent*           a_event,
		RE::BSTEventSource<RE::TESCellFullyLoadedEvent>*)
	{
		if (!a_event) return RE::BSEventNotifyControl::kContinue;

		auto* cell = a_event->cell;
		if (!cell) return RE::BSEventNotifyControl::kContinue;

		g_processed_cells.erase(cell->GetFormID());

		if (AUTO_FIX_ON_CELL_LOAD) {
			const uint32_t fixed = FixCellReferences(cell);
			if (fixed > 0) {
				g_stats.fallback_event_cells_fixed++;
				g_stats.fallback_event_refs_fixed += fixed;
			}
		} else {
			const uint32_t navmeshFixed = FixCellNavmeshesOnly(cell);
			if (navmeshFixed > 0) {
				g_stats.fallback_event_cells_fixed++;
				g_stats.fallback_event_navmesh_cells_fixed++;
				g_stats.fallback_event_navmesh_vertices_fixed += navmeshFixed;
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	CellFullyLoadedEventHandler* CellFullyLoadedEventHandler::GetSingleton()
	{
		static CellFullyLoadedEventHandler singleton;
		return &singleton;
	}

	namespace
	{
		std::string ToLowerCopy(std::string_view a_text)
		{
			std::string out(a_text);
			for (auto& c : out)
				c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return out;
		}

		void InspectLoadedFile(const RE::TESFile* a_file)
		{
			if (!a_file) return;
			const auto name  = a_file->GetFilename();
			const auto lower = ToLowerCopy(name);

			if (lower.find("zfloor") != std::string::npos ||
				lower.find("z-floor") != std::string::npos ||
				lower.find("z floor") != std::string::npos) {
				logger::info("[compat] '{}' looks like a Z-Floor patch. It fixes the same records ahead of time; "
				             "running both is harmless, this plugin will simply find less to do.", name);
			} else if (lower == "synthesis.esp") {
				logger::info("[compat] Synthesis.esp is loaded. If your Synthesis run includes the Z-Floor patcher, "
				             "both fix the same records; running both is harmless.");
			}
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

			ResolvePluginFormExclusions();
			LogOverlappingPatches();

			if (AUTO_FIX_ON_CELL_LOAD || FIX_NAVMESHES) {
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
				logger::info("[Disabled Reference Integrity Fix] Without the hooks, plugin-level 'initially disabled' state is unknown, so the init-disabled rule is skipped at runtime");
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

		case SKSE::MessagingInterface::kPreLoadGame:
			ResetScanState();
			if (ENABLE_LOGGING) logger::info("[Disabled Reference Integrity Fix] Pre-load: caches reset");
			break;

		default:
			if (VERBOSE_LOGGING && ENABLE_LOGGING)
				logger::trace("[Disabled Reference Integrity Fix] SKSE msg type={}", a_message->type);
			break;
		}
	}
}
