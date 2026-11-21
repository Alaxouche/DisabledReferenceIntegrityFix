#pragma once

#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace DisabledReferenceIntegrityFix
{

	constexpr float Z_EPSILON = 0.01f;

	constexpr RE::FormID INTERIOR_WORLDSPACE_ID = 0xFFFFFFFF;

	constexpr std::size_t INITIAL_WORLDSPACE_CAPACITY = 16;

	constexpr std::size_t INITIAL_CELL_CAPACITY = 256;

	struct Stats
	{
		uint32_t total_refs_checked            = 0;
		uint32_t total_refs_fixed              = 0;
		uint32_t deleted_refs_fixed            = 0;
		uint32_t refs_below_min                = 0;
		uint32_t refs_initially_disabled_fixed = 0;
		uint32_t navmeshes_checked             = 0;
		uint32_t navmesh_vertices_fixed        = 0;
		uint32_t cells_processed               = 0;

		uint32_t fallback_event_cells_fixed            = 0;
		uint32_t fallback_event_refs_fixed             = 0;
		uint32_t fallback_event_navmesh_cells_fixed    = 0;
		uint32_t fallback_event_navmesh_vertices_fixed = 0;
	};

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
	};

	struct WorldspaceStats
	{
		std::string name;
		uint32_t    cells                  = 0;
		uint32_t    refs_fixed             = 0;
		uint32_t    deleted_fixed          = 0;
		uint32_t    init_disabled_fixed    = 0;
		uint32_t    below_min_fixed        = 0;
		uint32_t    navmesh_vertices_fixed = 0;
	};

	enum class RefFixKind
	{
		None,
		Deleted,
		InitiallyDisabled,
		BelowMin,
	};

	extern Stats                                           g_stats;
	extern HookStats                                       g_hook_stats;
	extern std::unordered_set<RE::FormID>                  g_processed_cells;
	extern std::unordered_map<RE::FormID, WorldspaceStats> g_worldspace_stats;

	// Records that a reference's *plugin record* is initially disabled (or that the
	// early hook disabled it). Called from InitItemImpl, i.e. before the savegame's
	// change forms are applied, so the flag seen there is the record's, not a state
	// a script set during play. Thread-safe.
	void NoteRecordDisabled(RE::FormID a_refID);

	// True when NoteRecordDisabled() was called for this reference. Lets the
	// runtime pass tell "a mod disabled this in its plugin" apart from "a script
	// disabled this during play", which the runtime flag alone cannot do.
	bool WasRecordDisabled(RE::FormID a_refID);

	// Clears per-scan counters and the processed-cell cache while keeping the
	// session-wide fallback counters.
	void ResetScanState();

	void AttachPlayerEnableParentOpposite(RE::TESObjectREFR* ref);

	void LogRefFix(const char* tag, const RE::TESObjectREFR* ref, float oldZ, float newZ, const char* action);

	uint32_t FixCellReferences(RE::TESObjectCELL* a_cell);

	uint32_t FixCellNavmeshesOnly(RE::TESObjectCELL* a_cell);

	void FixAllLoadedCells();

	void LogHookInstrumentation(const char* a_reason);

	void MaybeLogHookInstrumentation(const char* a_reason, uint64_t a_intervalMs = 5000);
}
