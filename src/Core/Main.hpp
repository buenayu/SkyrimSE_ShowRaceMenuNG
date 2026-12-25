#pragma once

#include "DataHandler.hpp"
#include "SettingsIni.hpp"

#include "Utils/ModUtils.hpp"
#include "Utils/PapyrusUtils.hpp"

namespace SRMCore
{
	class ShowTextEntryFieldHook : public RE::GFxFunctionHandler
	{
	public:
		RE::GFxValue originalFunc;

		void Call(Params& params) override
		{
			RE::GFxValue result;
			RE::GFxValue thisVal = *params.thisPtr;
			originalFunc.Invoke("call", &result, &thisVal, 1);

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;

			const auto defaultName = ModUtils::GetGameSetting<std::string>("sPrisoner");
			const auto currentName = player->GetName();
			if (defaultName == currentName) return;

			RE::GFxValue gfxName(currentName);
			params.movie->SetVariable("_root.RaceSexMenuBaseInstance.RaceSexPanelsInstance._TextEntryField.TextInputInstance.text", gfxName);
		}
	};

	class Main
	{
	public:

		static void BackupProcess()
		{
			using namespace ModData;

			if (SettingsIni::bOverrideLimitedRaceMenu && OverrideRaceMenu()) return;

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;

			auto* race = player->GetRace();
			if (!race) return;

			std::lock_guard<std::mutex> lock(syncMutex);

			skillSet.clear();
			actorValueSnapshot.clear();
			attributesSnapshotReady = false;
			skillsSnapshotReady = false;
			playerLevelSnapshotReady = false;
			backupSessionReady = true;
			extraSet = {};
			extraSet.previousRace = race;
			extraSet.isVampire = (VampireKeyword && race->HasKeyword(VampireKeyword));

			BackupStats(player);

			if (SettingsIni::bHideHelmet) {
				if (auto* wornHelmet = player->GetWornArmor(RE::BIPED_MODEL::BipedObjectSlot::kHair)) {
					ModUtils::UnequipObject(player, wornHelmet->As<RE::TESBoundObject>());
					extraSet.backupHelmet = wornHelmet;
				}
			}

			if (SettingsIni::bFillPlayerName) FillPlayerName();

			if (debugVerboseMode > 1) TraceSnapshot(false);
		}

		static bool OverrideRaceMenu()
		{
			bool isLimitedRaceMenu = false;

			if (const auto ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME)) {
				RE::BSSpinLockGuard lock(ui->processMessagesLock);
				if (const auto menu = ui->GetMenu(RE::RaceSexMenu::MENU_NAME); menu) {
					if (!menu || !menu->uiMovie || !menu->uiMovie->GetVisible()) return false;

					RE::GFxValue bLimitedMenu;
					menu->uiMovie->GetVariable(&bLimitedMenu, "_root.RaceSexMenuBaseInstance.RaceSexPanelsInstance.bLimitedMenu");
					isLimitedRaceMenu = bLimitedMenu.GetBool();
				}
			}

			if (isLimitedRaceMenu) {
				RE::UIMessageQueue::GetSingleton()->AddMessage(RE::RaceSexMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kHide, nullptr);
				SKSE::GetTaskInterface()->AddTask([]() {
					RE::UIMessageQueue::GetSingleton()->AddMessage(RE::RaceSexMenu::MENU_NAME, RE::UI_MESSAGE_TYPE::kShow, nullptr);
				});
			}

			return isLimitedRaceMenu;
		}

		static void FillPlayerName()
		{
			if (const auto ui = RE::UI::GetSingleton(); ui && ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME)) {
				RE::BSSpinLockGuard lock(ui->processMessagesLock);
				if (const auto menu = ui->GetMenu(RE::RaceSexMenu::MENU_NAME); menu) {
					if (!menu || !menu->uiMovie || !menu->uiMovie->GetVisible()) return;

					RE::GFxValue panel;
					if (!menu->uiMovie->GetVariable(&panel, "_root.RaceSexMenuBaseInstance.RaceSexPanelsInstance")) return;

					auto* handler = new ShowTextEntryFieldHook();
					panel.GetMember("ShowTextEntryField", &handler->originalFunc);

					RE::GFxValue funcVal;
					menu->uiMovie->CreateFunction(&funcVal, handler);
					panel.SetMember("ShowTextEntryField", funcVal);
				}
			}
		}

		static void RestoreProcess()
		{
			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;

			std::lock_guard<std::mutex> lock(syncMutex);

			if (backupSessionReady) {
				if (extraSet.isVampire && SettingsIni::iVampireRaceSyncMode >= 1) SwitchToVampire();

				RestoreStats(player);

				if (SettingsIni::bUpdatePapyrusScripts) SetScriptValues();

				if (SettingsIni::bHideHelmet && extraSet.backupHelmet) {
					ModUtils::EquipObject(player, extraSet.backupHelmet->As<RE::TESBoundObject>());
				}

				if (debugVerboseMode > 1) TraceSnapshot(true);
			}

			skillSet.clear();
			actorValueSnapshot.clear();
			attributesSnapshotReady = false;
			skillsSnapshotReady = false;
			playerLevelSnapshotReady = false;
			backupSessionReady = false;
			extraSet = {};
		}

		static void SwitchRaceProcess()
		{
			std::lock_guard<std::mutex> lock(syncMutex);

			auto* ui = RE::UI::GetSingleton();
			if (!ui || !ui->IsMenuOpen("RaceSex Menu")) return;

			if (extraSet.isVampire) SwitchToVampire();
		}

	private:
		using Skill = RE::PlayerCharacter::PlayerSkills::Data::Skills::Skill;

		static RE::PlayerCharacter::PlayerSkills::Data* GetSkillsData(RE::PlayerCharacter* player)
		{
			if (REL::Module::IsVR()) {
				auto* runtime = player->GetVRInfoRuntimeData();
				return (runtime && runtime->skills) ? runtime->skills->data : nullptr;
			} else {
				auto& runtime = player->GetPlayerRuntimeData();
				return (runtime.skills) ? runtime.skills->data : nullptr;
			}
		}

		static void BackupStats(RE::PlayerCharacter* player)
		{
			if (!player) return;

			auto* actorAV = player->AsActorValueOwner();
			if (!actorAV) return;

			auto* playerBase = player->GetActorBase();
			if (!playerBase || !extraSet.previousRace) return;

			// Attribute snapshots are independent of SkillsData and skill thresholds.
			if (SettingsIni::bRestoreAttributes) {
				const float baseHealth = extraSet.previousRace->data.startingHealth + playerBase->actorData.healthOffset;
				const float baseStamina = extraSet.previousRace->data.startingStamina + playerBase->actorData.staminaOffset;
				const float baseMagicka = extraSet.previousRace->data.startingMagicka + playerBase->actorData.magickaOffset;

				actorValueSnapshot[RE::ActorValue::kHealth] = actorAV->GetBaseActorValue(RE::ActorValue::kHealth) - baseHealth;
				actorValueSnapshot[RE::ActorValue::kStamina] = actorAV->GetBaseActorValue(RE::ActorValue::kStamina) - baseStamina;
				actorValueSnapshot[RE::ActorValue::kMagicka] = actorAV->GetBaseActorValue(RE::ActorValue::kMagicka) - baseMagicka;
				attributesSnapshotReady =
					actorValueSnapshot.contains(RE::ActorValue::kHealth) &&
					actorValueSnapshot.contains(RE::ActorValue::kStamina) &&
					actorValueSnapshot.contains(RE::ActorValue::kMagicka);
			}

			auto* data = GetSkillsData(player);
			if (!data) {
				if (SettingsIni::bRestoreSkills || SettingsIni::bFixPlayerLevel) {
					logger::warn("BackupProcess: SkillsData is unavailable; skill and player-level restoration skipped.");
				}
				return;
			}

			if (SettingsIni::bRestoreSkills) {
				std::size_t validSkillCount = 0;
				for (std::uint32_t i = 0; i < Skill::kTotal; ++i) {
					auto skill = static_cast<Skill>(i);
					const float actorValueLevel = actorAV->GetBaseActorValue(SkillToActorValue(skill));
					const float skillDataLevel = data->skills[skill].level;
					const float xp = data->skills[skill].xp;
					const float threshold = data->skills[skill].levelThreshold;
					const bool valid = std::isfinite(actorValueLevel) &&
						std::isfinite(skillDataLevel) &&
						std::isfinite(xp);

					skillSet[skill] = {
						actorValueLevel,
						skillDataLevel,
						xp,
						threshold,
						(SettingsIni::bRestoreLegendaryLevels ? data->legendaryLevels[skill] : 0),
						valid
					};
					if (valid) ++validSkillCount;
					if (!valid) logger::warn("BackupProcess: Invalid snapshot for skill {} (AV level {:.2f}, SkillData level {:.2f}, xp {:.2f}); this skill will be skipped.",
						magic_enum::enum_name(skill), actorValueLevel, skillDataLevel, xp);
					if (!std::isfinite(threshold))
						logger::warn("BackupProcess: Skill {} has non-finite threshold {:.2f}; threshold will not be restored.",
							magic_enum::enum_name(skill), threshold);
				}

				skillsSnapshotReady = validSkillCount > 0;
				logger::info("BackupProcess: Captured {}/{} valid skill snapshots.", validSkillCount, static_cast<std::size_t>(Skill::kTotal));
			}

			if (SettingsIni::bFixPlayerLevel) {
				playerLevelSnapshot = { data->xp, data->levelThreshold };
				playerLevelSnapshotReady = data->levelThreshold > 0.0f;
				if (!playerLevelSnapshotReady) {
					logger::warn("BackupProcess: Player level threshold is invalid ({:.2f}); player-level restoration skipped.",
						data->levelThreshold);
				}
			}
		}

		static void RestoreStats(RE::PlayerCharacter* player)
		{
			if (!player) return;

			auto* actorAV = player->AsActorValueOwner();
			if (!actorAV) return;

			auto* data = GetSkillsData(player);
			auto* playerRace = player->GetRace();
			auto* playerBase = player->GetActorBase();

			if (SettingsIni::bRestoreAttributes && attributesSnapshotReady && playerRace && playerBase) {
				const float baseHealth = playerRace->data.startingHealth + playerBase->actorData.healthOffset;
				const float baseStamina = playerRace->data.startingStamina + playerBase->actorData.staminaOffset;
				const float baseMagicka = playerRace->data.startingMagicka + playerBase->actorData.magickaOffset;

				actorAV->SetBaseActorValue(RE::ActorValue::kHealth, actorValueSnapshot.at(RE::ActorValue::kHealth) + baseHealth);
				actorAV->SetBaseActorValue(RE::ActorValue::kStamina, actorValueSnapshot.at(RE::ActorValue::kStamina) + baseStamina);
				actorAV->SetBaseActorValue(RE::ActorValue::kMagicka, actorValueSnapshot.at(RE::ActorValue::kMagicka) + baseMagicka);
			}

			if (data && SettingsIni::bRestoreSkills && skillsSnapshotReady) {
				if (SettingsIni::bApplyRaceSkillBoosts && extraSet.previousRace && playerRace) {
					ComputeSkillBoosts(extraSet.previousRace, playerRace);
				}

				std::size_t restoredSkillCount = 0;
				for (auto& [skill, snap] : skillSet) {
					if (!snap.valid) continue;

					const auto av = SkillToActorValue(skill);
					actorAV->SetBaseActorValue(av, snap.actorValueLevel);
					data->skills[skill].level = snap.skillDataLevel;
					data->skills[skill].xp = snap.xp;
					// Zero is a meaningful snapshot value and must be restored too.
					if (std::isfinite(snap.levelThreshold)) {
						data->skills[skill].levelThreshold = snap.levelThreshold;
					}

					if (SettingsIni::bRestoreLegendaryLevels) {
						data->legendaryLevels[skill] = snap.legendaryLevels;
					}
					++restoredSkillCount;
					logger::info("RestoreProcess: Restored skill {} (AV level {:.2f}, SkillData level {:.2f}, XP {:.2f}, threshold {:.2f}).",
						magic_enum::enum_name(skill), snap.actorValueLevel, snap.skillDataLevel, snap.xp, snap.levelThreshold);
				}
				logger::info("RestoreProcess: Restored {}/{} skill snapshots.",
					restoredSkillCount, skillSet.size());
			}

			if (data && SettingsIni::bFixPlayerLevel && playerLevelSnapshotReady) {
				data->xp = playerLevelSnapshot.first;
				data->levelThreshold = playerLevelSnapshot.second;
			}
		}

		static RE::ActorValue SkillToActorValue(Skill a_skill)
		{
			for (auto& [skill, av] : kSkillAVTable)
				if (skill == a_skill) return av;
			return RE::ActorValue::kNone;
		}

		static Skill ActorValueToSkill(RE::ActorValue a_av)
		{
			for (auto& [skill, av] : kSkillAVTable)
				if (av == a_av) return skill;
			return Skill::kTotal;
		}

		static void ComputeSkillBoosts(RE::TESRace* previousRace, RE::TESRace* newRace)
		{
			if (!previousRace || !newRace) return;

			for (std::uint32_t i = 0; i < std::size(previousRace->data.skillBoosts); ++i) {
				auto& boost = previousRace->data.skillBoosts[i];
				auto av = boost.skill.get();
				if (av == RE::ActorValue::kNone) continue;

				auto skill = ActorValueToSkill(av);
				if (skill == Skill::kTotal) continue;

				if (auto it = skillSet.find(skill); it != skillSet.end()) {
					it->second.actorValueLevel -= static_cast<float>(boost.bonus);
					it->second.skillDataLevel -= static_cast<float>(boost.bonus);
				}
			}

			for (std::uint32_t i = 0; i < std::size(newRace->data.skillBoosts); ++i) {
				auto& boost = newRace->data.skillBoosts[i];
				auto av = boost.skill.get();
				if (av == RE::ActorValue::kNone) continue;

				auto skill = ActorValueToSkill(av);
				if (skill == Skill::kTotal) continue;

				if (auto it = skillSet.find(skill); it != skillSet.end()) {
					it->second.actorValueLevel += static_cast<float>(boost.bonus);
					it->second.skillDataLevel += static_cast<float>(boost.bonus);
				}
			}
		}

		static void SetScriptValues()
		{
			using namespace ModData;

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;

			auto* newRace = player->GetRace();
			if (!newRace) return;

			if (auto* werewolfQuest = TESdataHandler->LookupForm(0x4B2D9, "Skyrim.esm")) {
				if (auto scriptObj = PapyrusUtils::GetObject(werewolfQuest, "companionshousekeepingscript")) {
					PapyrusUtils::SetProperty(scriptObj, "PlayerOriginalRace", newRace);
				}
			}

			if (auto* vampireQuest = TESdataHandler->LookupForm(0x71D2, "Dawnguard.esm")) {
				if (auto scriptObj = PapyrusUtils::GetObject(vampireQuest, "DLC1VampireTrackingQuest")) {
					PapyrusUtils::SetProperty(scriptObj, "playerRace", newRace);
				}
			}
		}

		static void SwitchToVampire()
		{
			using namespace ModData;

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) return;

			auto* newRace = player->GetRace();
			if (!newRace || newRace->HasKeyword(VampireKeyword)) return;

			for (auto* race : RE::TESDataHandler::GetSingleton()->GetFormArray<RE::TESRace>()) {
				if (!race || race->morphRace != newRace || !race->HasKeyword(ModData::VampireKeyword)) continue;
				if (!race->morphRace->GetPlayable()) continue;

				player->SwitchRace(race, true);

				break;
			}
		}

		static void TraceSnapshot(bool restore)
		{
			const char* phase = restore ? "RESTORE" : "BACKUP";

			TRACE("=== {} SNAPSHOT BEGIN ===", phase);

			// --- Actor Values ---
			TRACE("[{}] Actor Values:", phase);
			for (auto& [av, value] : actorValueSnapshot)
			{
				TRACE("  ActorValue({}) : {:.2f}", static_cast<std::underlying_type_t<RE::ActorValue>>(av), value);
			}

			// --- Skills ---
			TRACE("[{}] Skills:", phase);
			for (auto& [skill, snap] : skillSet)
			{
				TRACE("  {:>12} | AV level: {:>6.2f} | SkillData level: {:>6.2f} | xp: {:>8.2f} | threshold: {:>8.2f} | legendary: {}",
					magic_enum::enum_name(skill), snap.actorValueLevel, snap.skillDataLevel, snap.xp, snap.levelThreshold, snap.legendaryLevels);
			}

			// --- Player Level ---
			TRACE("[{}] Player Level XP        : {:.2f}", phase, playerLevelSnapshot.first);
			TRACE("[{}] Player Level Threshold : {:.2f}", phase, playerLevelSnapshot.second);

			// --- Extra ---
			TRACE("[{}] Previous Race : {}", phase, extraSet.previousRace ? extraSet.previousRace->GetFormEditorID() : "null");
			TRACE("[{}] Is Vampire    : {}", phase, extraSet.isVampire);

			TRACE("=== {} SNAPSHOT END ===", phase);
		}

		struct SkillAVPair
		{
			Skill skill;
			RE::ActorValue av;
		};

		static constexpr std::array<SkillAVPair, 18> kSkillAVTable = {{
			{ Skill::kOneHanded,   RE::ActorValue::kOneHanded   },
			{ Skill::kTwoHanded,   RE::ActorValue::kTwoHanded   },
			{ Skill::kArchery,     RE::ActorValue::kArchery     },
			{ Skill::kBlock,       RE::ActorValue::kBlock       },
			{ Skill::kSmithing,    RE::ActorValue::kSmithing    },
			{ Skill::kHeavyArmor,  RE::ActorValue::kHeavyArmor  },
			{ Skill::kLightArmor,  RE::ActorValue::kLightArmor  },
			{ Skill::kPickpocket,  RE::ActorValue::kPickpocket  },
			{ Skill::kLockpicking, RE::ActorValue::kLockpicking },
			{ Skill::kSneak,       RE::ActorValue::kSneak       },
			{ Skill::kAlchemy,     RE::ActorValue::kAlchemy     },
			{ Skill::kSpeech,      RE::ActorValue::kSpeech      },
			{ Skill::kAlteration,  RE::ActorValue::kAlteration  },
			{ Skill::kConjuration, RE::ActorValue::kConjuration },
			{ Skill::kDestruction, RE::ActorValue::kDestruction },
			{ Skill::kIllusion,    RE::ActorValue::kIllusion    },
			{ Skill::kRestoration, RE::ActorValue::kRestoration },
			{ Skill::kEnchanting,  RE::ActorValue::kEnchanting  }
		}};

		struct SkillSnapshot
		{
			float actorValueLevel = 0.0f;
			float skillDataLevel = 0.0f;
			float xp = 0.0f;
			float levelThreshold = 0.0f;
			std::uint32_t legendaryLevels = 0;
			bool valid = true;
		};

		struct ExtraSnapshot
		{
			RE::TESRace* previousRace = nullptr;
			RE::TESObjectARMO* backupHelmet = nullptr;
			bool isVampire = false;
		};

		inline static std::mutex syncMutex;
		inline static std::unordered_map<Skill, SkillSnapshot> skillSet;
		inline static std::unordered_map<RE::ActorValue, float> actorValueSnapshot;
		inline static std::pair<float, float> playerLevelSnapshot;
		inline static ExtraSnapshot extraSet;
		inline static bool attributesSnapshotReady = false;
		inline static bool skillsSnapshotReady = false;
		inline static bool playerLevelSnapshotReady = false;
		inline static bool backupSessionReady = false;
	};
}
