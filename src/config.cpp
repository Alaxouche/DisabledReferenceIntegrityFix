#include "pch.h"
#include "config.h"
#include "rules.h"

#include <filesystem>
#include <fstream>
#include <charconv>
#include <string_view>
#include <Windows.h>

namespace DisabledReferenceIntegrityFix::Config
{
	bool     ENABLE_LOGGING        = true;
	bool     VERBOSE_LOGGING       = false;
	bool     FIX_REFERENCES        = true;
	bool     FIX_NAVMESHES         = false;
	bool     EARLY_FIX_ON_LOAD3D   = true;
	bool     PATCH_EXTERIOR        = true;
	bool     PATCH_INTERIOR        = true;
	bool     AUTO_FIX_ON_CELL_LOAD = true;
	bool     INCLUDE_DELETED       = false;
	int      LOG_LEVEL             = 3;
	std::unordered_set<std::string> EXCLUDED_MODS;
	std::unordered_set<uint32_t>    EXCLUDED_FORMS;
	std::vector<std::pair<std::string, uint32_t>> EXCLUDED_PLUGIN_FORMS;
}

namespace DisabledReferenceIntegrityFix
{

	namespace
	{
		constexpr uint32_t INI_LINE_RESERVE = 256;

		extern "C" IMAGE_DOS_HEADER __ImageBase;

		std::filesystem::path GetThisModulePath()
		{
			wchar_t buffer[MAX_PATH] = {};
			const auto len = ::GetModuleFileNameW(
				reinterpret_cast<HMODULE>(&__ImageBase),
				buffer,
				static_cast<DWORD>(std::size(buffer)));
			if (len == 0 || len >= std::size(buffer)) {
				return {};
			}
			return std::filesystem::path(buffer, buffer + len);
		}

		std::string_view TrimView(std::string_view s)
		{
			constexpr std::string_view kWhitespace = " \t\r\n";
			const auto start = s.find_first_not_of(kWhitespace);
			if (start == std::string_view::npos) return {};
			const auto end = s.find_last_not_of(kWhitespace);
			return s.substr(start, end - start + 1);
		}

		// Comments stripped, both ends trimmed.
		std::string_view CleanLine(std::string_view line)
		{
			if (line.starts_with("\xEF\xBB\xBF")) line.remove_prefix(3);  // UTF-8 byte order mark
			return TrimView(line.substr(0, line.find_first_of(";#")));
		}
	}

	RuntimeConfig LoadRuntimeConfig()
	{
		RuntimeConfig cfg{};

		std::vector<std::filesystem::path> candidates;
		candidates.reserve(4);
		if (auto modulePath = GetThisModulePath(); !modulePath.empty()) {
			candidates.push_back(modulePath.parent_path() / "DisabledReferenceIntegrityFix.ini");
			auto sameNameIni = modulePath;
			sameNameIni.replace_extension(".ini");
			candidates.push_back(sameNameIni);
		}
		candidates.emplace_back("Data/SKSE/Plugins/DisabledReferenceIntegrityFix.ini");
		candidates.emplace_back("SKSE/Plugins/DisabledReferenceIntegrityFix.ini");

		for (const auto& path : candidates) {
			std::error_code ec;
			if (std::filesystem::exists(path, ec)) {
				cfg.iniFound = true;
				cfg.iniPath  = path;
				break;
			}
		}

		if (!cfg.iniFound) {
			return cfg;
		}

		std::ifstream in(cfg.iniPath);
		if (!in.is_open()) {
			cfg.iniFound = false;
			cfg.iniPath.clear();
			return cfg;
		}

		std::string line;
		line.reserve(INI_LINE_RESERVE);

		auto ForEachCommaSeparated = [](std::string_view input, auto&& onToken) {
			size_t start = 0;
			for (size_t i = 0; i <= input.size(); ++i) {
				const bool atEnd = i == input.size();
				if (atEnd || input[i] == ',') {
					const std::string_view token = TrimView(input.substr(start, i - start));
					if (!token.empty()) onToken(token);
					start = i + 1;
				}
			}
		};

		auto ForEachFormToken = [](std::string_view input, auto&& onToken) {
			size_t start = 0;
			for (size_t i = 0; i <= input.size(); ++i) {
				const bool atEnd = i == input.size();
				const char ch = atEnd ? '\0' : input[i];
				if (atEnd || ch == ',' || ch == '-') {
					const std::string_view token = TrimView(input.substr(start, i - start));
					if (!token.empty()) onToken(token);
					start = i + 1;
				}
			}
		};

		const std::pair<std::string_view, bool*> switches[] = {
			{ "enable_logging", &cfg.enableLogging },
			{ "verbose_logging", &cfg.verboseLogging },
			{ "fix_references", &cfg.fixReferences },
			{ "fix_navmeshes", &cfg.fixNavmeshes },
			{ "early_fix_on_load3d", &cfg.earlyFixOnLoad3D },
			{ "auto_fix_on_cell_load", &cfg.autoFixOnCellLoad },
			{ "patch_interior", &cfg.patchInterior },
			{ "patch_exterior", &cfg.patchExterior },
			{ "include_deleted_refs", &cfg.includeDeleted },
		};

		auto warn = [&](std::string text) { cfg.parseWarnings.push_back("[CONFIG] " + std::move(text)); };

		while (std::getline(in, line)) {
			const std::string_view lineView = CleanLine(line);
			if (lineView.empty() || lineView.front() == '[') continue;

			const auto eq = lineView.find('=');
			if (eq == std::string_view::npos) {
				warn(std::format("Line \"{}\" ignored: no '='", lineView));
				continue;
			}

			const std::string key = Rules::ToLower(TrimView(lineView.substr(0, eq)));
			const std::string_view val = TrimView(lineView.substr(eq + 1));

			if (const auto it = std::ranges::find(switches, key, &std::pair<std::string_view, bool*>::first); it != std::end(switches)) {
				if (const auto on = Rules::ParseBool(val)) *it->second = *on;
				else warn(std::format("{} = \"{}\" is neither true nor false, {} is used", key, val, *it->second));
			} else if (key == "log_level") {
				int level = 0;
				const auto result = std::from_chars(val.data(), val.data() + val.size(), level);
				if (result.ec == std::errc{}) cfg.logLevel = level;
				else warn(std::format("log_level = \"{}\" is not a number, {} is used", val, cfg.logLevel));
			} else if (key == "excludemod") {
				ForEachCommaSeparated(val, [&](std::string_view token) {
					cfg.excludedMods.insert(Rules::ToLower(token));
				});
			} else if (key == "excludeform") {
				// Commas always separate entries. "Plugin.esp|0x123" entries are
				// kept whole (plugin names routinely contain " - "); plain FormID
				// entries keep the legacy dash chaining.
				ForEachCommaSeparated(val, [&](std::string_view entry) {
					if (const auto bar = entry.find('|'); bar != std::string_view::npos) {
						const std::string_view plugin = TrimView(entry.substr(0, bar));
						const auto             id = Rules::ParseFormID(TrimView(entry.substr(bar + 1)));
						if (plugin.empty() || !id) warn(std::format("excludeform entry \"{}\" ignored, expected Plugin.esp|ID", entry));
						else cfg.excludedPluginForms.emplace_back(std::string(plugin), *id);
						return;
					}
					ForEachFormToken(entry, [&](std::string_view token) {
						if (const auto id = Rules::ParseFormID(token)) cfg.excludedForms.insert(*id);
						else warn(std::format("excludeform entry \"{}\" ignored, not a FormID", token));
					});
				});
			} else if (key != "max_refs_per_batch") {  // removed in 1.7.0, still in older INI files
				warn(std::format("Unknown setting \"{}\" ignored", key));
			}
		}

		cfg.logLevel = std::clamp(cfg.logLevel, 1, 5);

		return cfg;
	}

	void ApplyConfig(const RuntimeConfig& cfg)
	{
		using namespace Config;
		ENABLE_LOGGING        = cfg.enableLogging;
		VERBOSE_LOGGING       = cfg.verboseLogging;
		FIX_REFERENCES        = cfg.fixReferences;
		FIX_NAVMESHES         = cfg.fixNavmeshes;
		EARLY_FIX_ON_LOAD3D   = cfg.earlyFixOnLoad3D;
		PATCH_EXTERIOR        = cfg.patchExterior;
		PATCH_INTERIOR        = cfg.patchInterior;
		AUTO_FIX_ON_CELL_LOAD = cfg.autoFixOnCellLoad;
		INCLUDE_DELETED       = cfg.includeDeleted;
		LOG_LEVEL             = cfg.logLevel;
		EXCLUDED_MODS         = cfg.excludedMods;
		EXCLUDED_FORMS        = cfg.excludedForms;
		EXCLUDED_PLUGIN_FORMS = cfg.excludedPluginForms;
	}

	void LogExclusions()
	{
		using namespace Config;

		auto* dh = RE::TESDataHandler::GetSingleton();
		if (!dh) return;

		const auto isLoaded = [&](std::string_view a_plugin) {
			const auto* file = dh->LookupModByName(a_plugin);
			return file && file->compileIndex != 0xFF;
		};

		for (const auto& plugin : EXCLUDED_MODS) {
			if (isLoaded(plugin)) logger::info("[CONFIG] excludemod {} active", plugin);
			else logger::warn("[CONFIG] excludemod {}: plugin not loaded, nothing to exclude", plugin);
		}
		for (const auto& [plugin, id] : EXCLUDED_PLUGIN_FORMS) {
			if (isLoaded(plugin)) logger::info("[CONFIG] excludeform {}|0x{:06X} active", plugin, id);
			else logger::warn("[CONFIG] excludeform {}|0x{:06X}: plugin not loaded, nothing to exclude", plugin, id);
		}
	}
}
