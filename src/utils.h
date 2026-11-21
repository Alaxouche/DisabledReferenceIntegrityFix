#pragma once

#include "config.h"

namespace DisabledReferenceIntegrityFix
{
	inline const char* FormSourceFile(const RE::TESForm* a_form)
	{
		if (!a_form) return "<null>";
		if (const auto* file = a_form->GetFile(-1)) return file->fileName;
		if (const auto* file = a_form->GetFile(0))  return file->fileName;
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

	inline bool IsModExcludedByName(std::string_view a_fileName)
	{
		if (a_fileName.empty()) return false;
		std::string lowerName(a_fileName);
		for (auto& c : lowerName)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		return Config::EXCLUDED_MODS.contains(lowerName);
	}

	inline bool IsFormFromExcludedMod(const RE::TESForm* a_form)
	{
		if (!a_form) return false;
		if (Config::EXCLUDED_MODS.empty()) return false;
		if (const auto* lastFile = a_form->GetFile(-1)) {
			if (IsModExcludedByName(lastFile->fileName)) return true;
		}
		if (const auto* file0 = a_form->GetFile(0)) {
			if (IsModExcludedByName(file0->fileName)) return true;
		}
		return false;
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

		std::string name(a_file->GetFilename());
		for (auto& c : name)
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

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

	// True when a plugin other than the one that first defined this record, and
	// other than the official masters / Unofficial Patch, has overridden it.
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
		if (!a_form) return false;
		const auto* array = a_form->sourceFiles.array;
		if (!array || array->size() < 2) return false;

		for (std::uint32_t i = 1; i < array->size(); ++i) {
			if (!IsOfficialOrUnofficialPatchFile((*array)[i])) return true;
		}
		return false;
	}

	// Interior cells have no worldspace floor. Mods legitimately build dungeons
	// below Z = -30000 (a very long fall into a well, for instance), so "anything
	// at or below -30000" would disable real, playable geometry there. In an
	// interior we only treat the exact parking height used by "disable this
	// object" edits as a mis-disabled reference. A missing cell is handled the
	// conservative (interior) way.
	constexpr float Z_INTERIOR_PARKING_TOLERANCE = 1.0f;

	inline bool IsBelowFloorCandidate(const RE::TESObjectCELL* a_cell, float a_z)
	{
		if (!a_cell || a_cell->IsInteriorCell())
			return std::fabs(a_z - Config::Z_FLOOR) <= Z_INTERIOR_PARKING_TOLERANCE;
		return a_z <= Config::Z_FLOOR;
	}

	inline bool IsFormIDExcluded(RE::FormID a_formID)
	{
		return Config::EXCLUDED_FORMS.contains(a_formID) || IsResolvedFormExcluded(a_formID);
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
