#include "pch.h"
#include "hooks.h"
#include "config.h"
#include "patcher.h"
#include "utils.h"

using namespace DisabledReferenceIntegrityFix::Config;

namespace DisabledReferenceIntegrityFix
{
	namespace
	{
		bool IsExcludedFast(RE::TESObjectREFR* a_ref)
		{
			if (!a_ref) return true;
			if (a_ref->IsDynamicForm()) return true;  // created in play, has no plugin record
			if (IsHardcodedExcludedRef(a_ref)) return true;

			if (a_ref->GetFormType() == RE::FormType::ActorCharacter) return true;
			if (a_ref->IsPersistent()) return true;
			if (a_ref->HasQuestObject()) return true;
			if (a_ref->extraList.HasType<RE::ExtraLinkedRef>()) return true;

			if (a_ref->extraList.HasType<RE::ExtraEnableStateParent>()) return true;

			if (IsFormFromExcludedMod(a_ref)) return true;

			if (IsFormExcluded(a_ref)) return true;
			if (const auto* base = a_ref->GetBaseObject()) {
				if (IsFormExcluded(base)) return true;
				if (IsFormFromExcludedMod(base)) return true;
			}

			return false;
		}

		bool ShouldPatchCell(const RE::TESObjectCELL* a_cell)
		{
			if (!a_cell) return true;
			return a_cell->IsInteriorCell() ? PATCH_INTERIOR : PATCH_EXTERIOR;
		}

		// Cheap test that every reference passes through before anything more
		// expensive runs. In a typical session over 99% of the references the hooks
		// see are neither disabled, deleted, nor parked at the floor, so they leave
		// here without touching the extra-data list.
		//
		// A match on live state only counts if the plugin record agreed: Load3D also
		// sees references that a script or physics moved, or that play deleted.
		bool IsEarlyCandidate(const RE::TESObjectREFR* a_ref, const RE::TESObjectCELL* a_cell)
		{
			const auto id = a_ref->GetFormID();
			// The engine wipes the extra data of deleted references, which blinds
			// every safety exclusion, so no other rule may touch one.
			if (a_ref->IsDeleted()) return INCLUDE_DELETED && HasRecordState(id, kRecordDeleted);
			if (a_ref->IsInitiallyDisabled()) return HasRecordState(id, kRecordDisabled);
			return IsBelowFloorCandidate(a_ref, a_cell, a_ref->GetPosition().z) &&
			       HasRecordState(id, kRecordBelowFloor);
		}

		bool PrepareReferenceForEarlyLoad(RE::TESObjectREFR* a_ref, const char* a_tag, bool* a_touched = nullptr)
		{
			if (a_touched) {
				*a_touched = false;
			}

			if (!a_ref || !FIX_REFERENCES) return false;

			auto* cell = a_ref->GetParentCell();
			if (!IsEarlyCandidate(a_ref, cell)) return false;
			if (!ShouldPatchCell(cell)) return false;

			if (cell) {
				if (cell->IsAttached()) return false;
				if (const auto* loaded = cell->GetRuntimeData().loadedData) {
					if (loaded->refsFullyLoaded) return false;
				}
			}

			if (IsExcludedFast(a_ref)) {
				g_hook_stats.init_excluded.fetch_add(1, std::memory_order_relaxed);
				return false;
			}

			const auto pos = a_ref->GetPosition();
			auto* base = a_ref->GetBaseObject();

			// IsExcludedFast already rejected persistent and quest-object refs.
			if (!a_ref->IsDeleted() && a_ref->IsInitiallyDisabled()) {
				if (!base || IsMarkerBase(base)) return false;
				if (!WasHiddenByMod(a_ref)) {
					g_hook_stats.init_skipped_author_disabled.fetch_add(1, std::memory_order_relaxed);
					return false;
				}
				if (std::fabs(pos.z - Z_FLOOR) > Z_EPSILON) {
					auto fixedPos = pos;
					fixedPos.z = Z_FLOOR;
					a_ref->SetPosition(fixedPos);
					if (a_touched) {
						*a_touched = true;
					}
					LogRefFix(a_tag, a_ref, pos.z, fixedPos.z, "init_disabled_rule_clamp");
				} else {
					g_hook_stats.init_cair_z_ok.fetch_add(1, std::memory_order_relaxed);
				}
				AttachPlayerEnableParentOpposite(a_ref);
				return false;
			}

			if (!a_ref->IsDeleted() && IsBelowFloorCandidate(a_ref, cell, pos.z)) {
				if (!base || IsMarkerBase(base)) return false;
				a_ref->formFlags |= RE::TESObjectREFR::RecordFlags::kInitiallyDisabled;
				NoteRecordState(a_ref->GetFormID(), kRecordDisabled);
				if (a_touched) {
					*a_touched = true;
				}
				LogRefFix(a_tag, a_ref, pos.z, pos.z, "below_floor_gate");
				if (VERBOSE_LOGGING && ENABLE_LOGGING)
					logger::trace("[pre3d] 0x{:08X} below floor ({:.0f}), 3D gated", a_ref->GetFormID(), pos.z);
				return true;
			}

			if (INCLUDE_DELETED && a_ref->IsDeleted()) {
				if (!base || IsMarkerBase(base)) return false;
				const float oldZ = pos.z;
				a_ref->formFlags |= RE::TESObjectREFR::RecordFlags::kInitiallyDisabled;
				NoteRecordState(a_ref->GetFormID(), kRecordDisabled);
				if (a_touched) {
					*a_touched = true;
				}
				LogRefFix(a_tag, a_ref, oldZ, oldZ, "deleted_gate");
				if (VERBOSE_LOGGING && ENABLE_LOGGING)
					logger::trace("[pre3d] 0x{:08X} deleted ref gated before 3D load", a_ref->GetFormID());
				return true;
			}

			return false;
		}

		// The engine loads a reference once per plugin that contains it, in load order.
		// Only the defining plugin's record tells whether the author disabled it.
		class TESObjectREFR_LoadHook
		{
		public:
			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_TESObjectREFR[0] };
				_Load = vtbl.write_vfunc(0x06, Thunk);
			}

		private:
			static bool Thunk(RE::TESObjectREFR* a_this, RE::TESFile* a_file)
			{
				const bool loaded = _Load(a_this, a_file);
				if (loaded && FIX_REFERENCES && a_this->IsInitiallyDisabled() && DefinesForm(a_file, a_this->GetFormID())) {
					NoteRecordState(a_this->GetFormID(), kRecordAuthorDisabled);
				}
				return loaded;
			}

			static inline REL::Relocation<decltype(Thunk)> _Load;
		};

		class TESObjectREFR_Load3DHook
		{
		public:
			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_TESObjectREFR[0] };
				_Load3D = vtbl.write_vfunc(0x6A, Thunk);
			}

		private:
			static RE::NiAVObject* Thunk(RE::TESObjectREFR* a_this, bool a_backgroundLoading)
			{
				if (!a_this || !EARLY_FIX_ON_LOAD3D) {
					return _Load3D(a_this, a_backgroundLoading);
				}

				if (PrepareReferenceForEarlyLoad(a_this, "load3d")) {
					g_hook_stats.load3d_gated.fetch_add(1, std::memory_order_relaxed);
					MaybeLogHookInstrumentation("live", 5000);
					return nullptr;
				}

				MaybeLogHookInstrumentation("live", 5000);

				return _Load3D(a_this, a_backgroundLoading);
			}

			static inline REL::Relocation<decltype(Thunk)> _Load3D;
		};

		class TESObjectREFR_InitItemImplHook
		{
		public:
			static void Install()
			{
				REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_TESObjectREFR[0] };
				_InitItemImpl = vtbl.write_vfunc(0x13, Thunk);
			}

		private:
			static void Thunk(RE::TESObjectREFR* a_this)
			{
				if (!a_this) {
					_InitItemImpl(a_this);
					return;
				}

				// Both read before the original runs. It returns at once on a form that
				// is already initialized, whose state is then live rather than the
				// record's, and it sets Deleted itself when the base object is deleted.
				const bool firstInit       = !a_this->IsInitialized();
				const bool deletedInRecord = a_this->IsDeleted();

				_InitItemImpl(a_this);

				if (!EARLY_FIX_ON_LOAD3D || !FIX_REFERENCES) {
					return;
				}

				g_hook_stats.init_seen.fetch_add(1, std::memory_order_relaxed);

				if (!firstInit || a_this->IsDynamicForm()) return;

				std::uint8_t state = 0;
				if (deletedInRecord) {
					state = kRecordDeleted;
				} else if (a_this->IsInitiallyDisabled()) {
					state = kRecordDisabled;
				} else if (IsBelowFloorCandidate(a_this, a_this->GetParentCell(), a_this->GetPosition().z)) {
					state = kRecordBelowFloor;
				}
				if (state) {
					NoteRecordState(a_this->GetFormID(), state);
				}

				auto* cell = a_this->GetParentCell();
				if (!IsEarlyCandidate(a_this, cell)) {
					MaybeLogHookInstrumentation("live", 5000);
					return;
				}

				const bool has3D = a_this->Is3DLoaded();

				bool cellAttached = false;
				bool refsFullyLoaded = false;
				if (cell) {
					cellAttached = cell->IsAttached();
					if (auto* loaded = cell->GetRuntimeData().loadedData) {
						refsFullyLoaded = loaded->refsFullyLoaded;
					}
				}

				if (has3D) {
					g_hook_stats.init_skipped_has3d.fetch_add(1, std::memory_order_relaxed);
					return;
				}
				if (cellAttached) {
					g_hook_stats.init_skipped_cell_attached.fetch_add(1, std::memory_order_relaxed);
					return;
				}
				if (refsFullyLoaded) {
					g_hook_stats.init_skipped_refs_fully_loaded.fetch_add(1, std::memory_order_relaxed);
					return;
				}

				bool touched = false;
				PrepareReferenceForEarlyLoad(a_this, "init", &touched);
				if (touched) {
					g_hook_stats.init_fixed_pre_live.fetch_add(1, std::memory_order_relaxed);
				}

				MaybeLogHookInstrumentation("live", 5000);
			}

			static inline REL::Relocation<decltype(Thunk)> _InitItemImpl;
		};
	}

	void InstallRuntimeHooks()
	{
		if (!EARLY_FIX_ON_LOAD3D) {
			if (ENABLE_LOGGING)
				logger::info("[Disabled Reference Integrity Fix] Early hooks disabled by config");
			return;
		}

		try {
			TESObjectREFR_LoadHook::Install();
			TESObjectREFR_InitItemImplHook::Install();
			TESObjectREFR_Load3DHook::Install();
			if (ENABLE_LOGGING)
				logger::info("[Disabled Reference Integrity Fix] Early reference hooks installed (Load + InitItemImpl + Load3D)");
		} catch (const std::exception& e) {
			logger::error("[Disabled Reference Integrity Fix] Failed to install the early hooks: {}", e.what());
		} catch (...) {
			logger::error("[Disabled Reference Integrity Fix] Failed to install the early hooks: unknown exception");
		}
	}
}
