#pragma once

#include "config.h"
#include "rules.h"

namespace DisabledReferenceIntegrityFix
{
	inline const char* FormSourceFile(const RE::TESForm* a_form)
	{
		if (!a_form) return "<null>";
		if (const auto* file = a_form->GetFile(-1)) return file->fileName;
		return "<unknown>";
	}

	inline bool IsMarkerBase(RE::TESForm* a_form)
	{
		if (!a_form) return false;
		if (auto* obj = a_form->As<RE::TESObject>()) {
			return obj->IsMarker();
		}
		return false;
	}

	// True when the plugin is the one that defines the form, judged by the FormID's
	// load-order prefix. Also holds for the per-thread copies of a TESFile.
	//
	// Never use GetFile(0) for this: the engine often leaves the defining plugin out
	// of sourceFiles, whose first entry is then an override like the others.
	inline bool DefinesForm(const RE::TESFile* a_file, RE::FormID a_formID)
	{
		if (!a_file || a_file->compileIndex == 0xFF) return false;  // installed but not loaded
		if ((a_formID >> 24) == 0xFE)
			return a_file->IsLight() && a_file->smallFileCompileIndex == ((a_formID >> 12) & 0xFFF);
		return !a_file->IsLight() && a_file->compileIndex == (a_formID >> 24);
	}

	// The configured exclusions with their plugin names resolved once. The list of
	// plugins is complete before the first record loads, so this already works for
	// the early hook. Names that are not installed are left out, see LogExclusions.
	struct ResolvedExclusions
	{
		std::vector<const RE::TESFile*>                           mods;
		std::vector<std::pair<const RE::TESFile*, std::uint32_t>> forms;

		static const ResolvedExclusions& Get()
		{
			static const ResolvedExclusions resolved = [] {
				ResolvedExclusions out;
				if (auto* dh = RE::TESDataHandler::GetSingleton()) {
					for (const auto& name : Config::EXCLUDED_MODS)
						if (const auto* file = dh->LookupModByName(name)) out.mods.push_back(file);
					for (const auto& [name, id] : Config::EXCLUDED_PLUGIN_FORMS)
						if (const auto* file = dh->LookupModByName(name)) out.forms.emplace_back(file, id);
				}
				return out;
			}();
			return resolved;
		}
	};

	// Matches the plugin that defines the form and the one whose version is in use.
	inline bool IsFormFromExcludedMod(const RE::TESForm* a_form)
	{
		if (!a_form || Config::EXCLUDED_MODS.empty()) return false;
		if (const auto* lastFile = a_form->GetFile(-1)) {
			if (Config::EXCLUDED_MODS.contains(Rules::ToLower(lastFile->GetFilename()))) return true;
		}
		return std::ranges::any_of(ResolvedExclusions::Get().mods,
			[&](const RE::TESFile* a_file) { return DefinesForm(a_file, a_form->GetFormID()); });
	}

	// Bethesda masters, Creation Club content and the Unofficial Patch.
	//
	// These files override thousands of vanilla references without ever meaning
	// "hide this object": Update.esm and USSEP touch vanilla quest items, favor
	// rewards and scripted props that are initially disabled on purpose. An
	// override coming from one of them must not count as "a mod hid this".
	inline bool IsOfficialOrUnofficialPatchFile(const RE::TESFile* a_file)
	{
		if (!a_file) return false;

		const auto name = Rules::ToLower(a_file->GetFilename());

		static constexpr std::array<std::string_view, 9> kFiles{
			"skyrim.esm"sv,
			"update.esm"sv,
			"dawnguard.esm"sv,
			"hearthfires.esm"sv,
			"dragonborn.esm"sv,
			"skyrimvr.esm"sv,
			"_resourcepack.esl"sv,
			"unofficial skyrim special edition patch.esp"sv,
			"unofficial skyrim vr patch.esp"sv,
		};
		for (const auto f : kFiles) {
			if (name == f) return true;
		}

		// Creation Club: ccXXXsse###-name.esl / .esm
		if (name.size() > 4 && name.starts_with("cc")) {
			const std::string_view ext = std::string_view(name).substr(name.size() - 4);
			if (ext == ".esl"sv || ext == ".esm"sv) return true;
		}
		return false;
	}

	// True when a plugin other than the one that defines this record, and other than
	// the official masters, the Unofficial Patch and generated patches, overrides it.
	//
	// A reference nobody overrode still carries the enable state its own author
	// gave it. An "initially disabled" reference with no enable parent is the
	// engine's normal way of saying "a quest or script switches this on later"
	// (vanilla favor-quest items are exactly this shape), so parking one at the Z
	// floor and pinning it to an enable-state parent strands it for good. Only a
	// reference that a *later* third-party plugin edited was deliberately hidden
	// by a mod, and that is the case this plugin exists to normalize.
	inline bool IsOverriddenByLaterPlugin(const RE::TESForm* a_form)
	{
		const auto* array = a_form ? a_form->sourceFiles.array : nullptr;
		if (!array) return false;

		for (const auto* file : *array) {
			if (!file || DefinesForm(file, a_form->GetFormID())) continue;
			if (IsOfficialOrUnofficialPatchFile(file)) continue;
			if (Rules::IsGeneratedPatch(file->GetFilename())) continue;
			return true;
		}
		return false;
	}

	inline bool HasGeneratedPatchOverride(const RE::TESForm* a_form)
	{
		const auto* array = a_form ? a_form->sourceFiles.array : nullptr;
		if (!array) return false;

		for (const auto* file : *array) {
			if (file && !DefinesForm(file, a_form->GetFormID()) && Rules::IsGeneratedPatch(file->GetFilename())) return true;
		}
		return false;
	}

	// A missing cell is handled the conservative (interior) way.
	inline bool IsBelowFloorCandidate(const RE::TESObjectREFR* a_ref, const RE::TESObjectCELL* a_cell, float a_z)
	{
		const bool interior = !a_cell || a_cell->IsInteriorCell();
		if (!Rules::IsBelowFloor(a_z, interior, false)) return false;
		// The source-file walk only runs for the few references that match on height.
		return Rules::IsBelowFloor(a_z, interior, interior && HasGeneratedPatchOverride(a_ref));
	}

	// "Plugin.esp|ID" matches on the defining plugin and the local ID. The load-order
	// prefix in the configured ID is ignored.
	inline bool IsFormExcluded(const RE::TESForm* a_form)
	{
		if (!a_form) return false;
		const auto formID = a_form->GetFormID();
		if (Config::EXCLUDED_FORMS.contains(formID)) return true;
		if (Config::EXCLUDED_PLUGIN_FORMS.empty()) return false;

		return std::ranges::any_of(ResolvedExclusions::Get().forms, [&](const auto& a_entry) {
			return Rules::IsSameLocalID(formID, a_entry.second) && DefinesForm(a_entry.first, formID);
		});
	}

	inline bool IsHardcodedExcludedRef(const RE::TESObjectREFR* a_ref)
	{
		if (!a_ref) return true;

		// Quest path guard: Double-Distilled Skooma reference in Windhelm theft quest.
		// This reference family may not carry reliable quest flags at runtime.
		constexpr RE::FormID kQuestRef_DoubleDistilledSkooma  = 0x0003F4BE;
		constexpr RE::FormID kQuestBase_DoubleDistilledSkooma = 0x0003F4BD;

		if (a_ref->GetFormID() == kQuestRef_DoubleDistilledSkooma) return true;
		if (const auto* base = a_ref->GetBaseObject()) {
			if (base->GetFormID() == kQuestBase_DoubleDistilledSkooma) return true;
		}

		return false;
	}
}
