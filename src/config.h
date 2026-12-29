
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace DisabledReferenceIntegrityFix
{
	struct RuntimeConfig
	{
		bool        enableLogging     = true;
		bool        verboseLogging    = false;
		bool        fixReferences     = true;
		bool        fixNavmeshes      = false;
		bool        earlyFixOnLoad3D  = true;
		bool        patchExterior     = true;
		bool        patchInterior     = true;
		bool        autoFixOnCellLoad = true;
		bool        includeDeleted    = false;
		int         logLevel          = 3;
		bool        iniFound          = false;
		std::unordered_set<std::string> excludedMods;
		std::unordered_set<uint32_t>    excludedForms;
		// "Plugin.esp|0x123456" entries, matched by defining plugin and local ID.
		std::vector<std::pair<std::string, uint32_t>> excludedPluginForms;
		std::filesystem::path iniPath;
		std::vector<std::string> parseWarnings;
	};

	RuntimeConfig LoadRuntimeConfig();

	void ApplyConfig(const RuntimeConfig& cfg);

	// Warns about excluded plugins that are not loaded, usually a typo.
	// Diagnostic only: matching does not depend on it.
	void LogExclusions();
}

namespace DisabledReferenceIntegrityFix::Config
{
	inline constexpr float Z_FLOOR = -30000.0f;

	extern bool ENABLE_LOGGING;

	extern bool VERBOSE_LOGGING;

	extern bool FIX_REFERENCES;

	extern bool FIX_NAVMESHES;

	extern bool EARLY_FIX_ON_LOAD3D;

	extern bool PATCH_EXTERIOR;

	extern bool PATCH_INTERIOR;

	extern bool AUTO_FIX_ON_CELL_LOAD;

	extern bool INCLUDE_DELETED;

	extern int LOG_LEVEL;

	extern std::unordered_set<std::string> EXCLUDED_MODS;

	extern std::unordered_set<uint32_t> EXCLUDED_FORMS;

	extern std::vector<std::pair<std::string, uint32_t>> EXCLUDED_PLUGIN_FORMS;
}
