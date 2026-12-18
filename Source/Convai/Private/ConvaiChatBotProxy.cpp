// Copyright 2022 Convai Inc. All Rights Reserved.

#include "ConvaiChatBotProxy.h"
#include "Utility/ConvaiEngineCompat.h"
#include "Sound/SoundWave.h"
#include "../Convai.h"
#include "ConvaiDefinitions.h"
#include "ConvaiUtils.h"
#include "Containers/UnrealString.h"
#include "Sound/SoundWave.h"
#include "Misc/Base64.h"
#include "Engine.h"
#include "JsonObjectConverter.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "RestAPI/ConvaiAPIBase.h"
#include "RestAPI/ConvaiURL.h"

#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "TextureResource.h"
#include "Engine/Texture2D.h"

// JSON field name macro for UE 5.4+ TCHAR requirement
#if ENGINE_MAJOR_VERSION >= 5 && ENGINE_MINOR_VERSION >= 4
#define JSON_FIELD(name) TEXT(name)
#else
#define JSON_FIELD(name) name
#endif

DEFINE_LOG_CATEGORY(ConvaiBotHttpLog);

namespace ConvaiChatBotProxyPrivate
{
	/**
	 * A voice reply carries megabytes of base64 audio, and these logs reach ConvaiLogs in packaged
	 * builds too. A long body logs as its length and a prefix that stops before the audio field.
	 */
	FString BodyForLog(const FString& Body)
	{
		constexpr int32 MaxLoggedChars = 512;
		if (Body.Len() <= MaxLoggedChars)
		{
			return Body;
		}

		FString Prefix = Body.Left(MaxLoggedChars);
		const int32 AudioField = Prefix.Find(TEXT("\"audio\""), ESearchCase::CaseSensitive);
		if (AudioField != INDEX_NONE)
		{
			Prefix = Prefix.Left(AudioField);
		}
		return FString::Printf(TEXT("%s... (%d chars)"), *Prefix, Body.Len());
	}

	void AddURLPair(FString& Data, const FString& Param, const FString& Value)
	{
		Data += ("&" + Param + "=" + FGenericPlatformHttp::UrlEncode(Value));
	}

	TArray<uint8> GetResponseFromAudioBody(const FString& CharID, const FString& SessionID, bool VoiceResponse, bool Classification, const TArray<FString>& ClassLabels, const TArray<uint8>& monoWavBytes)
	{
		FString responseLevel = "5";

		// prepare request content data
		FString a = "\r\n--blahblahsomeboundary\r\n";
		FString b = "Content-Disposition: form-data; name=\"charID\"\r\n\r\n";
		// charID

		FString c = "\r\n--blahblahsomeboundary\r\n";
		FString d = "Content-Disposition: form-data; name=\"sessionID\"\r\n\r\n";
		// sessionID

		FString e = "\r\n--blahblahsomeboundary\r\n";
		FString f = "Content-Disposition: form-data; name=\"responseLevel\"\r\n\r\n";
		// responseLevel

		FString g = "\r\n--blahblahsomeboundary\r\n";
		FString h = "Content-Disposition: form-data; name=\"voiceResponse\"\r\n\r\n";
		// voiceResponse

		FString i = "\r\n--blahblahsomeboundary\r\n";
		FString j = "Content-Disposition: form-data; name=\"classification\"\r\n\r\n";
		// classification

		FString k = "\r\n--blahblahsomeboundary\r\n";
		FString l = "Content-Disposition: form-data; name=\"classLabels\"\r\n\r\n";
		// classificationLabels

		FString m = "\r\n--blahblahsomeboundary\r\n";
		FString n = "Content-Disposition: form-data; name=\"file\";  filename=\"out.wav\"\r\n\r\n";

		// UpFileRawData
		FString o = "\r\n--blahblahsomeboundary--\r\n";

		TArray<uint8> data;
		data.Append((uint8 *)TCHAR_TO_UTF8(*a), a.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*b), b.Len());
		ConvaiMultipart::AppendUtf8(data, CharID);

		data.Append((uint8 *)TCHAR_TO_UTF8(*c), c.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*d), d.Len());
		ConvaiMultipart::AppendUtf8(data, SessionID);

		data.Append((uint8 *)TCHAR_TO_UTF8(*e), e.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*f), f.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*responseLevel), responseLevel.Len());

		data.Append((uint8 *)TCHAR_TO_UTF8(*g), g.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*h), h.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(VoiceResponse ? *FString("True") : *FString("False")), VoiceResponse ? 4 : 5);

		data.Append((uint8 *)TCHAR_TO_UTF8(*i), i.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*j), j.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(Classification ? *FString("True") : *FString("False")), Classification ? 4 : 5);

		if (Classification && ClassLabels.Num() > 0)
		{
			FString ClassLabelsStr = FString::Join(ClassLabels, *FString(","));
			data.Append((uint8 *)TCHAR_TO_UTF8(*k), k.Len());
			data.Append((uint8 *)TCHAR_TO_UTF8(*l), l.Len());
			ConvaiMultipart::AppendUtf8(data, ClassLabelsStr);
		}

		data.Append((uint8 *)TCHAR_TO_UTF8(*m), m.Len());
		data.Append((uint8 *)TCHAR_TO_UTF8(*n), n.Len());
		data.Append(monoWavBytes);

		data.Append((uint8 *)TCHAR_TO_UTF8(*o), o.Len());
		return data;
	}

	bool DecodeImage(const TArray<uint8>& ImageData, const FString& URL, TArray<uint8>& OutBGRA, int32& OutWidth, int32& OutHeight)
	{
		IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(FName("ImageWrapper"));

		// The bytes decide: a URL's "extension" can be a query string or missing altogether.
		EImageFormat ImageFormat = ImageWrapperModule.DetectImageFormat(ImageData.GetData(), ImageData.Num());
		if (ImageFormat == EImageFormat::Invalid)
		{
			const FString FileExtension = FPaths::GetExtension(URL);
			if (FileExtension.Equals("jpg", ESearchCase::IgnoreCase) || FileExtension.Equals("jpeg", ESearchCase::IgnoreCase))
			{
				ImageFormat = EImageFormat::JPEG;
			}
			else if (FileExtension.Equals("png", ESearchCase::IgnoreCase))
			{
				ImageFormat = EImageFormat::PNG;
			}
			else if (FileExtension.Equals("bmp", ESearchCase::IgnoreCase))
			{
				ImageFormat = EImageFormat::BMP;
			}
		}

		if (ImageFormat == EImageFormat::Invalid)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not detect Image format - Assuming PNG"));
			ImageFormat = EImageFormat::PNG;
		}

		const TSharedPtr<IImageWrapper> ImageWrapper = ImageWrapperModule.CreateImageWrapper(ImageFormat);
		if (!ImageWrapper.IsValid())
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("ImageWrapper is not valid"));
			return false;
		}

		if (!ImageWrapper->SetCompressed(ImageData.GetData(), ImageData.Num()))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Image data was not in the expected form - expected: %d"), static_cast<int32>(ImageFormat));
			return false;
		}

		if (!ImageWrapper->GetRaw(ERGBFormat::BGRA, 8, OutBGRA))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("ImageWrapper->GetRaw was not successful"));
			return false;
		}

		OutWidth = static_cast<int32>(ImageWrapper->GetWidth());
		OutHeight = static_cast<int32>(ImageWrapper->GetHeight());
		return true;
	}
}

namespace
{
	using ConvaiChatBotProxyPrivate::AddURLPair;
	using ConvaiChatBotProxyPrivate::BodyForLog;

	// Define URL functions for all endpoints
	static FString GetResponseURL() { return UConvaiURL::GetFullURL(TEXT("character/getResponse/"), false); }
	static FString GetResponseFromAudioURL() { return UConvaiURL::GetFullURL(TEXT("character/getResponse"), false); }
	static FString CreateCharacterURL() { return UConvaiURL::GetFullURL(TEXT("character/create"), false); }
	static FString UpdateCharacterURL() { return UConvaiURL::GetFullURL(TEXT("character/update"), false); }
	static FString GetCharacterDetailsURL() { return UConvaiURL::GetFullURL(TEXT("character/get"), false); }
	static FString ListCharactersURL() { return UConvaiURL::GetFullURL(TEXT("character/list"), false); }
	static FString GetActionResponseURL() { return UConvaiURL::GetFullURL(TEXT("character/getActionResponse"), false); }
	static FString GetAvailableVoicesURL() { return UConvaiURL::GetFullURL(TEXT("tts/get_available_voices"), false); }
}

UConvaiChatBotQueryProxy *UConvaiChatBotQueryProxy::CreateChatBotQueryProxy(UObject *WorldContextObject,
																			FString UserQuery,
																			bool VoiceResponse,
																			FString CharID,
																			FString SessionID,
																			bool Classification,
																			TArray<FString> ClassLabels)
{
	UConvaiChatBotQueryProxy *Proxy = NewObject<UConvaiChatBotQueryProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = GetResponseURL();
	Proxy->UserQuery = UserQuery;
	Proxy->VoiceResponse = VoiceResponse;
	Proxy->CharID = CharID;
	Proxy->SessionID = SessionID;

	Proxy->Classification = Classification;
	Proxy->ClassLabels = ClassLabels;
	return Proxy;
}

void UConvaiChatBotQueryProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (
		!UConvaiFormValidation::ValidateAuthKey(AuthKey) || !UConvaiFormValidation::ValidateInputText(UserQuery) || !UConvaiFormValidation::ValidateCharacterID(CharID) || !UConvaiFormValidation::ValidateSessionID(SessionID))
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotQueryProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/x-www-form-urlencoded"));

	// Prepare x-www-form-urlencoded data
	FString Data;
	AddURLPair(Data, "charID", CharID);
	AddURLPair(Data, "sessionID", SessionID);
	AddURLPair(Data, "responseLevel", FString("5"));
	AddURLPair(Data, "voiceResponse", VoiceResponse ? FString("True") : FString("False"));
	AddURLPair(Data, "userText", UserQuery);
	AddURLPair(Data, "classification", Classification ? FString("True") : FString("False"));
	AddURLPair(Data, "classLabels", FString::Join(ClassLabels, *FString(",")));

	Request->SetContentAsString(Data);

	//// prepare json data
	// FString JsonString;
	// TSharedRef<TJsonWriter<TCHAR>> JsonWriter = TJsonWriterFactory<TCHAR>::Create(&JsonString);

	// JsonWriter->WriteObjectStart();
	// JsonWriter->WriteValue("charID", CharID);
	////JsonWriter->WriteValue("api_key", API_key);
	// JsonWriter->WriteValue("sessionID", SessionID);
	////JsonWriter->WriteValue("responseLevel", FString("5"));
	////if (VoiceResponse)
	// JsonWriter->WriteValue("voiceResponse", VoiceResponse);
	// JsonWriter->WriteValue("userText", UserQuery);

	// JsonWriter->WriteObjectEnd();
	// JsonWriter->Close();

	// Request->SetContentAsString(JsonString);

	// int Count = Request->GetContent().Num();
	// const uint8* In = Request->GetContent().GetData();
	// FString Result;
	// Result.Empty();

	// while (Count)
	//{
	//	int16 Value = *In;

	//	Result += TCHAR(Value);

	//	++In;
	//	Count--;
	//}

	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Content: %s"), *JsonString);
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Content: %s"), *Result);

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotQueryProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, Response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP Response: %s"), *Response);

	TSharedPtr<FJsonValue> JsonValue;
	// Create a reader pointer to read the json data
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);
	const TSharedPtr<FJsonObject>* Json = nullptr;

	FString AudioContentString, SampleRateStr;
	if (FJsonSerializer::Deserialize(Reader, JsonValue) && JsonValue->TryGetObject(Json))
	{
		if (!(*Json)->TryGetStringField(JSON_FIELD("text"), BotText))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Response has no text field, Response:%s"), *BodyForLog(Response));
			failed();
			return;
		}
		NewSessionID = (*Json)->GetStringField(JSON_FIELD("sessionID"));
		if (VoiceResponse)
		{
			AudioContentString = (*Json)->GetStringField(JSON_FIELD("audio"));
			SampleRateStr = (*Json)->GetStringField(JSON_FIELD("sample_rate"));
			TArray<uint8> OutByteArray;
			if (!FBase64::Decode(AudioContentString, OutByteArray))
			{
				CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not decode audio content, Response:%s"), *BodyForLog(Response));
				failed();
				return;
			}

			// this->AudioContent = UConvaiUtils::PCMDataToSoundWav(OutByteArray, 1, FCString::Atoi(*SampleRateStr));
			this->AudioContent = UConvaiUtils::WavDataToSoundWave(OutByteArray);

			if (this->AudioContent == nullptr)
			{
				CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to decode response content to a sound wave"));
				failed();
				return;
			}
		}

		if (BotText.Len() == 0 || NewSessionID.Len() == 0 || (AudioContentString.Len() == 0 && VoiceResponse))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("One or more expected inputs was not received, Response:%s"), *BodyForLog(Response));
			// failed();
			// return;
		}
		// Find classified actions in response
		ClassifiedAction = "";
		if (Classification)
		{
			ClassifiedAction = (*Json)->GetStringField(JSON_FIELD("tag"));
		}
	}
	else
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Response is not a Json object, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	success();
}

void UConvaiChatBotQueryProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(AudioContent, BotText, NewSessionID, ClassifiedAction);
	finish();
}

void UConvaiChatBotQueryProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(AudioContent, BotText, NewSessionID, ClassifiedAction);
	finish();
}

void UConvaiChatBotQueryProxy::finish()
{
}

UConvaiChatBotQueryFromAudioProxy *UConvaiChatBotQueryFromAudioProxy::CreateChatBotQueryFromAudioProxy(
	UObject *WorldContextObject,
	FString Filename,
	bool VoiceResponse,
	FString CharID,
	FString SessionID,
	bool Classification,
	TArray<FString> ClassLabels)
{
	UConvaiChatBotQueryFromAudioProxy *Proxy = NewObject<UConvaiChatBotQueryFromAudioProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = GetResponseFromAudioURL();

	if (!FPaths::FileExists(Filename))
	{
		// check if the file is relative to the save/BouncedWavFiles directory
		FString SaveDir = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir());
		Filename = FPaths::Combine(SaveDir, FString("BouncedWavFiles"), Filename);
		if (!FPaths::FileExists(Filename))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("File does not exist!, %s"), *Filename);
			// A null proxy would fire neither pin; Activate fails the empty payload once they are bound.
			return Proxy;
		}
	}

	// Read the file into a byte array
	FFileHelper::LoadFileToArray(Proxy->Payload, *Filename, 0);

	Proxy->VoiceResponse = VoiceResponse;
	Proxy->CharID = CharID;
	Proxy->SessionID = SessionID;

	Proxy->Classification = Classification;
	Proxy->ClassLabels = ClassLabels;

	return Proxy;
}

UConvaiChatBotQueryFromAudioProxy *UConvaiChatBotQueryFromAudioProxy::CreateChatBotQueryFromSoundWavProxy(
	UObject *WorldContextObject,
	USoundWave *SoundWave,
	bool VoiceResponse,
	FString CharID,
	FString SessionID,
	bool Classification,
	TArray<FString> ClassLabels)
{
	UConvaiChatBotQueryFromAudioProxy *Proxy = NewObject<UConvaiChatBotQueryFromAudioProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = GetResponseFromAudioURL();

	if (SoundWave == nullptr)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Sound wave is invalid!"));
		// A null proxy would fire neither pin; Activate fails the empty payload once they are bound.
		return Proxy;
	}

	int32 SampleRate = 0;
	int32 NumChannels = 0;
	TArray<uint8> PCMData = UConvaiUtils::ExtractPCMDataFromSoundWave(SoundWave, SampleRate, NumChannels);
	// No PCM leaves the payload empty, and Activate fails it once, after the node has bound its pins.
	UConvaiUtils::PCMDataToWav(MoveTemp(PCMData), Proxy->Payload, NumChannels, SampleRate);

	Proxy->VoiceResponse = VoiceResponse;
	Proxy->CharID = CharID;
	Proxy->SessionID = SessionID;

	Proxy->Classification = Classification;
	Proxy->ClassLabels = ClassLabels;

	return Proxy;
}

void UConvaiChatBotQueryFromAudioProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	if (Payload.Num() <= 44)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Payload size is too small, %d bytes!"), Payload.Num());
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (
		!UConvaiFormValidation::ValidateAuthKey(AuthKey) || !UConvaiFormValidation::ValidateInputVoice(Payload) || !UConvaiFormValidation::ValidateCharacterID(CharID) || !UConvaiFormValidation::ValidateSessionID(SessionID))
	{
		failed();
		return;
	}

	TArray<uint8> monoWavBytes;
	// Change the wav file from 2 channels to 1 channel
	UConvaiUtils::StereoToMono(Payload, monoWavBytes);

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotQueryFromAudioProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader("Content-Type", "multipart/form-data; boundary=blahblahsomeboundary");

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));

	Request->SetHeader("Content-Type", "multipart/form-data; boundary=blahblahsomeboundary");

	Request->SetContent(ConvaiChatBotProxyPrivate::GetResponseFromAudioBody(CharID, SessionID, VoiceResponse, Classification, ClassLabels, monoWavBytes));

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotQueryFromAudioProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, Response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %s"), *Response);

	TSharedPtr<FJsonValue> JsonValue;
	// Create a reader pointer to read the json data
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);
	const TSharedPtr<FJsonObject>* Json = nullptr;

	FString AudioContentString, SampleRateStr;
	if (FJsonSerializer::Deserialize(Reader, JsonValue) && JsonValue->TryGetObject(Json))
	{
		if (!(*Json)->TryGetStringField(JSON_FIELD("text"), BotText))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Response has no text field, Response:%s"), *BodyForLog(Response));
			failed();
			return;
		}
		NewSessionID = (*Json)->GetStringField(JSON_FIELD("sessionID"));
		UserQuery = (*Json)->GetStringField(JSON_FIELD("UserQuery"));

		if (VoiceResponse)
		{
			AudioContentString = (*Json)->GetStringField(JSON_FIELD("audio"));
			SampleRateStr = (*Json)->GetStringField(JSON_FIELD("sample_rate"));
			TArray<uint8> OutByteArray;
			if (!FBase64::Decode(AudioContentString, OutByteArray))
			{
				CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not decode audio content, Response:%s"), *BodyForLog(Response));
				failed();
				return;
			}

			// this->AudioContent = UConvaiUtils::PCMDataToSoundWav(OutByteArray, 1, FCString::Atoi(*SampleRateStr));
			this->AudioContent = UConvaiUtils::WavDataToSoundWave(OutByteArray);

			if (this->AudioContent == nullptr)
			{
				CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to decode response content to a sound wave, Response:%s"), *BodyForLog(Response));
				failed();
				return;
			}
		}

		if (BotText.Len() == 0 || UserQuery.Len() == 0 || NewSessionID.Len() == 0 || (AudioContentString.Len() == 0 && VoiceResponse))
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("One or more expected inputs was not received, Response:%s"), *BodyForLog(Response));
			// failed();
			// return;
		}

		// Find classified actions in response
		ClassifiedAction = "";
		if (Classification)
		{
			ClassifiedAction = (*Json)->GetStringField(JSON_FIELD("tag"));
		}
	}
	else
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Response is not a Json object, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	success();
}

void UConvaiChatBotQueryFromAudioProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(AudioContent, BotText, UserQuery, NewSessionID, ClassifiedAction);
	finish();
}

void UConvaiChatBotQueryFromAudioProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(AudioContent, BotText, UserQuery, NewSessionID, ClassifiedAction);
	finish();
}

void UConvaiChatBotQueryFromAudioProxy::finish()
{
}

UConvaiChatBotCreateProxy *UConvaiChatBotCreateProxy::CreateCharacterCreateProxy(UObject *WorldContextObject, FString CharName, FString Voice, FString Backstory)
{
	UConvaiChatBotCreateProxy *Proxy = NewObject<UConvaiChatBotCreateProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = CreateCharacterURL();

	Proxy->CharName = CharName;
	Proxy->Voice = Voice;
	Proxy->Backstory = Backstory;
	return Proxy;
}

void UConvaiChatBotCreateProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (
		!UConvaiFormValidation::ValidateAuthKey(AuthKey) || !UConvaiFormValidation::ValidateCharacterName(CharName) || !UConvaiFormValidation::ValidateBackstory(Backstory) || !UConvaiFormValidation::ValidateVoiceType(Voice))
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotCreateProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	// prepare json data
	FString JsonString;
	TSharedRef<TJsonWriter<TCHAR>> JsonWriter = TJsonWriterFactory<TCHAR>::Create(&JsonString);

	JsonWriter->WriteObjectStart();
	JsonWriter->WriteValue("charName", CharName);
	// JsonWriter->WriteValue("api_key", API_key);
	JsonWriter->WriteValue("backstory", Backstory);
	JsonWriter->WriteValue("voiceType", Voice);

	JsonWriter->WriteObjectEnd();
	JsonWriter->Close();

	Request->SetContentAsString(JsonString);

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotCreateProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();

	TSharedPtr<FJsonValue> JsonValue;
	// Create a reader pointer to read the json data
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);

	if (FJsonSerializer::Deserialize(Reader, JsonValue))
	{
		// Get the value of the json object by field name
		CharID = JsonValue->AsObject()->GetStringField(JSON_FIELD("charID"));
		if (CharID.Len() == 0)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to receive CharID, Response:%s"), *BodyForLog(Response));
			failed();
			return;
		}
	}
	else
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not deserialize response into Json, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	success();
}

void UConvaiChatBotCreateProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(CharID);
	finish();
}

void UConvaiChatBotCreateProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(CharID);
	finish();
}

void UConvaiChatBotCreateProxy::finish()
{
}

UConvaiChatBotUpdateProxy *UConvaiChatBotUpdateProxy::CreateCharacterUpdateProxy(UObject *WorldContextObject, FString CharID, FString NewVoice, FString NewBackstory, FString NewCharName, FString NewLanguage)
{
	UConvaiChatBotUpdateProxy *Proxy = NewObject<UConvaiChatBotUpdateProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = UpdateCharacterURL();

	Proxy->CharID = CharID;
	Proxy->NewVoice = NewVoice;
	Proxy->NewBackstory = NewBackstory;
	Proxy->NewCharName = NewCharName;
	Proxy->NewLanguage = NewLanguage;
	return Proxy;
}

void UConvaiChatBotUpdateProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (
		!UConvaiFormValidation::ValidateAuthKey(AuthKey) || !UConvaiFormValidation::ValidateCharacterID(CharID)
		//|| !UConvaiFormValidation::ValidateCharacterName(NewCharName)
		//|| !UConvaiFormValidation::ValidateBackstory(NewBackstory)
		//|| !UConvaiFormValidation::ValidateVoiceType(NewVoice)
	)
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotUpdateProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	//// prepare json data
	FString JsonString;
	TSharedRef<TJsonWriter<TCHAR>> JsonWriter = TJsonWriterFactory<TCHAR>::Create(&JsonString);

	JsonWriter->WriteObjectStart();
	JsonWriter->WriteValue("charID", CharID);
	if (NewVoice.Len())
		JsonWriter->WriteValue("voiceType", NewVoice);
	if (NewBackstory.Len())
		JsonWriter->WriteValue("backstory", NewBackstory);
	if (NewCharName.Len())
		JsonWriter->WriteValue("charName", NewCharName);
	if (NewLanguage.Len())
		JsonWriter->WriteValue("languageCode", NewLanguage);

	JsonWriter->WriteObjectEnd();
	JsonWriter->Close();

	Request->SetContentAsString(JsonString);

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotUpdateProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();

	TSharedPtr<FJsonValue> JsonValue;
	// Create a reader pointer to read the json data
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);

	if (FJsonSerializer::Deserialize(Reader, JsonValue))
	{
		// Get the value of the json object by field name
		FString status = JsonValue->AsObject()->GetStringField(JSON_FIELD("STATUS"));
		if (status.Len() == 0)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to receive status, Response:%s"), *BodyForLog(Response));
			failed();
			return;
		}
		else if (status != "SUCCESS")
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("%s"), *BodyForLog(Response));
			failed();
			return;
		}
	}
	else
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not deserialize response into Json, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	success();
}

void UConvaiChatBotUpdateProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast();
	finish();
}

void UConvaiChatBotUpdateProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast();
	finish();
}

void UConvaiChatBotUpdateProxy::finish()
{
}

UConvaiChatBotGetDetailsProxy *UConvaiChatBotGetDetailsProxy::CreateCharacterGetDetailsProxy(UObject *WorldContextObject, FString CharID)
{
	UConvaiChatBotGetDetailsProxy *Proxy = NewObject<UConvaiChatBotGetDetailsProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = GetCharacterDetailsURL();

	Proxy->CharID = CharID;
	Proxy->HasReadyPlayerMeLink = false;
	return Proxy;
}

void UConvaiChatBotGetDetailsProxy::Activate()
{
	bFinished = false;
	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (
		!UConvaiFormValidation::ValidateAuthKey(AuthKey) || !UConvaiFormValidation::ValidateCharacterID(CharID))
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotGetDetailsProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	// prepare json data
	FString JsonString;
	TSharedRef<TJsonWriter<TCHAR>> JsonWriter = TJsonWriterFactory<TCHAR>::Create(&JsonString);

	JsonWriter->WriteObjectStart();
	JsonWriter->WriteValue("charID", CharID);

	JsonWriter->WriteObjectEnd();
	JsonWriter->Close();

	Request->SetContentAsString(JsonString);

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotGetDetailsProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	// FString ResponseContent = ResponsePtr->GetContentAsString();
	// CONVAI_LOG(LogTemp, Log, TEXT("HTTP Response Content: %s"), *ResponseContent);

	FString Response = ResponsePtr->GetContentAsString();

	TSharedPtr<FJsonValue> JsonValue;
	// Create a reader pointer to read the json data
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);

	if (FJsonSerializer::Deserialize(Reader, JsonValue))
	{
		// Get the value of the json object by field name
		character_name = JsonValue->AsObject()->GetStringField(JSON_FIELD("character_name"));
		// user_id			= JsonValue->AsObject()->GetStringField(JSON_FIELD("user_id");
		FString character_id = JsonValue->AsObject()->GetStringField(JSON_FIELD("character_id"));
		voice_type = JsonValue->AsObject()->GetStringField(JSON_FIELD("voice_type"));
		// timestamp		= JsonValue->AsObject()->GetStringField(JSON_FIELD("timestamp");
		backstory = JsonValue->AsObject()->GetStringField(JSON_FIELD("backstory"));
		LanguageCode = JsonValue->AsObject()->GetStringField(JSON_FIELD("language_code"));
		AvatarImageLink = FString("https://convai.com/_next/static/images/placeholder-3d-cab6463359f6ccedb4cda311c4056788.jpg");

		const TSharedPtr<FJsonObject> *model_details;
		if (JsonValue->AsObject()->TryGetObjectField(TEXT("model_details"), model_details))
		{
			if ((*model_details)->TryGetStringField(TEXT("modelLink"), ReadyPlayerMeLink))
			{
				// Make sure ReadyPlayerMeLink is not null or empty
				if (ReadyPlayerMeLink != "NULL" && ReadyPlayerMeLink.Len() > 0)
				{
					HasReadyPlayerMeLink = true;
					(*model_details)->TryGetStringField(TEXT("modelPlaceholder"), AvatarImageLink);
				}
			}
		}

		if (character_name.Len() == 0 || voice_type.Len() == 0)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("One or more expected inputs was not received, Response:%s"), *BodyForLog(Response));
			failed();
			return;
		}
	}
	else
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not deserialize response into Json, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}
	success();
}

void UConvaiChatBotGetDetailsProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(character_name,
						voice_type,
						backstory,
						LanguageCode,
						HasReadyPlayerMeLink,
						ReadyPlayerMeLink,
						AvatarImageLink);
	finish();
}

void UConvaiChatBotGetDetailsProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(character_name,
						voice_type,
						backstory,
						LanguageCode,
						HasReadyPlayerMeLink,
						ReadyPlayerMeLink,
						AvatarImageLink);
	finish();
}

void UConvaiChatBotGetDetailsProxy::finish()
{
}

UConvaiChatBotGetCharsProxy *UConvaiChatBotGetCharsProxy::CreateCharacterGetCharsProxy(UObject *WorldContextObject)
{
	UConvaiChatBotGetCharsProxy *Proxy = NewObject<UConvaiChatBotGetCharsProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = ListCharactersURL();

	return Proxy;
}

void UConvaiChatBotGetCharsProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (!UConvaiFormValidation::ValidateAuthKey(AuthKey))
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiChatBotGetCharsProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("POST");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->SetContentAsString(TEXT("{}"));

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiChatBotGetCharsProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();

	TSharedPtr<FJsonValue> JsonValue;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response);

	if (!FJsonSerializer::Deserialize(Reader, JsonValue) || !JsonValue.IsValid())
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not deserialize response into Json, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	const TArray<TSharedPtr<FJsonValue>>* OutArray = nullptr;
	if (!JsonValue->AsObject()->TryGetArrayField(JSON_FIELD("characters"), OutArray))
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to receive characters array, Response:%s"), *BodyForLog(Response));
		failed();
		return;
	}

	Characters.Reserve(OutArray->Num());
	CharIDs.Reserve(OutArray->Num());
	int32 SkippedEntries = 0;
	for (int i = 0; i < OutArray->Num(); i++)
	{
		const TSharedPtr<FJsonObject>* JsonObject = nullptr;
		if (!(*OutArray)[i]->TryGetObject(JsonObject))
		{
			++SkippedEntries;
			continue;
		}
		const TSharedPtr<FJsonObject>& Json = *JsonObject;

		FConvaiAvatarInfo Info;

		Json->TryGetStringField(JSON_FIELD("character_name"), Info.CharacterName);
		Json->TryGetStringField(JSON_FIELD("user_id"),        Info.UserId);
		Json->TryGetStringField(JSON_FIELD("character_id"),   Info.CharacterId);
		Json->TryGetStringField(JSON_FIELD("listing"),        Info.Listing);
		Json->TryGetStringField(JSON_FIELD("voice_type"),     Info.VoiceType);
		Json->TryGetStringField(JSON_FIELD("language_code"),  Info.LanguageCode);
		Json->TryGetStringField(JSON_FIELD("timestamp"),      Info.Timestamp);
		Json->TryGetStringField(JSON_FIELD("model_type"),     Info.ModelType);
		Json->TryGetStringField(JSON_FIELD("description"),    Info.Description);
		Json->TryGetStringField(JSON_FIELD("backstory"),      Info.Backstory);
		Json->TryGetBoolField  (JSON_FIELD("is_narrative_driven"),        Info.bIsNarrativeDriven);
		Json->TryGetStringField(JSON_FIELD("start_narrative_section_id"), Info.StartNarrativeSectionId);
		Json->TryGetBoolField  (JSON_FIELD("edit_character_access"),      Info.bEditCharacterAccess);

		const TArray<TSharedPtr<FJsonValue>>* LanguageCodesArray = nullptr;
		if (Json->TryGetArrayField(JSON_FIELD("language_codes"), LanguageCodesArray))
		{
			for (const TSharedPtr<FJsonValue>& V : *LanguageCodesArray) Info.LanguageCodes.Add(V->AsString());
		}

		const TArray<TSharedPtr<FJsonValue>>* CharacterActionsArray = nullptr;
		if (Json->TryGetArrayField(JSON_FIELD("character_actions"), CharacterActionsArray))
		{
			for (const TSharedPtr<FJsonValue>& V : *CharacterActionsArray) Info.CharacterActions.Add(V->AsString());
		}

		const TArray<TSharedPtr<FJsonValue>>* CharacterEmotionsArray = nullptr;
		if (Json->TryGetArrayField(JSON_FIELD("character_emotions"), CharacterEmotionsArray))
		{
			for (const TSharedPtr<FJsonValue>& V : *CharacterEmotionsArray) Info.CharacterEmotions.Add(V->AsString());
		}

		// model_details can be JSON null in the list response — null-check before reading.
		const TSharedPtr<FJsonObject>* ModelDetailsPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("model_details"), ModelDetailsPtr) && ModelDetailsPtr && (*ModelDetailsPtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& MD = *ModelDetailsPtr;
			MD->TryGetStringField(JSON_FIELD("modelType"),        Info.ModelDetails.ModelType);
			MD->TryGetStringField(JSON_FIELD("modelLink"),        Info.ModelDetails.ModelLink);
			MD->TryGetStringField(JSON_FIELD("modelPlaceholder"), Info.ModelDetails.ModelPlaceholder);

			const TSharedPtr<FJsonObject>* MHPtr = nullptr;
			if (MD->TryGetObjectField(JSON_FIELD("METAHUMAN"), MHPtr) && MHPtr && (*MHPtr).IsValid())
			{
				const TSharedPtr<FJsonObject>& MH = *MHPtr;
				MH->TryGetStringField(JSON_FIELD("avatar_id"),           Info.ModelDetails.MetaHuman.AvatarId);
				MH->TryGetStringField(JSON_FIELD("avatar_image"),        Info.ModelDetails.MetaHuman.AvatarImage);
				MH->TryGetStringField(JSON_FIELD("avatar_image_square"), Info.ModelDetails.MetaHuman.AvatarImageSquare);
				MH->TryGetStringField(JSON_FIELD("experience_id"),       Info.ModelDetails.MetaHuman.ExperienceId);
				MH->TryGetStringField(JSON_FIELD("bg_image"),            Info.ModelDetails.MetaHuman.BackgroundImage);
			}
		}

		const TSharedPtr<FJsonObject>* GuardrailMetaPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("guardrail_meta"), GuardrailMetaPtr) && GuardrailMetaPtr && (*GuardrailMetaPtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& GM = *GuardrailMetaPtr;
			GM->TryGetNumberField(JSON_FIELD("limitResponseLevel"), Info.GuardrailMeta.LimitResponseLevel);
			const TArray<TSharedPtr<FJsonValue>>* BlockedWordsArray = nullptr;
			if (GM->TryGetArrayField(JSON_FIELD("blockedWords"), BlockedWordsArray))
			{
				for (const TSharedPtr<FJsonValue>& V : *BlockedWordsArray) Info.GuardrailMeta.BlockedWords.Add(V->AsString());
			}
		}

		const TSharedPtr<FJsonObject>* CharacterTraitsPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("character_traits"), CharacterTraitsPtr) && CharacterTraitsPtr && (*CharacterTraitsPtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& CT = *CharacterTraitsPtr;
			const TArray<TSharedPtr<FJsonValue>>* CatchPhrasesArray = nullptr;
			if (CT->TryGetArrayField(JSON_FIELD("catch_phrases"), CatchPhrasesArray))
			{
				for (const TSharedPtr<FJsonValue>& V : *CatchPhrasesArray) Info.CharacterTraits.CatchPhrases.Add(V->AsString());
			}
			CT->TryGetStringField(JSON_FIELD("speaking_style"), Info.CharacterTraits.SpeakingStyle);

			const TSharedPtr<FJsonObject>* PTPtr = nullptr;
			if (CT->TryGetObjectField(JSON_FIELD("personality_traits"), PTPtr) && PTPtr && (*PTPtr).IsValid())
			{
				const TSharedPtr<FJsonObject>& PT = *PTPtr;
				PT->TryGetNumberField(JSON_FIELD("openness"),       Info.CharacterTraits.PersonalityTraits.Openness);
				PT->TryGetNumberField(JSON_FIELD("sensitivity"),    Info.CharacterTraits.PersonalityTraits.Sensitivity);
				PT->TryGetNumberField(JSON_FIELD("extraversion"),   Info.CharacterTraits.PersonalityTraits.Extraversion);
				PT->TryGetNumberField(JSON_FIELD("agreeableness"),  Info.CharacterTraits.PersonalityTraits.Agreeableness);
				PT->TryGetNumberField(JSON_FIELD("meticulousness"), Info.CharacterTraits.PersonalityTraits.Meticulousness);
			}
		}

		// Verbosity / moderation flags / allowed filters / temperature live under
		// personalised_prompt_config in the list response (different shape from
		// /character/get where they were top-level).
		const TSharedPtr<FJsonObject>* PPCPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("personalised_prompt_config"), PPCPtr) && PPCPtr && (*PPCPtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& PPC = *PPCPtr;
			PPC->TryGetNumberField(JSON_FIELD("VERBOSITY"),          Info.Verbosity);
			PPC->TryGetBoolField  (JSON_FIELD("MODERATION_ENABLED"), Info.bModerationEnabled);
			PPC->TryGetNumberField(JSON_FIELD("TEMPERATURE"),        Info.Temperature);
			const TArray<TSharedPtr<FJsonValue>>* AllowedFiltersArray = nullptr;
			if (PPC->TryGetArrayField(JSON_FIELD("ALLOWED_MODERATION_FILTERS"), AllowedFiltersArray))
			{
				for (const TSharedPtr<FJsonValue>& V : *AllowedFiltersArray) Info.AllowedModerationFilters.Add(V->AsString());
			}
		}

		const TSharedPtr<FJsonObject>* MemorySettingsPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("memory_settings"), MemorySettingsPtr) && MemorySettingsPtr && (*MemorySettingsPtr).IsValid())
		{
			(*MemorySettingsPtr)->TryGetBoolField(JSON_FIELD("enabled"), Info.MemorySettings.bEnabled);
		}

		const TSharedPtr<FJsonObject>* SpeakingStylePtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("speaking_style"), SpeakingStylePtr) && SpeakingStylePtr && (*SpeakingStylePtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& SS = *SpeakingStylePtr;
			SS->TryGetStringField(JSON_FIELD("description"),      Info.SpeakingStyle.Description);
			SS->TryGetStringField(JSON_FIELD("sample_dialogues"), Info.SpeakingStyle.SampleDialogues);
		}

		const TSharedPtr<FJsonObject>* EmbodimentDataPtr = nullptr;
		if (Json->TryGetObjectField(JSON_FIELD("embodiment_data"), EmbodimentDataPtr) && EmbodimentDataPtr && (*EmbodimentDataPtr).IsValid())
		{
			const TSharedPtr<FJsonObject>& ED = *EmbodimentDataPtr;
			ED->TryGetStringField(JSON_FIELD("looks_description"),   Info.EmbodimentData.LooksDescription);
			ED->TryGetStringField(JSON_FIELD("clothes_description"), Info.EmbodimentData.ClothesDescription);
		}

		// Mirror character_id into the legacy CharIDs pin so existing BP graphs
		// wired to the old "Array of String" output don't break.
		CharIDs.Add(Info.CharacterId);
		Characters.Add(MoveTemp(Info));
	}

	if (SkippedEntries > 0)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Skipped %d character entries that are not JSON objects"), SkippedEntries);
	}

	success();
}

void UConvaiChatBotGetCharsProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(CharIDs, Characters);
	finish();
}

void UConvaiChatBotGetCharsProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(CharIDs, Characters);
	finish();
}

void UConvaiChatBotGetCharsProxy::finish()
{
}

UConvaiDownloadImageProxy *UConvaiDownloadImageProxy::CreateDownloadImageProxy(UObject *WorldContextObject, FString URL)
{
	UConvaiDownloadImageProxy *Proxy = NewObject<UConvaiDownloadImageProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Proxy->URL = URL;
	return Proxy;
}

UConvaiDownloadImageProxy *UConvaiDownloadImageProxy::CreateDownloadImageForRPMProxy(UObject *WorldContextObject, FString URL)
{
	UConvaiDownloadImageProxy *Proxy = NewObject<UConvaiDownloadImageProxy>();
	Proxy->WorldPtr = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);

	// Define the base URL for the model
	FString BaseUrl = TEXT("https://models.readyplayer.me/");

	// Check if the URL starts with the base URL and ends with .glb
	if (URL.StartsWith(BaseUrl) && URL.EndsWith(TEXT(".glb")))
	{
		// Extract the model ID
		FString ModelId;
		int32 StartIndex = BaseUrl.Len();
		int32 EndIndex = URL.Len() - 4; // Exclude the length of ".glb"
		ModelId = URL.Mid(StartIndex, EndIndex - StartIndex);

		// Generate the new URL
		FString NewURL = BaseUrl + ModelId + TEXT(".png?pose=relaxed&background=0,0,60&size=512");

		// Assign the new URL to the Proxy
		Proxy->URL = NewURL;
	}
	else
	{
		// If URL doesn't match, just assign the original URL
		Proxy->URL = URL;
	}

	return Proxy;
}

void UConvaiDownloadImageProxy::Activate()
{
	bFinished = false;
	// CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d"), sum(1,6));

	UWorld *World = WorldPtr.Get();

	if (!World)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to world!"));
		failed();
		return;
	}

	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	// Remove trailing slash if present
	if (URL.EndsWith("/"))
	{
		URL.RemoveAt(URL.Len() - 1, 1, CONVAI_ALLOW_SHRINKING_NO);
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiDownloadImageProxy::onHttpRequestComplete);
	Request->SetVerb("GET");
	Request->SetURL(URL);

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiDownloadImageProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	if (ResponsePtr->GetContentLength() <= 0)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Failed to download image - Received 0 bytes"));
	}

	TArray<uint8> UncompressedImageData;
	int32 Width = 0;
	int32 Height = 0;
	if (!ConvaiChatBotProxyPrivate::DecodeImage(ResponsePtr->GetContent(), URL, UncompressedImageData, Width, Height))
	{
		failed();
		return;
	}

	// Create texture from image data
	Image = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
	if (!Image)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not create Image texture"));
		failed();
		return;
	}

#if ENGINE_MAJOR_VERSION < 5
	FTexture2DMipMap &Mip = Image->PlatformData->Mips[0];
#else
	FTexture2DMipMap &Mip = Image->GetPlatformData()->Mips[0];
#endif
	void *Data = Mip.BulkData.Lock(LOCK_READ_WRITE);
	FMemory::Memcpy(Data, UncompressedImageData.GetData(), UncompressedImageData.Num());
	Mip.BulkData.Unlock();
	Image->UpdateResource();

	success();
}

void UConvaiDownloadImageProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(Image);
	finish();
}

void UConvaiDownloadImageProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(Image);
	finish();
}

void UConvaiDownloadImageProxy::finish()
{
}

UConvaiGetAvailableVoicesProxy *UConvaiGetAvailableVoicesProxy::CreateGetAvailableVoicesProxy(EVoiceType VoiceType, ELanguageType LanguageType, EGenderType Gender)
{
	UConvaiGetAvailableVoicesProxy *Proxy = NewObject<UConvaiGetAvailableVoicesProxy>();
	Proxy->URL = GetAvailableVoicesURL();
	Proxy->FilterVoiceType = VoiceType;
	Proxy->FilterLanguageType = LanguageType;
	Proxy->FilterGender = Gender;
	return Proxy;
}

void UConvaiGetAvailableVoicesProxy::Activate()
{
	bFinished = false;
	FHttpModule *Http = &FHttpModule::Get();
	if (!Http)
	{
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("Could not get a pointer to http module!"));
		failed();
		return;
	}

	TPair<FString, FString> AuthHeaderAndKey = UConvaiUtils::GetAuthHeaderAndKey();
	FString AuthKey = AuthHeaderAndKey.Value;
	FString AuthHeader = AuthHeaderAndKey.Key;

	// Form Validation
	if (!UConvaiFormValidation::ValidateAuthKey(AuthKey))
	{
		failed();
		return;
	}

	// Create the request
	FHttpRequestRef Request = Http->CreateRequest();
	Request->OnProcessRequestComplete().BindUObject(this, &UConvaiGetAvailableVoicesProxy::onHttpRequestComplete);

	// Set request fields
	Request->SetURL(URL);
	Request->SetVerb("GET");
	Request->SetHeader(TEXT("User-Agent"), TEXT("X-UnrealEngine-Agent"));
	Request->SetHeader(AuthHeader, AuthKey);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	// Run the request
	if (!Request->ProcessRequest())
		failed();
}

void UConvaiGetAvailableVoicesProxy::onHttpRequestComplete(FHttpRequestPtr RequestPtr, FHttpResponsePtr ResponsePtr, bool bWasSuccessful)
{
	if (!ResponsePtr)
	{
		if (bWasSuccessful)
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request succeded - But response pointer is invalid"));
		}
		else
		{
			CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed - Response pointer is invalid"));
		}

		failed();
		return;
	}
	if (!bWasSuccessful || ResponsePtr->GetResponseCode() < 200 || ResponsePtr->GetResponseCode() > 299)
	{
		const FString LoggedBody = BodyForLog(ResponsePtr->GetContentAsString());
		CONVAI_LOG(ConvaiBotHttpLog, Warning, TEXT("HTTP request failed with code %d, and response:%s"), ResponsePtr->GetResponseCode(), *LoggedBody);

		failed();
		return;
	}

	FString Response = ResponsePtr->GetContentAsString();

	if (!ParseAllVoiceData(Response, AvailableVoices.AvailableVoices))
	{
		failed();
		return;
	}

	if (AvailableVoices.AvailableVoices.IsEmpty())
	{
		failed();
		return;
	}

	success();
}

void UConvaiGetAvailableVoicesProxy::failed()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnFailure.Broadcast(FAvailableVoices());
}

void UConvaiGetAvailableVoicesProxy::success()
{
	if (bFinished)
	{
		return;
	}
	bFinished = true;
	OnSuccess.Broadcast(AvailableVoices);
}

bool UConvaiGetAvailableVoicesProxy::ParseAllVoiceData(const FString &JsonString, TMap<FString, FVoiceLanguageStruct> &FilteredVoices)
{
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
	TSharedPtr<FJsonObject> JsonObject;

	if (FJsonSerializer::Deserialize(Reader, JsonObject) && JsonObject.IsValid())
	{
		FString LanguagePrefix = GetLanguageCodeFromEnum(FilterLanguageType);
		FString VoiceTypeString = GetVoiceTypeFromEnum(FilterVoiceType);
		FString GenderTypeString = GetGenderFromEnum(FilterGender);

		for (const auto &VoiceTypeEntry : JsonObject->Values)
		{
			// FJsonObject::Values key changed from FString (5.7) to TSharedString (5.8).
			// *VoiceTypeEntry.Key is const TCHAR* in both; FString(const TCHAR*) is portable.
			FString VoiceType(*VoiceTypeEntry.Key);
			const TArray<TSharedPtr<FJsonValue>> *VoiceArray;

			if (VoiceTypeEntry.Value->TryGetArray(VoiceArray))
			{
				for (const TSharedPtr<FJsonValue> &Value : *VoiceArray)
				{
					TSharedPtr<FJsonObject> VoiceObject = Value->AsObject();
					if (VoiceObject.IsValid())
					{
						FVoiceLanguageStruct VoiceData;

						if (ParseVoiceData(VoiceObject, VoiceData))
						{
							VoiceData.VoiceType = VoiceType;

							// Apply the filters here directly
							if (VoiceType == VoiceTypeString && VoiceData.Gender == GenderTypeString)
							{
								// Filter based on language code
								FVoiceLanguageStruct FilteredVoiceData;
								bool bShouldAdd = false;

								for (const FString &LangCode : VoiceData.LangCodes)
								{
									if (LangCode.StartsWith(LanguagePrefix))
									{
										bShouldAdd = true;
										FilteredVoiceData.LangCodes.Add(LangCode);
									}
								}

								if (bShouldAdd)
								{
									FilteredVoiceData.VoiceValue = VoiceData.VoiceValue;
									FilteredVoices.Add(VoiceData.VoiceName, FilteredVoiceData);
								}
							}
						}
					}
				}
			}
		}
		return true;
	}

	return false;
}

bool UConvaiGetAvailableVoicesProxy::ParseVoiceData(TSharedPtr<FJsonObject> VoiceObject, FVoiceLanguageStruct &OutVoice)
{
	if (VoiceObject.IsValid())
	{
		for (const auto &VoiceEntry : VoiceObject->Values)
		{
			OutVoice.VoiceName = VoiceEntry.Key;

			TSharedPtr<FJsonObject> VoiceDetails = VoiceEntry.Value->AsObject();
			if (VoiceDetails.IsValid())
			{
				// Check for deployment env
				const TArray<TSharedPtr<FJsonValue>> *Deployment_Env;
				if (VoiceDetails->TryGetArrayField(TEXT("deployment_env"), Deployment_Env))
				{
					bool bInProd = false;
					for (const TSharedPtr<FJsonValue> &It : *Deployment_Env)
					{
						if (It->AsString().MatchesWildcard(TEXT("PRODUCTION")))
						{
							bInProd = true;
							break;
						}
					}

					if (!bInProd)
						return false;
				}

				OutVoice.LangCodes.Empty();

				const TArray<TSharedPtr<FJsonValue>> *LangCodesArray;
				if (VoiceDetails->TryGetArrayField(TEXT("lang_codes"), LangCodesArray))
				{
					for (const TSharedPtr<FJsonValue> &LangValue : *LangCodesArray)
					{
						OutVoice.LangCodes.Add(LangValue->AsString());
					}
				}
				VoiceDetails->TryGetStringField(TEXT("voice_value"), OutVoice.VoiceValue);
				VoiceDetails->TryGetStringField(TEXT("gender"), OutVoice.Gender);
			}
		}
		return true;
	}

	return false;
}

FString UConvaiGetAvailableVoicesProxy::GetLanguageCodeFromEnum(ELanguageType LanguageType)
{
	switch (LanguageType)
	{
	case ELanguageType::Arabic:
		return "ar";
	case ELanguageType::ChineseCantonese:
		return "zh";
	case ELanguageType::ChineseMandarin:
		return "zh";
	case ELanguageType::Dutch:
		return "nl";
	case ELanguageType::DutchBelgium:
		return "nl";
	case ELanguageType::English:
		return "en";
	case ELanguageType::Finnish:
		return "fi";
	case ELanguageType::French:
		return "fr";
	case ELanguageType::German:
		return "de";
	case ELanguageType::Hindi:
		return "hi";
	case ELanguageType::Italian:
		return "it";
	case ELanguageType::Japanese:
		return "ja";
	case ELanguageType::Korean:
		return "ko";
	case ELanguageType::Polish:
		return "pl";
	case ELanguageType::PortugueseBrazil:
		return "pt";
	case ELanguageType::PortuguesePortugal:
		return "pt";
	case ELanguageType::Russian:
		return "ru";
	case ELanguageType::Spanish:
		return "es";
	case ELanguageType::SpanishMexico:
		return "es";
	case ELanguageType::SpanishUS:
		return "es";
	case ELanguageType::Swedish:
		return "sv";
	case ELanguageType::Turkish:
		return "tr";
	case ELanguageType::Vietnamese:
		return "vi";
	default:
		return "";
	}
}

FString UConvaiGetAvailableVoicesProxy::GetVoiceTypeFromEnum(EVoiceType VoiceType)
{
	switch (VoiceType)
	{
	case EVoiceType::AzureVoices:
		return TEXT("Azure Voices");
	case EVoiceType::ElevenLabsVoices:
		return TEXT("ElevenLabs Voices");
	case EVoiceType::GCPVoices:
		return TEXT("GCP Voices");
	case EVoiceType::ConvaiVoices:
		return TEXT("Convai Voices");
	case EVoiceType::OpenAIVoices:
		return TEXT("OpenAI Voices");
	case EVoiceType::ConvaiVoicesNew:
		return TEXT("Convai Voices (New)");
	case EVoiceType::ConvaiVoicesExperimental:
		return TEXT("Convai Voices (Experimental)");
	default:
		return TEXT("Unknown Voice Type");
	}
}

FString UConvaiGetAvailableVoicesProxy::GetGenderFromEnum(EGenderType GenderType)
{
	switch (GenderType)
	{
	case EGenderType::Male:
		return "MALE";
	case EGenderType::Female:
		return "FEMALE";
	default:
		return "";
	}
}
