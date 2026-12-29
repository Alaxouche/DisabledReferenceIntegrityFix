#include "pch.h"
#include "patcher.h"
#include "config.h"
#include "utils.h"

using namespace DisabledReferenceIntegrityFix::Config;

namespace DisabledReferenceIntegrityFix
{

	HookStats g_hook_stats{};

	namespace
	{
		enum class RefFixKind
		{
			None,
			Deleted,
			InitiallyDisabled,
			BelowMin,
		};

		std::atomic<uint64_t> g_last_hook_log_ms{ 0 };

		// RecordState bits per reference. Filled from the InitItemImpl hook (loading
		// threads), read by the hooks and the main-thread pass. Never cleared: a
		// record does not change between save loads.
		std::shared_mutex                            g_record_state_lock;
		std::unordered_map<RE::FormID, std::uint8_t> g_record_state;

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
				g_hook_stats.fallback_event_cells_fixed.load(std::memory_order_relaxed),
				g_hook_stats.fallback_event_refs_fixed.load(std::memory_order_relaxed),
				g_hook_stats.fallback_event_navmesh_cells_fixed.load(std::memory_order_relaxed),
				g_hook_stats.fallback_event_navmesh_vertices_fixed.load(std::memory_order_relaxed));
		}

		bool IsExcludedByConfig(const RE::TESObjectREFR* ref)
		{
			if (!ref) return true;
			if (ref->IsDynamicForm()) return true;  // created in play, has no plugin record
			if (IsHardcodedExcludedRef(ref)) return true;
			if (ref->GetFormType() == RE::FormType::ActorCharacter) return true;
			// Same protected categories as the early-hook path (IsExcludedFast):
			// persistent / quest-object / linked refs are often parked below the
			// world boundary on purpose by quests and other mods.
			if (ref->IsPersistent()) return true;
			if (ref->HasQuestObject()) return true;
			if (ref->extraList.HasType<RE::ExtraLinkedRef>()) return true;
			if (IsFormExcluded(ref)) return true;
			if (IsFormFromExcludedMod(ref)) return true;
			if (const auto* base = ref->GetBaseObject()) {
				if (IsFormExcluded(base)) return true;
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

		// With the hooks off the record is never observed. Only bases that physics
		// cannot move are then trusted, at their starting position when one was saved.
		bool WasBelowFloorInRecord(RE::TESObjectREFR* ref, float z)
		{
			if (EARLY_FIX_ON_LOAD3D) return HasRecordState(ref->GetFormID(), kRecordBelowFloor);

			const auto* base = ref->GetBaseObject();
			if (!base) return false;
			const auto type = base->GetFormType();
			if (type != RE::FormType::Static && type != RE::FormType::Tree) return false;

			if (const auto* start = ref->extraList.GetByType<RE::ExtraStartingPosition>())
				z = start->startPosition.pos.z;
			return IsBelowFloorCandidate(ref, ref->GetParentCell(), z);
		}

		RefFixKind FixDeletedReference(RE::TESObjectREFR* ref)
		{
			if (!ref || !ref->IsDeleted()) return RefFixKind::None;
			// The engine sets the same flag when an item is picked up, a script calls
			// Delete() or an explosion finishes. Undeleting those corrupts the game's
			// state, so only deletions that come from a plugin record qualify.
			if (!HasRecordState(ref->GetFormID(), kRecordDeleted)) return RefFixKind::None;
			if (IsExcludedByConfig(ref)) return RefFixKind::None;
			if (ref->extraList.HasType<RE::ExtraEnableStateParent>()) return RefFixKind::None;

			auto* base = ref->GetBaseObject();
			if (!base) {
				if (ENABLE_LOGGING)
					logger::warn("[DELETED] 0x{:08X}: no base object, skipped", ref->GetFormID());
				return RefFixKind::None;
			}
			if (IsMarkerBase(base)) return RefFixKind::None;
			// InitItemImpl deletes references to deleted bases on purpose.
			if (base->IsDeleted()) return RefFixKind::None;

			ref->formFlags &= ~RE::TESObjectREFR::RecordFlags::kDeleted;

			auto pos = GetRefLocation(ref);
			if (std::fabs(pos.z - Z_FLOOR) > Z_EPSILON) {
				RE::NiPoint3 newPos = pos;
				newPos.z = Z_FLOOR;
				SetRefLocation(ref, newPos);
			}

			DisableLiveReference(ref);
			NoteRecordState(ref->GetFormID(), kRecordDisabled);
			AttachPlayerEnableParentOpposite(ref);

			LogRefFix("DELETED", ref, pos.z, Z_FLOOR, "Recover+InitDisabled+EnableParent");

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
			// Both rules need the plugin record to agree with the live state. The live
			// disabled flag also reflects script Disable() calls, and the live position
			// also reflects physics and MoveTo(). Disable() is written into the save,
			// so acting on live state alone loses objects for good.
			const bool isDisabled       = ref->IsInitiallyDisabled();
			const bool initDisCandidate = isDisabled && HasRecordState(ref->GetFormID(), kRecordDisabled);
			const bool belowCandidate   = !isDisabled &&
				IsBelowFloorCandidate(ref, ref->GetParentCell(), z) &&
				WasBelowFloorInRecord(ref, z);
			if (!initDisCandidate && !belowCandidate) return RefFixKind::None;

			if (IsExcludedByConfig(ref)) return RefFixKind::None;
			if (ref->extraList.HasType<RE::ExtraEnableStateParent>()) return RefFixKind::None;

			auto* base = ref->GetBaseObject();

			// IsExcludedByConfig already rejects persistent and quest-object refs.
			if (initDisCandidate) {
				if (base && !IsMarkerBase(base) && WasHiddenByMod(ref)) {
					if (std::fabs(z - Z_FLOOR) > Z_EPSILON) {
						RE::NiPoint3 newPos = currentPos;
						newPos.z = Z_FLOOR;
						SetRefLocation(ref, newPos);
						LogRefFix("INIT-DISBL", ref, z, Z_FLOOR, "Clamp+EnableParent");
						AttachPlayerEnableParentOpposite(ref);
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
			NoteRecordState(ref->GetFormID(), kRecordDisabled);
			AttachPlayerEnableParentOpposite(ref);
			LogRefFix("BELOW-30K", ref, z, z, "Disable+EnableParent");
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

			return fixed;
		}

		// Flags and height only: everything a fix needs first. Runs under the cell's
		// lock, so it must not call the engine.
		bool CanNeedFix(const RE::TESObjectREFR* ref, bool a_interior)
		{
			if (ref->IsDeleted()) return INCLUDE_DELETED;
			return ref->IsInitiallyDisabled() || Rules::IsBelowFloor(ref->data.location.z, a_interior, false);
		}

		std::string WorldspaceName(const RE::TESObjectCELL* a_cell)
		{
			if (a_cell->IsInteriorCell()) return "Interior";
			const auto* ws = a_cell->GetRuntimeData().worldSpace;
			if (!ws) return "Unknown worldspace";
			const char* name = ws->GetName();
			return name && name[0] ? name : std::format("Worldspace 0x{:08X}", ws->GetFormID());
		}
	}

	void NoteRecordState(RE::FormID a_refID, std::uint8_t a_state)
	{
		{
			std::shared_lock lock(g_record_state_lock);
			if (const auto it = g_record_state.find(a_refID); it != g_record_state.end() && (it->second & a_state) == a_state)
				return;
		}
		std::unique_lock lock(g_record_state_lock);
		g_record_state[a_refID] |= a_state;
	}

	bool HasRecordState(RE::FormID a_refID, RecordState a_state)
	{
		std::shared_lock lock(g_record_state_lock);
		const auto it = g_record_state.find(a_refID);
		return it != g_record_state.end() && (it->second & a_state) != 0;
	}

	bool WasHiddenByMod(const RE::TESObjectREFR* a_ref)
	{
		return a_ref && !HasRecordState(a_ref->GetFormID(), kRecordAuthorDisabled) && IsOverriddenByLaterPlugin(a_ref);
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

	CellFixes FixCell(RE::TESObjectCELL* cell, bool a_fixReferences)
	{
		CellFixes fixes;
		if (!cell) return fixes;

		const bool isInterior = cell->IsInteriorCell();
		if (isInterior ? !PATCH_INTERIOR : !PATCH_EXTERIOR) return fixes;

		if (a_fixReferences && FIX_REFERENCES) {
			// ForEachReference holds the cell's BSSpinLock for the whole walk. The fixes
			// call back into the engine and write log lines, so they run after it, on
			// the few references that can need one.
			std::vector<RE::NiPointer<RE::TESObjectREFR>> refs;
			cell->ForEachReference([&](RE::TESObjectREFR* ref) -> RE::BSContainer::ForEachResult {
				if (!ref) return RE::BSContainer::ForEachResult::kContinue;
				++fixes.refsChecked;
				if (CanNeedFix(ref, isInterior)) refs.emplace_back(ref);
				return RE::BSContainer::ForEachResult::kContinue;
			});

			for (const auto& ref : refs) {
				switch (ref->IsDeleted() ? FixDeletedReference(ref.get()) : FixReferenceZ(ref.get())) {
				case RefFixKind::Deleted:           ++fixes.deleted; break;
				case RefFixKind::InitiallyDisabled: ++fixes.initiallyDisabled; break;
				case RefFixKind::BelowMin:          ++fixes.belowFloor; break;
				default: break;
				}
			}
		}

		fixes.navmeshVertices = FixNavmeshVertices(cell);

		if (ENABLE_LOGGING && (fixes.Total() > 0 || VERBOSE_LOGGING)) {
			const char* cellName = cell->GetName();
			logger::info("[cell] {} (0x{:08X}) {}: {} refs, {} fix(es)",
				cellName && cellName[0] ? cellName : "?", cell->GetFormID(),
				isInterior ? "Int" : "Ext", fixes.refsChecked, fixes.Total());
		}

		return fixes;
	}

	void FixAllLoadedCells()
	{
		auto* tes = RE::TES::GetSingleton();
		if (!tes) {
			logger::error("[Disabled Reference Integrity Fix] TES singleton unavailable, scan aborted");
			return;
		}

		uint32_t cells = 0;
		CellFixes total;
		std::map<std::string, CellFixes> byWorldspace;

		tes->ForEachCell([&](RE::TESObjectCELL* cell) {
			if (!cell) return;
			const auto fixes = FixCell(cell, true);
			++cells;
			total += fixes;
			if (fixes.Total() > 0) byWorldspace[WorldspaceName(cell)] += fixes;
		});

		if (!ENABLE_LOGGING) return;

		const auto describe = [](const CellFixes& f) {
			return std::format("{} fix(es)  (below30K:{} initDis:{} deleted:{} navVerts:{})",
				f.Total(), f.belowFloor, f.initiallyDisabled, f.deleted, f.navmeshVertices);
		};
		logger::info("[Disabled Reference Integrity Fix] Done: {} cells | {} refs | {}", cells, total.refsChecked, describe(total));
		for (const auto& [name, fixes] : byWorldspace)
			logger::info("  {}: {}", name, describe(fixes));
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
