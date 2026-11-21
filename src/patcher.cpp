#include "pch.h"
#include "patcher.h"
#include "config.h"
#include "utils.h"

using namespace DisabledReferenceIntegrityFix::Config;

namespace DisabledReferenceIntegrityFix
{

	Stats                                           g_stats{};
	HookStats                                       g_hook_stats{};
	std::unordered_set<RE::FormID>                  g_processed_cells{};
	std::unordered_map<RE::FormID, WorldspaceStats> g_worldspace_stats{};

	namespace
	{
		std::atomic<uint64_t> g_last_hook_log_ms{ 0 };

		// FormIDs of references whose plugin record is initially disabled. Filled
		// from the InitItemImpl hook (loading threads), read on the main thread.
		// Never cleared: a record's flags do not change between save loads.
		std::shared_mutex              g_record_disabled_lock;
		std::unordered_set<RE::FormID> g_record_disabled;

		std::string FormatHookInstrumentation(const char* a_reason)
		{
			return std::format(
				"[hooks:{}] initSeen:{} initFixedPreLive:{} initSkip(3d:{} attached:{} refsLoaded:{}) load3dGated:{} | diag(cairOk:{} excl:{} authorDis:{}) | fallbackCells:{} fallbackRefFixes:{} navmeshEventCells:{} navmeshEventVerts:{}",
				a_reason ? a_reason : "snapshot",
				g_hook_stats.init_seen.load(std::memory_order_relaxed),
				g_hook_stats.init_fixed_pre_live.load(std::memory_order_relaxed),
				g_hook_stats.init_skipped_has3d.load(std::memory_order_relaxed),
				g_hook_stats.init_skipped_cell_attached.load(std::memory_order_relaxed),
				g_hook_stats.init_skipped_refs_fully_loaded.load(std::memory_order_relaxed),
				g_hook_stats.load3d_gated.load(std::memory_order_relaxed),
				g_hook_stats.init_cair_z_ok.load(std::memory_order_relaxed),
				g_hook_stats.init_excluded.load(std::memory_order_relaxed),
				g_hook_stats.init_skipped_author_disabled.load(std::memory_order_relaxed),
				g_stats.fallback_event_cells_fixed,
				g_stats.fallback_event_refs_fixed,
				g_stats.fallback_event_navmesh_cells_fixed,
				g_stats.fallback_event_navmesh_vertices_fixed);
		}

		bool IsExcludedByConfig(const RE::TESObjectREFR* ref)
		{
			if (!ref) return true;
			if (IsHardcodedExcludedRef(ref)) return true;
			if (ref->GetFormType() == RE::FormType::ActorCharacter) return true;
			// Same protected categories as the early-hook path (IsExcludedFast):
			// persistent / quest-object / linked refs are often parked below the
			// world boundary on purpose by quests and other mods.
			if (ref->IsPersistent()) return true;
			if (ref->HasQuestObject()) return true;
			if (ref->extraList.HasType<RE::ExtraLinkedRef>()) return true;
			if (IsFormIDExcluded(ref->GetFormID())) return true;
			if (IsFormFromExcludedMod(ref)) return true;
			if (const auto* base = ref->GetBaseObject()) {
				if (IsFormIDExcluded(base->GetFormID())) return true;
				if (IsFormFromExcludedMod(base)) return true;
			}
			return false;
		}

		const char* FormTypeTag(const RE::TESForm* form)
		{
			if (!form) return "?";
			switch (form->GetFormType()) {
			case RE::FormType::Static:        return "STAT";
			case RE::FormType::Tree:          return "TREE";
			case RE::FormType::Activator:     return "ACTI";
			case RE::FormType::MovableStatic: return "MSTT";
			case RE::FormType::Flora:         return "FLOR";
			case RE::FormType::Furniture:     return "FURN";
			case RE::FormType::Light:         return "LIGH";
			case RE::FormType::Door:          return "DOOR";
			case RE::FormType::Container:     return "CONT";
			default:                          return "????";
			}
		}

		RE::NiPoint3 GetRefLocation(const RE::TESObjectREFR* ref)
		{
			return ref ? ref->data.location : RE::NiPoint3{};
		}

		void SetRefLocation(RE::TESObjectREFR* ref, const RE::NiPoint3& pos)
		{
			if (!ref) return;
			ref->data.location = pos;
			if (ref->Get3D()) {
				ref->Update3DPosition(true);
			}
		}

		// Disables a live reference through the engine so its 3D and collision are
		// actually unloaded.
		//
		// IsDisabled() and IsInitiallyDisabled() read the same form flag. The old
		// code set kInitiallyDisabled by hand and *then* tested
		// `if (!IsDisabled()) Disable();`, so Disable() never ran: the flag said
		// "disabled" while the already-loaded 3D stayed in the scene until the cell
		// unloaded. Disable() sets the flag itself, so it must be called first.
		void DisableLiveReference(RE::TESObjectREFR* ref)
		{
			if (!ref) return;
			if (!ref->IsDisabled()) ref->Disable();
			// Belt and braces: make sure the flag is set even if the engine refused.
			if (!ref->IsDisabled())
				ref->formFlags |= RE::TESObjectREFR::RecordFlags::kInitiallyDisabled;
		}

		RefFixKind FixDeletedReference(RE::TESObjectREFR* ref)
		{
			if (!ref || !ref->IsDeleted()) return RefFixKind::None;
			if (IsExcludedByConfig(ref)) return RefFixKind::None;
			if (ref->extraList.HasType<RE::ExtraEnableStateParent>()) return RefFixKind::None;

			auto* base = ref->GetBaseObject();
			if (!base) {
				if (ENABLE_LOGGING)
					logger::warn("[DELETED] 0x{:08X}: no base object, skipped", ref->GetFormID());
				return RefFixKind::None;
			}
			if (IsMarkerBase(base)) return RefFixKind::None;

			ref->formFlags &= ~RE::TESObjectREFR::RecordFlags::kDeleted;

			auto pos = GetRefLocation(ref);
			if (std::fabs(pos.z - Z_FLOOR) > Z_EPSILON) {
				RE::NiPoint3 newPos = pos;
				newPos.z = Z_FLOOR;
				SetRefLocation(ref, newPos);
			}

			DisableLiveReference(ref);
			NoteRecordDisabled(ref->GetFormID());
			AttachPlayerEnableParentOpposite(ref);

			LogRefFix("DELETED", ref, pos.z, Z_FLOOR, "Recover+InitDisabled+EnableParent");

			g_stats.deleted_refs_fixed++;
			g_stats.total_refs_fixed++;
			return RefFixKind::Deleted;
		}

		RefFixKind FixReferenceZ(RE::TESObjectREFR* ref)
		{
			if (!ref || !FIX_REFERENCES) return RefFixKind::None;
			if (ref->IsDeleted()) return RefFixKind::None;

			const auto currentPos = GetRefLocation(ref);
			const float z = currentPos.z;

			// Cheap candidate test first: almost every reference is neither disabled
			// nor parked below the floor, and the exclusion checks below walk the
			// extra-data list (under its lock) and the source-file array.
			//
			// At runtime the disabled flag also reflects Disable() calls made by
			// scripts during play. Only a reference whose *plugin record* was
			// initially disabled is eligible for the init-disabled rule; otherwise a
			// script-disabled object would be parked at the floor and pinned to the
			// player, and the script could never enable it again.
			const bool isDisabled       = ref->IsInitiallyDisabled();
			const bool initDisCandidate = isDisabled && WasRecordDisabled(ref->GetFormID());
			const bool belowCandidate   = !isDisabled && IsBelowFloorCandidate(ref->GetParentCell(), z);
			if (!initDisCandidate && !belowCandidate) return RefFixKind::None;

			if (IsExcludedByConfig(ref)) return RefFixKind::None;
			if (ref->extraList.HasType<RE::ExtraEnableStateParent>()) return RefFixKind::None;

			auto* base = ref->GetBaseObject();

			// IsExcludedByConfig already rejects persistent and quest-object refs.
			if (initDisCandidate) {
				if (base && !IsMarkerBase(base) && IsOverriddenByLaterPlugin(ref)) {
					if (std::fabs(z - Z_FLOOR) > Z_EPSILON) {
						RE::NiPoint3 newPos = currentPos;
						newPos.z = Z_FLOOR;
						SetRefLocation(ref, newPos);
						LogRefFix("INIT-DISBL", ref, z, Z_FLOOR, "R2(user-rule)+XESP");
						AttachPlayerEnableParentOpposite(ref);
						g_stats.refs_initially_disabled_fixed++;
						g_stats.total_refs_fixed++;
						return RefFixKind::InitiallyDisabled;
					}
					// Z already at floor: attach missing XESP enable-state parent
					AttachPlayerEnableParentOpposite(ref);
				}
				return RefFixKind::None;
			}

			// belowCandidate
			if (!base || IsMarkerBase(base)) return RefFixKind::None;
			DisableLiveReference(ref);
			NoteRecordDisabled(ref->GetFormID());
			AttachPlayerEnableParentOpposite(ref);
			LogRefFix("BELOW-30K", ref, z, z, "Disable+EnableParent");
			g_stats.refs_below_min++;
			g_stats.total_refs_fixed++;
			return RefFixKind::BelowMin;
		}

		uint32_t FixNavmeshVertices(RE::TESObjectCELL* cell)
		{
			if (!cell || !FIX_NAVMESHES) return 0;
			// Interiors have no worldspace floor: a navmesh below -30000 there is a
			// real, walkable dungeon floor and clamping it would break pathing.
			if (cell->IsInteriorCell()) return 0;

			auto* navMeshes = cell->GetRuntimeData().navMeshes;
			if (!navMeshes || navMeshes->navMeshes.empty()) return 0;

			uint32_t fixed = 0;
			auto&    arr   = navMeshes->navMeshes;
			for (uint32_t i = 0; i < arr.size(); ++i) {
				auto* nm = arr[i].get();
				if (!nm) continue;
				g_stats.navmeshes_checked++;
				auto& verts = nm->vertices;
				for (uint32_t j = 0; j < verts.size(); ++j) {
					auto& v = verts[j];
					if (v.location.z < Z_FLOOR) {
						if (VERBOSE_LOGGING && ENABLE_LOGGING)
							logger::trace("[navmesh] vtx {} Z:{:.0f}->{:.0f}", j, v.location.z, Z_FLOOR);
						v.location.z = Z_FLOOR;
						++fixed;
					}
				}
			}

			if (fixed > 0 && ENABLE_LOGGING)
				logger::info("[NAVMESH] Cell 0x{:08X}: {} vertices Z-clamped to {:.0f}",
					cell->GetFormID(), fixed, Z_FLOOR);

			g_stats.navmesh_vertices_fixed += fixed;
			return fixed;
		}

	}

	void NoteRecordDisabled(RE::FormID a_refID)
	{
		{
			std::shared_lock lock(g_record_disabled_lock);
			if (g_record_disabled.contains(a_refID)) return;
		}
		std::unique_lock lock(g_record_disabled_lock);
		g_record_disabled.insert(a_refID);
	}

	bool WasRecordDisabled(RE::FormID a_refID)
	{
		std::shared_lock lock(g_record_disabled_lock);
		return g_record_disabled.contains(a_refID);
	}

	void ResetScanState()
	{
		const auto saved_fallback_cells    = g_stats.fallback_event_cells_fixed;
		const auto saved_fallback_refs     = g_stats.fallback_event_refs_fixed;
		const auto saved_fallback_nm_cells = g_stats.fallback_event_navmesh_cells_fixed;
		const auto saved_fallback_nm_verts = g_stats.fallback_event_navmesh_vertices_fixed;

		g_processed_cells.clear();
		g_processed_cells.reserve(INITIAL_CELL_CAPACITY);
		g_worldspace_stats.clear();
		g_worldspace_stats.reserve(INITIAL_WORLDSPACE_CAPACITY);
		g_stats = Stats{};
		g_stats.fallback_event_cells_fixed            = saved_fallback_cells;
		g_stats.fallback_event_refs_fixed             = saved_fallback_refs;
		g_stats.fallback_event_navmesh_cells_fixed    = saved_fallback_nm_cells;
		g_stats.fallback_event_navmesh_vertices_fixed = saved_fallback_nm_verts;
	}

	void AttachPlayerEnableParentOpposite(RE::TESObjectREFR* ref)
	{
		if (!ref) return;

		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) return;

		if (ref->extraList.HasType<RE::ExtraEnableStateParent>()) {
			if (VERBOSE_LOGGING && ENABLE_LOGGING)
				logger::trace("[enable-parent] 0x{:08X} already has parent, skipping", ref->GetFormID());
			return;
		}

		auto* parentExtra = RE::BSExtraData::Create<RE::ExtraEnableStateParent>();
		if (!parentExtra) {
			if (ENABLE_LOGGING) logger::warn("[enable-parent] 0x{:08X} alloc failed", ref->GetFormID());
			return;
		}

		parentExtra->flags  = 1;
		parentExtra->parent = static_cast<RE::TESObjectREFR*>(player)->GetHandle();

		if (ref->extraList.Add(parentExtra) == nullptr) {
			if (ENABLE_LOGGING) logger::warn("[enable-parent] 0x{:08X} Add() failed", ref->GetFormID());
			RE::free(parentExtra);
		}
	}

	void LogRefFix(const char* tag, const RE::TESObjectREFR* ref, float oldZ, float newZ, const char* action)
	{
		if (!ENABLE_LOGGING || !ref) return;

		auto* base = ref->GetBaseObject();

		auto isReal = [](const char* s) { return s && s[0] && s[0] != '<'; };

		const char* dispName = base ? base->GetName() : nullptr;
		const char* baseEdid = base ? base->GetFormEditorID() : nullptr;
		const char* label    = isReal(dispName) ? dispName
			             : isReal(baseEdid) ? baseEdid
			             : FormTypeTag(base);

		auto* cell = ref->GetParentCell();
		const auto cellID   = cell ? cell->GetFormID() : 0;
		const auto cellType = (cell && cell->IsInteriorCell()) ? "int" : "ext";
		int32_t cellX = 0, cellY = 0;
		if (cell) {
			if (auto* ext = cell->GetCoordinates()) {
				cellX = ext->cellX;
				cellY = ext->cellY;
			}
		}

		if (std::fabs(oldZ - newZ) > Z_EPSILON)
			logger::info("[{}] ref=0x{:08X} base=0x{:08X} \"{}\" Z:{:.0f}->{:.0f} action={} cell=0x{:08X} cellType={} cellXY=({}, {}) srcRef={} srcBase={}",
				tag, ref->GetFormID(), base ? base->GetFormID() : 0, label,
				oldZ, newZ, action, cellID, cellType, cellX, cellY,
				FormSourceFile(ref), FormSourceFile(base));
		else
			logger::info("[{}] ref=0x{:08X} base=0x{:08X} \"{}\" Z:{:.0f} action={} cell=0x{:08X} cellType={} cellXY=({}, {}) srcRef={} srcBase={}",
				tag, ref->GetFormID(), base ? base->GetFormID() : 0, label,
				oldZ, action, cellID, cellType, cellX, cellY,
				FormSourceFile(ref), FormSourceFile(base));
	}

	uint32_t FixCellReferences(RE::TESObjectCELL* cell)
	{
		if (!cell) return 0;

		const auto cellFormID = cell->GetFormID();
		if (g_processed_cells.contains(cellFormID)) return 0;

		const bool isInterior = cell->IsInteriorCell();

		RE::FormID  worldspaceID   = isInterior ? INTERIOR_WORLDSPACE_ID : 0;
		std::string worldspaceName = "Interior";
		if (!isInterior) {
			if (auto* ws = cell->GetRuntimeData().worldSpace) {
				worldspaceID = ws->GetFormID();
				if (auto* wsName = ws->GetName(); wsName && wsName[0])
					worldspaceName = wsName;
				else
					worldspaceName = std::format("Worldspace_0x{:08X}", worldspaceID);
			}
		}

		if (isInterior  && !PATCH_INTERIOR) return 0;
		if (!isInterior && !PATCH_EXTERIOR)  return 0;

		if (!g_worldspace_stats.contains(worldspaceID))
			g_worldspace_stats[worldspaceID].name = worldspaceName;
		auto& wsStats = g_worldspace_stats[worldspaceID];

		wsStats.cells++;

		if (VERBOSE_LOGGING && ENABLE_LOGGING) {
			const char* cellName = cell->GetName();
			logger::debug("[cell] {} (0x{:08X}) {}",
				cellName ? cellName : "?", cellFormID, isInterior ? "Int" : "Ext");
		}

		uint32_t fixedCount = 0;
		bool batchLimitHit = false;

		// Snapshot the reference list before touching anything.
		//
		// TESObjectCELL::ForEachReference holds the cell's BSSpinLock for the whole
		// walk. The corrections below call straight back into the engine - Disable(),
		// Update3DPosition(), extraList.Add() - and write log lines to disk. Running
		// all of that inside the callback keeps a spin lock held across engine calls
		// and file I/O, so every other thread that needs this cell's reference list
		// burns CPU waiting, and the engine code we call can itself reach the list we
		// are iterating. Copying the pointers out first costs one cheap pass and lets
		// the actual work run with no engine lock held.
		std::vector<RE::NiPointer<RE::TESObjectREFR>> refs;
		refs.reserve(128);
		cell->ForEachReference([&](RE::TESObjectREFR* ref) -> RE::BSContainer::ForEachResult {
			if (ref) refs.emplace_back(ref);
			return RE::BSContainer::ForEachResult::kContinue;
		});

		for (const auto& refPtr : refs) {
			auto* ref = refPtr.get();
			if (!ref) continue;

			g_stats.total_refs_checked++;
			bool processed = false;

			if (INCLUDE_DELETED) {
				if (FixDeletedReference(ref) == RefFixKind::Deleted) {
					fixedCount++;
					wsStats.refs_fixed++;
					wsStats.deleted_fixed++;
					processed = true;
				}
			}

			if (!processed) {
				switch (FixReferenceZ(ref)) {
				case RefFixKind::InitiallyDisabled:
					fixedCount++;
					wsStats.refs_fixed++;
					wsStats.init_disabled_fixed++;
					break;
				case RefFixKind::BelowMin:
					fixedCount++;
					wsStats.refs_fixed++;
					wsStats.below_min_fixed++;
					break;
				default:
					break;
				}
			}

			if (MAX_REFS_PER_BATCH > 0 && fixedCount >= MAX_REFS_PER_BATCH) {
				if (ENABLE_LOGGING)
					logger::warn("[cell] Batch limit ({}) reached, cell will be retried next scan", MAX_REFS_PER_BATCH);
				batchLimitHit = true;
				break;
			}
		}

		const uint32_t navmeshFixes = FixNavmeshVertices(cell);
		wsStats.navmesh_vertices_fixed += navmeshFixes;

		if ((fixedCount > 0 || navmeshFixes > 0) && ENABLE_LOGGING) {
			const char* cellName = cell->GetName();
			logger::info("[cell] {} (0x{:08X}) {}: {} fix(es)",
				cellName ? cellName : "?", cellFormID,
				isInterior ? "Int" : "Ext",
				fixedCount + navmeshFixes);
		}

		if (!batchLimitHit) {
			g_processed_cells.insert(cellFormID);
			g_stats.cells_processed++;
		}

		return fixedCount + navmeshFixes;
	}

	uint32_t FixCellNavmeshesOnly(RE::TESObjectCELL* cell)
	{
		if (!cell || !FIX_NAVMESHES) return 0;

		const bool isInterior = cell->IsInteriorCell();
		if (isInterior && !PATCH_INTERIOR) return 0;
		if (!isInterior && !PATCH_EXTERIOR) return 0;

		const uint32_t navmeshFixes = FixNavmeshVertices(cell);
		if (navmeshFixes > 0 && ENABLE_LOGGING) {
			const char* cellName = cell->GetName();
			logger::info("[cell-navmesh] {} (0x{:08X}) {}: {} navmesh vert(s) fixed",
				cellName ? cellName : "?",
				cell->GetFormID(),
				isInterior ? "Int" : "Ext",
				navmeshFixes);
		}

		return navmeshFixes;
	}

	void FixAllLoadedCells()
	{
		ResetScanState();

		auto* tes = RE::TES::GetSingleton();
		if (!tes) {
			logger::error("[Disabled Reference Integrity Fix] TES singleton unavailable, scan aborted");
			return;
		}

		if (ENABLE_LOGGING)
			logger::info("[Disabled Reference Integrity Fix] Scanning all loaded cells...");

		tes->ForEachCell([&](RE::TESObjectCELL* cell) {
			if (cell) FixCellReferences(cell);
		});

		if (ENABLE_LOGGING) {
			const uint32_t total = g_stats.total_refs_fixed + g_stats.navmesh_vertices_fixed;

			logger::info("[Disabled Reference Integrity Fix] Done: {} cells | {} refs | {} fix(es)  "
				"(below30K:{} initDis:{} deleted:{} navVerts:{})",
				g_stats.cells_processed, g_stats.total_refs_checked, total,
				g_stats.refs_below_min, g_stats.refs_initially_disabled_fixed,
				g_stats.deleted_refs_fixed, g_stats.navmesh_vertices_fixed);

			for (const auto& [wsID, ws] : g_worldspace_stats) {
				if (ws.refs_fixed == 0 && ws.navmesh_vertices_fixed == 0) continue;
				const auto navStr = ws.navmesh_vertices_fixed > 0
					? std::format(" navVerts:{}", ws.navmesh_vertices_fixed)
					: std::string{};
				logger::info("  {} (0x{:08X}): {} cells | {} fixes  (below30K:{} initDis:{} deleted:{}{})",
					ws.name, wsID, ws.cells, ws.refs_fixed,
					ws.below_min_fixed, ws.init_disabled_fixed, ws.deleted_fixed, navStr);
			}

			if (total == 0)
				logger::info("[Disabled Reference Integrity Fix] Worldspace is clean, no objects below -30K.");
		}
	}

	void LogHookInstrumentation(const char* a_reason)
	{
		if (!ENABLE_LOGGING) return;
		logger::info("{}", FormatHookInstrumentation(a_reason));
	}

	void MaybeLogHookInstrumentation(const char* a_reason, uint64_t a_intervalMs)
	{
		// Debug level on purpose. This heartbeat fires every few seconds for the whole
		// session, so at the default log level it was always the last line in the file
		// whenever the game stopped for any reason - which repeatedly got the plugin
		// blamed for unrelated crashes. The milestone snapshots (data-loaded,
		// post-load-game, new-game) carry the same counters and stay at info.
		if (!ENABLE_LOGGING || LOG_LEVEL < 4) return;

		const uint64_t now  = static_cast<uint64_t>(::GetTickCount64());
		uint64_t last = g_last_hook_log_ms.load(std::memory_order_relaxed);
		if (now - last < a_intervalMs) return;

		if (g_last_hook_log_ms.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
			logger::debug("{}", FormatHookInstrumentation(a_reason));
		}
	}
}
