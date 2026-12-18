// Copyright 2022 Convai Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ConvaiDefinitions.h"

/**
 * Finds whether a Convai character's body is male or female. MetaHuman Creator bodies carry no gender a running game
 * can read, so the character's voice, from the voice list the API serves at tts/get_available_voices, fills in when
 * the body mesh's name gives none.
 */
namespace ConvaiVoiceGender
{
	/**
	 * Reads a tts/get_available_voices response into a map from lower-case voice name and voice value to gender.
	 * Voices whose gender is neither male nor female are left out. Returns false when the JSON is not an object.
	 */
	CONVAI_API bool ParseVoiceGenders(const FString& Json, TMap<FString, EConvaiBodyGender>& OutGenders);

	/**
	 * The gender a body mesh's name gives, read the way Convai's MetaHuman animation Blueprints always have: a name
	 * starting with m is male and one starting with f is female. Auto for any other name, such as MetaHuman Creator's
	 * SKM_<Name>_BodyMesh.
	 */
	CONVAI_API EConvaiBodyGender GenderFromMeshName(const FString& MeshName);

	/**
	 * The gender to animate: Body Gender when it is Male or Female, otherwise the body mesh's name when it gives one,
	 * otherwise the voice's gender. Auto when none of them is known.
	 */
	CONVAI_API EConvaiBodyGender Resolve(EConvaiBodyGender Setting, EConvaiBodyGender MeshNameGender, EConvaiBodyGender VoiceGender);

	/**
	 * Whether a newly chosen character should have its body gender detected from its voice: when Body Gender is Auto,
	 * or was itself set from the previous character's voice. A gender chosen by hand is kept.
	 */
	CONVAI_API bool ShouldDetectForCharacter(EConvaiBodyGender Setting, bool bSettingFromVoice);

	/**
	 * Whether a detected voice gender may be applied: when it is known, Body Gender and its from-voice flag are still
	 * what they were when the detection started (anything set since then wins), and it would change something.
	 */
	CONVAI_API bool ShouldApplyDetectedGender(EConvaiBodyGender FoundGender, EConvaiBodyGender SettingAtRequest,
		bool bFromVoiceAtRequest, EConvaiBodyGender SettingNow, bool bFromVoiceNow);

	/**
	 * Calls OnDone on the game thread with the gender of VoiceType (a voice value or name), or Auto when it is unknown
	 * or the list cannot be fetched. The list is fetched once and shared by every character.
	 */
	void RequestVoiceGender(const FString& VoiceType, TFunction<void(EConvaiBodyGender)> OnDone);

	/**
	 * Calls OnDone on the game thread with the gender of the voice CharacterID uses, or Auto when the character or its
	 * voice's gender cannot be read. Needs no world, so the editor can call it for a component template.
	 */
	void RequestCharacterVoiceGender(const FString& CharacterID, TFunction<void(EConvaiBodyGender)> OnDone);
}
