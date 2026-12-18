// Copyright 2022 Convai Inc. All Rights Reserved.

#include "ConvaiVoiceGender.h"
#include "ConvaiUtils.h"
#include "Dom/JsonObject.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "RestAPI/ConvaiURL.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Utility/Log/ConvaiLogger.h"

DEFINE_LOG_CATEGORY_STATIC(ConvaiVoiceGenderLog, Log, All);

namespace
{
	EConvaiBodyGender GenderFromString(const FString& Gender)
	{
		if (Gender.Equals(TEXT("male"), ESearchCase::IgnoreCase))
		{
			return EConvaiBodyGender::Male;
		}
		if (Gender.Equals(TEXT("female"), ESearchCase::IgnoreCase))
		{
			return EConvaiBodyGender::Female;
		}
		return EConvaiBodyGender::Auto;
	}

	/** The voice list, fetched once per process. Only touched on the game thread. */
	struct FVoiceGenderCache
	{
		enum class EState : uint8 { NotFetched, Fetching, Fetched };

		EState State = EState::NotFetched;
		TMap<FString, EConvaiBodyGender> Genders;
		TArray<TPair<FString, TFunction<void(EConvaiBodyGender)>>> Waiting;

		EConvaiBodyGender Find(const FString& VoiceType) const
		{
			const EConvaiBodyGender* Gender = Genders.Find(VoiceType.ToLower());
			return Gender ? *Gender : EConvaiBodyGender::Auto;
		}

		void Finish(bool bFetched)
		{
			// A failed fetch is tried again by the next request rather than remembered.
			State = bFetched ? EState::Fetched : EState::NotFetched;
			TArray<TPair<FString, TFunction<void(EConvaiBodyGender)>>> Callbacks = MoveTemp(Waiting);
			for (TPair<FString, TFunction<void(EConvaiBodyGender)>>& Callback : Callbacks)
			{
				Callback.Value(bFetched ? Find(Callback.Key) : EConvaiBodyGender::Auto);
			}
		}
	};

	FVoiceGenderCache& Cache()
	{
		static FVoiceGenderCache Instance;
		return Instance;
	}
}

bool ConvaiVoiceGender::ParseVoiceGenders(const FString& Json, TMap<FString, EConvaiBodyGender>& OutGenders)
{
	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		return false;
	}

	// { "<provider>": [ { "<voice name>": { "voice_value": "...", "gender": "Male" } }, ... ], ... }
	for (const auto& Provider : Root->Values)
	{
		const TArray<TSharedPtr<FJsonValue>>* Voices;
		if (!Provider.Value.IsValid() || !Provider.Value->TryGetArray(Voices))
		{
			continue;
		}
		for (const TSharedPtr<FJsonValue>& VoiceValue : *Voices)
		{
			const TSharedPtr<FJsonObject>* VoiceObject;
			if (!VoiceValue.IsValid() || !VoiceValue->TryGetObject(VoiceObject))
			{
				continue;
			}
			for (const auto& Voice : (*VoiceObject)->Values)
			{
				const TSharedPtr<FJsonObject>* Details;
				if (!Voice.Value.IsValid() || !Voice.Value->TryGetObject(Details))
				{
					continue;
				}
				FString Gender;
				(*Details)->TryGetStringField(TEXT("gender"), Gender);
				const EConvaiBodyGender ParsedGender = GenderFromString(Gender);
				if (ParsedGender == EConvaiBodyGender::Auto)
				{
					continue;
				}
				// FJsonObject keys are FString before UE 5.8 and a shared string from 5.8; both convert from TCHAR*.
				OutGenders.Add(FString(*Voice.Key).ToLower(), ParsedGender);
				FString VoiceId;
				if ((*Details)->TryGetStringField(TEXT("voice_value"), VoiceId) && !VoiceId.IsEmpty())
				{
					OutGenders.Add(VoiceId.ToLower(), ParsedGender);
				}
			}
		}
	}
	return true;
}

EConvaiBodyGender ConvaiVoiceGender::GenderFromMeshName(const FString& MeshName)
{
	if (MeshName.StartsWith(TEXT("m"), ESearchCase::IgnoreCase))
	{
		return EConvaiBodyGender::Male;
	}
	if (MeshName.StartsWith(TEXT("f"), ESearchCase::IgnoreCase))
	{
		return EConvaiBodyGender::Female;
	}
	return EConvaiBodyGender::Auto;
}

EConvaiBodyGender ConvaiVoiceGender::Resolve(EConvaiBodyGender Setting, EConvaiBodyGender MeshNameGender, EConvaiBodyGender VoiceGender)
{
	if (Setting != EConvaiBodyGender::Auto)
	{
		return Setting;
	}
	return MeshNameGender != EConvaiBodyGender::Auto ? MeshNameGender : VoiceGender;
}

bool ConvaiVoiceGender::ShouldDetectForCharacter(EConvaiBodyGender Setting, bool bSettingFromVoice)
{
	return Setting == EConvaiBodyGender::Auto || bSettingFromVoice;
}

bool ConvaiVoiceGender::ShouldApplyDetectedGender(EConvaiBodyGender FoundGender, EConvaiBodyGender SettingAtRequest,
	bool bFromVoiceAtRequest, EConvaiBodyGender SettingNow, bool bFromVoiceNow)
{
	const bool bUnchangedSinceRequest = SettingNow == SettingAtRequest && bFromVoiceNow == bFromVoiceAtRequest;
	const bool bAlreadyApplied = SettingNow == FoundGender && bFromVoiceNow;
	return FoundGender != EConvaiBodyGender::Auto && bUnchangedSinceRequest && !bAlreadyApplied;
}

void ConvaiVoiceGender::RequestVoiceGender(const FString& VoiceType, TFunction<void(EConvaiBodyGender)> OnDone)
{
	check(IsInGameThread());
	FVoiceGenderCache& VoiceCache = Cache();
	if (VoiceType.IsEmpty())
	{
		OnDone(EConvaiBodyGender::Auto);
		return;
	}
	if (VoiceCache.State == FVoiceGenderCache::EState::Fetched)
	{
		OnDone(VoiceCache.Find(VoiceType));
		return;
	}
	VoiceCache.Waiting.Emplace(VoiceType, MoveTemp(OnDone));
	if (VoiceCache.State == FVoiceGenderCache::EState::Fetching)
	{
		return;
	}

	const TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	if (AuthHeaderAndKey.Value.IsEmpty())
	{
		VoiceCache.Finish(false);
		return;
	}

	VoiceCache.State = FVoiceGenderCache::EState::Fetching;
	const FHttpRequestRef Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(UConvaiURL::GetFullURL(TEXT("tts/get_available_voices"), false));
	Request->SetVerb(TEXT("GET"));
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeaderAndKey.Key, AuthHeaderAndKey.Value);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->OnProcessRequestComplete().BindLambda([](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
	{
		FVoiceGenderCache& DoneCache = Cache();
		const bool bOk = bSucceeded && Response.IsValid() && EHttpResponseCodes::IsOk(Response->GetResponseCode())
			&& ParseVoiceGenders(Response->GetContentAsString(), DoneCache.Genders);
		if (!bOk)
		{
			CONVAI_LOG(ConvaiVoiceGenderLog, Warning, TEXT("Could not read the voice list, so voice genders are unknown (HTTP %d)"),
				Response.IsValid() ? Response->GetResponseCode() : 0);
		}
		DoneCache.Finish(bOk);
	});
	if (!Request->ProcessRequest())
	{
		VoiceCache.Finish(false);
	}
}

void ConvaiVoiceGender::RequestCharacterVoiceGender(const FString& CharacterID, TFunction<void(EConvaiBodyGender)> OnDone)
{
	check(IsInGameThread());
	const TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	if (CharacterID.IsEmpty() || AuthHeaderAndKey.Value.IsEmpty())
	{
		OnDone(EConvaiBodyGender::Auto);
		return;
	}

	FString Body;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Body);
	Writer->WriteObjectStart();
	Writer->WriteValue(TEXT("charID"), CharacterID);
	Writer->WriteObjectEnd();
	Writer->Close();

	const FHttpRequestRef Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(UConvaiURL::GetFullURL(TEXT("character/get"), false));
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeaderAndKey.Key, AuthHeaderAndKey.Value);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->SetContentAsString(Body);
	Request->OnProcessRequestComplete().BindLambda([OnDone](FHttpRequestPtr, FHttpResponsePtr Response, bool bSucceeded)
	{
		FString VoiceType;
		TSharedPtr<FJsonObject> Root;
		if (bSucceeded && Response.IsValid() && EHttpResponseCodes::IsOk(Response->GetResponseCode())
			&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Response->GetContentAsString()), Root) && Root.IsValid())
		{
			Root->TryGetStringField(TEXT("voice_type"), VoiceType);
		}
		if (VoiceType.IsEmpty())
		{
			CONVAI_LOG(ConvaiVoiceGenderLog, Warning, TEXT("Could not read the character's voice, so its body gender is unknown (HTTP %d)"),
				Response.IsValid() ? Response->GetResponseCode() : 0);
			OnDone(EConvaiBodyGender::Auto);
			return;
		}
		RequestVoiceGender(VoiceType, OnDone);
	});
	if (!Request->ProcessRequest())
	{
		OnDone(EConvaiBodyGender::Auto);
	}
}
