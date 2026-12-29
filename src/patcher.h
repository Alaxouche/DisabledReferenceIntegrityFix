#pragma once

#include <atomic>
#include <cstdint>

namespace DisabledReferenceIntegrityFix
{

	constexpr float Z_EPSILON = 0.01f;

	// What one pass over a cell found and changed.
	struct CellFixes
	{
		uint32_t refsChecked       = 0;
		uint32_t deleted           = 0;
		uint32_t initiallyDisabled = 0;
		uint32_t belowFloor        = 0;
		uint32_t navmeshVertices   = 0;

		uint32_t Refs() const { return deleted + initiallyDisabled + belowFloor; }
		uint32_t Total() const { return Refs() + navmeshVertices; }

		CellFixes& operator+=(const CellFixes& a_other)
		{
			refsChecked += a_other.refsChecked;
			deleted += a_other.deleted;
			initiallyDisabled += a_other.initiallyDisabled;
			belowFloor += a_other.belowFloor;
			navmeshVertices += a_other.navmeshVertices;
			return *this;
		}
	};

	// Session-wide counters. Atomic because the loading threads write some of them
	// and print all of them.
	struct HookStats
	{
		std::atomic<uint32_t> init_seen{0};
		std::atomic<uint32_t> init_fixed_pre_live{0};
		std::atomic<uint32_t> init_skipped_has3d{0};
		std::atomic<uint32_t> init_skipped_cell_attached{0};
		std::atomic<uint32_t> init_skipped_refs_fully_loaded{0};
		std::atomic<uint32_t> load3d_gated{0};
		std::atomic<uint32_t> init_cair_z_ok{0};
		std::atomic<uint32_t> init_excluded{0};
		std::atomic<uint32_t> init_skipped_author_disabled{0};

		std::atomic<uint32_t> fallback_event_cells_fixed{0};
		std::atomic<uint32_t> fallback_event_refs_fixed{0};
		std::atomic<uint32_t> fallback_event_navmesh_cells_fixed{0};
		std::atomic<uint32_t> fallback_event_navmesh_vertices_fixed{0};
	};

	extern HookStats g_hook_stats;

	// What a reference's plugin record said (plus any Base Object Swapper transform,
	// which is applied inside the InitItemImpl call we wrap), captured at first init
	// (before the savegame's change forms are applied). The live flags and position
	// cannot answer this: scripts disable and move references, physics drops items
	// below the world, and picking an item up sets its Deleted flag.
	enum RecordState : std::uint8_t
	{
		kRecordDisabled   = 1 << 0,  // initially disabled, or disabled by this plugin
		kRecordBelowFloor = 1 << 1,
		kRecordDeleted    = 1 << 2,
		// Initially disabled in the plugin that defines it: a quest or a script turns
		// it on later. An override that only moves it keeps the flag.
		kRecordAuthorDisabled = 1 << 3,
	};

	// Thread-safe.
	void NoteRecordState(RE::FormID a_refID, std::uint8_t a_state);
	bool HasRecordState(RE::FormID a_refID, RecordState a_state);

	// True when a mod disabled a reference that its own author had left enabled.
	bool WasHiddenByMod(const RE::TESObjectREFR* a_ref);

	void AttachPlayerEnableParentOpposite(RE::TESObjectREFR* ref);

	void LogRefFix(const char* tag, const RE::TESObjectREFR* ref, float oldZ, float newZ, const char* action);

	// Main thread only, with no engine lock held: Disable() takes several.
	CellFixes FixCell(RE::TESObjectCELL* a_cell, bool a_fixReferences);

	void FixAllLoadedCells();

	void LogHookInstrumentation(const char* a_reason);

	void MaybeLogHookInstrumentation(const char* a_reason, uint64_t a_intervalMs = 5000);
}
