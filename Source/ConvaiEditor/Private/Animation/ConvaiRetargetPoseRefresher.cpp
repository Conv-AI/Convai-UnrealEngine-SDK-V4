/**
 * Copyright Convai Inc. All Rights Reserved.
 *
 * ConvaiRetargetPoseRefresher.cpp
 */

#include "ConvaiRetargetPoseRefresher.h"
#include "ConvaiEditor.h"

// The MetaHuman content that depends on the project skeleton ships only in UE 5.6+
// packages (E:/Dependencies_MH_fix), and the APIs used here are exported from 5.6.
#if ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 6)

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "AnimationRuntime.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/SkeletalMeshComponent.h"
#include "Containers/Ticker.h"
#include "Dialog/SMessageDialog.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformFileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "ConvaiRetargetPoseRefresher"

namespace
{
	const TCHAR* ConfigSection = TEXT("ConvaiMetaHumanAnimations");
	const TCHAR* ConfigKey = TEXT("UpToDateFor");
	const TCHAR* SampledForKey = TEXT("SampledFor");
	const TCHAR* SampleRoundKey = TEXT("SampleRound");

	// Loading the sequences is what costs time, so a startup loads at most this many.
	constexpr int32 MaxSampled = 20;

	using FSampleRound = FConvaiRetargetPoseRefresher::FSampleRound;

	FDelegateHandle PreSaveHandle;
	FDelegateHandle EditorInitializedHandle;
	FDelegateHandle FilesLoadedHandle;
	FTSTicker::FDelegateHandle RequestedCheckTicker;
	IConsoleCommand* RequestedCheckCommand = nullptr;
	bool bCheckRunning = false;

	bool UsesStoredRetargetPose(const UAnimSequence* Sequence)
	{
		// The stored pose is only used when no named retarget source is selected.
		return Sequence && Sequence->GetSkeleton() && Sequence->RetargetSource.IsNone()
			&& !Sequence->GetRetargetSourceAsset().IsNull()
			&& Sequence->GetPackage()->GetName().StartsWith(TEXT("/ConvAI/"));
	}

	/** True when the pose stored in the sequence differs from the one its retarget mesh gives on the current skeleton. */
	bool IsStoredPoseOutOfDate(const UAnimSequence* Sequence, const USkeletalMesh* RetargetMesh)
	{
		TArray<FTransform> Expected;
		FAnimationRuntime::MakeSkeletonRefPoseFromMesh(RetargetMesh, Sequence->GetSkeleton(), Expected);
		const TArray<FTransform>& Stored = Sequence->RetargetSourceAssetReferencePose;
		if (Stored.Num() != Expected.Num())
		{
			return true;
		}
		for (int32 Index = 0; Index < Expected.Num(); ++Index)
		{
			if (!Stored[Index].Equals(Expected[Index], KINDA_SMALL_NUMBER))
			{
				return true;
			}
		}
		return false;
	}

	/** Reads an object path tag, which may be in export-text form (Class'/Path.Name') or None. */
	FSoftObjectPath GetPathTag(const FAssetData& Asset, const TCHAR* Tag)
	{
		const FString Value = FPackageName::ExportTextPathToObjectPath(Asset.GetTagValueRef<FString>(FName(Tag)));
		return (Value.IsEmpty() || Value == TEXT("None")) ? FSoftObjectPath() : FSoftObjectPath(Value);
	}

	FString PackageFilename(const UPackage* Package)
	{
		return FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
	}

	/** Identifies the skeletons and plugin version a clean check was made against. */
	FString MakeUpToDateKey(const TSet<FSoftObjectPath>& Skeletons)
	{
		TArray<FString> Parts;
		for (const FSoftObjectPath& Skeleton : Skeletons)
		{
			FString Filename;
			FPackageName::DoesPackageExist(Skeleton.GetLongPackageName(), &Filename);
			Parts.Add(FString::Printf(TEXT("%s@%s"), *Skeleton.ToString(), *IFileManager::Get().GetTimeStamp(*Filename).ToString()));
		}
		Parts.Sort();
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("ConvAI"));
		Parts.Add(Plugin ? Plugin->GetDescriptor().VersionName : FString());
		return FString::Join(Parts, TEXT(";"));
	}

	void Notify(const FText& Message, SNotificationItem::ECompletionState State)
	{
		FNotificationInfo Info(Message);
		Info.ExpireDuration = 8.0f;
		Info.bUseSuccessFailIcons = true;
		if (const TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
		{
			Item->SetCompletionState(State);
		}
	}

	/** Re-evaluates placed characters on the fixed skeletons so the editor viewport shows the new pose. */
	void RefreshPlacedCharacters(const TSet<const USkeleton*>& Skeletons)
	{
		for (TObjectIterator<USkeletalMeshComponent> It; It; ++It)
		{
			USkeletalMeshComponent* Component = *It;
			const USkeletalMesh* Mesh = Component->GetSkeletalMeshAsset();
			if (Mesh && Skeletons.Contains(Mesh->GetSkeleton()) && Component->IsRegistered() && !Component->IsTemplate())
			{
				Component->InitAnim(true);
			}
		}
	}

	/** Loads a candidate and returns it when its stored retarget pose is out of date for the current skeleton. */
	UAnimSequence* LoadIfOutOfDate(const FAssetData& Asset)
	{
		UAnimSequence* Sequence = Cast<UAnimSequence>(Asset.GetAsset());
		if (!UsesStoredRetargetPose(Sequence))
		{
			return nullptr;
		}
		const USkeletalMesh* RetargetMesh = Sequence->GetRetargetSourceAsset().LoadSynchronous();
		return (RetargetMesh && IsStoredPoseOutOfDate(Sequence, RetargetMesh)) ? Sequence : nullptr;
	}

	struct FFixResult
	{
		int32 Fixed = 0;
		int32 Failed = 0;
	};

	/** Checks every candidate and rebuilds, recompresses and saves the out-of-date ones. */
	FFixResult FixAndSave(const TArray<FAssetData>& Candidates)
	{
		FScopedSlowTask Progress(Candidates.Num(), LOCTEXT("Fixing", "Retargeting Convai MetaHuman animations..."));
		Progress.MakeDialog();

		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		TSet<const USkeleton*> FixedSkeletons;
		FFixResult Result;
		for (const FAssetData& Asset : Candidates)
		{
			Progress.EnterProgressFrame(1.0f, FText::FromName(Asset.AssetName));
			UAnimSequence* Sequence = LoadIfOutOfDate(Asset);
			if (!Sequence)
			{
				continue;
			}

			Sequence->UpdateRetargetSourceAssetData();
			Sequence->BeginCacheDerivedDataForCurrentPlatform();
			FixedSkeletons.Add(Sequence->GetSkeleton());

			UPackage* Package = Sequence->GetPackage();
			Package->MarkPackageDirty();
			const FString Filename = PackageFilename(Package);
			// Marketplace and Fab installs ship the plugin's content read-only.
			if (PlatformFile.IsReadOnly(*Filename))
			{
				PlatformFile.SetReadOnly(*Filename, false);
			}

			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			SaveArgs.Error = GWarn;
			if (UPackage::SavePackage(Package, Sequence, *Filename, SaveArgs))
			{
				++Result.Fixed;
			}
			else
			{
				++Result.Failed;
				UE_LOG(LogConvaiEditor, Warning, TEXT("ConvaiEditor: could not save %s to %s"), *Sequence->GetPathName(), *Filename);
			}
		}
		RefreshPlacedCharacters(FixedSkeletons);
		return Result;
	}

	/**
	 * One startup's share of the check. Round k of R = ceil(N / MaxSampled) is the even spread k, k+R, k+2R...
	 * (covering the different folders and save dates), so R startups check every candidate once at the cost
	 * of one sample each. Stops at the first out-of-date candidate and keeps the round, so a No asks again.
	 */
	FSampleRound CheckSampleRound(int32 NumCandidates, int32 Round, TFunctionRef<bool(int32)> IsOutOfDate)
	{
		const int32 RoundCount = FMath::DivideAndRoundUp(NumCandidates, MaxSampled);
		// The round is read from an ini the user can edit.
		const int32 ThisRound = (Round >= 0 && Round < RoundCount) ? Round : 0;
		FSampleRound Result;
		for (int32 Index = ThisRound; Index < NumCandidates; Index += RoundCount)
		{
			++Result.Checked;
			if (IsOutOfDate(Index))
			{
				Result.OutOfDate = Index;
				Result.NextRound = ThisRound;
				return Result;
			}
		}
		Result.NextRound = ThisRound + 1 < RoundCount ? ThisRound + 1 : INDEX_NONE;
		return Result;
	}

	/** Also forgets the rotation, so removing the record by hand starts a full check over. */
	void MarkUpToDate(const FString& IniFile, const FString& UpToDateKey)
	{
		GConfig->SetString(ConfigSection, ConfigKey, *UpToDateKey, IniFile);
		GConfig->RemoveKey(ConfigSection, SampledForKey, IniFile);
		GConfig->RemoveKey(ConfigSection, SampleRoundKey, IniFile);
		GConfig->Flush(false, IniFile);
	}

	/**
	 * Checks the round IniFile holds for this candidate list and records the outcome there: the last clean round
	 * marks the set up to date and an earlier one stores the next round. A round that finds an out-of-date
	 * candidate records nothing, so the caller's prompt comes back on the next startup until the fix is made.
	 */
	FSampleRound CheckAndRecordRound(const FString& IniFile, const FString& UpToDateKey, int32 NumCandidates, TFunctionRef<bool(int32)> IsOutOfDate)
	{
		// A stored round only means something for the candidate list it was counted on.
		const FString SampledFor = FString::Printf(TEXT("%s;%d"), *UpToDateKey, NumCandidates);
		FString LastSampledFor;
		int32 Round = 0;
		if (GConfig->GetString(ConfigSection, SampledForKey, LastSampledFor, IniFile) && LastSampledFor == SampledFor)
		{
			GConfig->GetInt(ConfigSection, SampleRoundKey, Round, IniFile);
		}

		const FSampleRound Sample = CheckSampleRound(NumCandidates, Round, IsOutOfDate);
		if (Sample.OutOfDate == INDEX_NONE)
		{
			if (Sample.NextRound == INDEX_NONE)
			{
				UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: all %d Convai MetaHuman animations are up to date for this project's skeleton"), NumCandidates);
				MarkUpToDate(IniFile, UpToDateKey);
			}
			else
			{
				UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: %d sampled of %d Convai MetaHuman animations are up to date for this project's skeleton; later startups check the rest"), Sample.Checked, NumCandidates);
				GConfig->SetString(ConfigSection, SampledForKey, *SampledFor, IniFile);
				GConfig->SetInt(ConfigSection, SampleRoundKey, Sample.NextRound, IniFile);
				GConfig->Flush(false, IniFile);
			}
		}
		return Sample;
	}

	bool AskToRepairAnimations(FString& OutAcceptedPrompt)
	{
		const FText Title = LOCTEXT("PromptTitle", "Convai MetaHuman Animations");
		const FText Question = LOCTEXT("Prompt", "The current Convai animations are not retargeted for your MetaHumans, so your characters may look distorted.\n\nWould you like us to fix them? This updates and saves these animations in the Convai plugin.");
		if (!FSlateApplication::IsInitialized())
		{
			return FMessageDialog::Open(EAppMsgType::YesNo, Question, Title) == EAppReturnType::Yes;
		}

		const TSharedRef<SMessageDialog> Dialog = SNew(SMessageDialog)
			.Title(Title)
			.Message(Question)
			.Buttons({ SMessageDialog::FButton(LOCTEXT("Yes", "Yes")), SMessageDialog::FButton(LOCTEXT("No", "No")) });

		FSlateApplication& Slate = FSlateApplication::Get();
		IFileManager& Files = IFileManager::Get();
		const FString Project = FPaths::ConvertRelativePathToFull(FPaths::GetProjectFilePath());
		const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("ConvaiEditor/RetargetPose"));
		const FString Prompt = FPaths::Combine(Directory, FString::Printf(TEXT("%u-%s"), FPlatformProcess::GetCurrentProcessId(), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower()));
		const FString Pending = Prompt + TEXT(".pending");
		const FString Decline = Prompt + TEXT(".decline");
		const FString Accept = Prompt + TEXT(".accept");
		const FString Capability = Prompt + TEXT(".can-accept");
		bool bPublished = false;
		bool bTriedToPublish = false;
		TOptional<bool> ClaimedChoice;
		double NextPoll = 0.0;
		// The game ticker and MCP are blocked here. Slate pumps this event even inside the modal loop.
		const FDelegateHandle Poll = Slate.GetOnModalLoopTickEvent().AddLambda([&](float)
		{
			const double Now = FPlatformTime::Seconds();
			if (ClaimedChoice.IsSet() || Now < NextPoll || Slate.GetActiveModalWindow() != Dialog)
			{
				return;
			}
			NextPoll = Now + 0.2;
			if (!bTriedToPublish)
			{
				bTriedToPublish = true;
				const FString Temp = Prompt + TEXT(".tmp");
				bPublished = Files.MakeDirectory(*Directory, true)
					&& FFileHelper::SaveStringToFile(Project, *Capability, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
					&& FFileHelper::SaveStringToFile(Project, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
					&& Files.Move(*Pending, *Temp, false);
				Files.Delete(*Temp);
				return;
			}
			// Exactly one caller can claim .pending by renaming it to its chosen answer.
			if (!bPublished || Files.FileExists(*Pending))
			{
				return;
			}
			const bool bAccept = Files.FileExists(*Accept);
			if (bAccept == Files.FileExists(*Decline))
			{
				return;
			}
			FString ClaimedProject;
			if (!FFileHelper::LoadFileToString(ClaimedProject, bAccept ? *Accept : *Decline) || ClaimedProject != Project)
			{
				return;
			}
			if (bAccept && !Files.Move(*(Prompt + TEXT(".repairing")), *Accept, false))
			{
				return;
			}
			ClaimedChoice = bAccept;
			Dialog->RequestDestroyWindow();
		});
		const bool bClickedYes = Dialog->ShowModal() == 0;
		Slate.GetOnModalLoopTickEvent().Remove(Poll);
		Files.Delete(*Pending);
		Files.Delete(*Capability);
		Files.Delete(*Accept);
		if (ClaimedChoice.IsSet() && ClaimedChoice.GetValue())
		{
			OutAcceptedPrompt = Prompt;
		}
		else if (ClaimedChoice.IsSet())
		{
			// Acknowledge only after the window has closed and the repair will be skipped.
			Files.Move(*(Prompt + TEXT(".declined")), *Decline, false);
		}
		Files.Delete(*Decline);
		return ClaimedChoice.Get(bClickedYes);
	}

	void CheckOnStartup()
	{
		TGuardValue<bool> RunningGuard(bCheckRunning, true);
		IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();

		FARFilter Filter;
		Filter.PackagePaths.Add(TEXT("/ConvAI"));
		Filter.bRecursivePaths = true;
		Filter.ClassPaths.Add(UAnimSequence::StaticClass()->GetClassPathName());
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);

		// Only sequences whose skeleton and retarget mesh both exist can be checked and fixed.
		// Without the project's MetaHuman Common assets, resaving would break them for every project.
		TArray<FAssetData> Candidates;
		TSet<FSoftObjectPath> Skeletons;
		for (const FAssetData& Asset : Assets)
		{
			const FSoftObjectPath Skeleton = GetPathTag(Asset, TEXT("Skeleton"));
			if (Skeleton.IsNull() || !AssetRegistry.GetAssetByObjectPath(Skeleton).IsValid())
			{
				continue;
			}
			// A missing tag is resolved after loading; a retarget mesh that doesn't exist rules the sequence out.
			const FSoftObjectPath RetargetMesh = GetPathTag(Asset, TEXT("RetargetSourceAsset"));
			if (!RetargetMesh.IsNull() && !AssetRegistry.GetAssetByObjectPath(RetargetMesh).IsValid())
			{
				continue;
			}
			Candidates.Add(Asset);
			Skeletons.Add(Skeleton);
		}
		if (Candidates.Num() == 0)
		{
			UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: MetaHuman animation check skipped; the project has no MetaHuman skeleton for them"));
			return;
		}

		const FString UpToDateKey = MakeUpToDateKey(Skeletons);
		FString LastUpToDate;
		GConfig->GetString(ConfigSection, ConfigKey, LastUpToDate, GEditorPerProjectIni);
		if (LastUpToDate == UpToDateKey)
		{
			UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: MetaHuman animations already verified for this project's skeleton"));
			return;
		}

		// The rotation needs the same order on every startup, and the registry returns assets in no fixed one.
		Candidates.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
		FSampleRound Sample;
		{
			FScopedSlowTask Progress(FMath::Min(Candidates.Num(), MaxSampled), LOCTEXT("Checking", "Checking Convai MetaHuman animations..."));
			Progress.MakeDialog();
			Sample = CheckAndRecordRound(GEditorPerProjectIni, UpToDateKey, Candidates.Num(), [&Progress, &Candidates](int32 Index)
			{
				Progress.EnterProgressFrame();
				return LoadIfOutOfDate(Candidates[Index]) != nullptr;
			});
		}

		if (Sample.OutOfDate == INDEX_NONE)
		{
			return;
		}
		UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: Convai MetaHuman animations need retargeting for this project's skeleton (found after checking %d)"), Sample.Checked);
		if (FApp::IsUnattended())
		{
			return;
		}

		FString AcceptedPrompt;
		if (!AskToRepairAnimations(AcceptedPrompt))
		{
			UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: MetaHuman animation fix declined; asking again on the next startup"));
			return;
		}

		const FFixResult Result = FixAndSave(Candidates);
		UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: retargeted and saved %d Convai MetaHuman animations (%d could not be saved, %d checked)"), Result.Fixed, Result.Failed, Candidates.Num());
		if (Result.Failed == 0)
		{
			MarkUpToDate(GEditorPerProjectIni, UpToDateKey);
			Notify(FText::Format(LOCTEXT("Fixed", "Fixed {0} Convai MetaHuman animations."), Result.Fixed), SNotificationItem::CS_Success);
		}
		else
		{
			Notify(FText::Format(LOCTEXT("PartlyFixed", "Fixed {0} Convai MetaHuman animations; {1} could not be saved. See the Output Log for details."), Result.Fixed, Result.Failed), SNotificationItem::CS_Fail);
		}
		if (!AcceptedPrompt.IsEmpty())
		{
			// Keep .repairing until the completed native save counts are published atomically.
			const FString Temp = AcceptedPrompt + TEXT(".result.tmp");
			const FString Report = FString::Printf(TEXT("{\"fixed\":%d,\"failed\":%d,\"checked\":%d}"), Result.Fixed, Result.Failed, Candidates.Num());
			IFileManager& Files = IFileManager::Get();
			if (FFileHelper::SaveStringToFile(Report, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
				&& Files.Move(*(AcceptedPrompt + TEXT(".repaired")), *Temp, false))
			{
				Files.Delete(*(AcceptedPrompt + TEXT(".repairing")));
			}
			else
			{
				UE_LOG(LogConvaiEditor, Warning, TEXT("ConvaiEditor: could not publish animation repair result for %s; see the save counts above"), *AcceptedPrompt);
			}
		}
	}

	bool CanRunRequestedCheck()
	{
		return GEditor && !IsEngineExitRequested() && !IsRunningCommandlet() && !FApp::IsUnattended()
			&& FSlateApplication::IsInitialized() && !GEditor->IsPlaySessionInProgress();
	}

	void RequestAnimationCheck()
	{
		if (!CanRunRequestedCheck())
		{
			UE_LOG(LogConvaiEditor, Warning, TEXT("ConvaiEditor: run the MetaHuman animation check in the interactive editor outside Play"));
			return;
		}
		if (RequestedCheckTicker.IsValid() || bCheckRunning)
		{
			UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: MetaHuman animation check already queued or running"));
			return;
		}
		RequestedCheckTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			if (CanRunRequestedCheck())
			{
				const IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
				if (EditorInitializedHandle.IsValid() || FilesLoadedHandle.IsValid() || bCheckRunning
					|| AssetRegistry.IsLoadingAssets() || IsAsyncLoading()
					|| FSlateApplication::Get().GetActiveModalWindow().IsValid())
				{
					return true;
				}
			}

			RequestedCheckTicker.Reset();
			if (!CanRunRequestedCheck())
			{
				UE_LOG(LogConvaiEditor, Warning, TEXT("ConvaiEditor: queued MetaHuman animation check cancelled because the editor is no longer idle"));
				return false;
			}

			TArray<UPackage*> DirtyPackages;
			FEditorFileUtils::GetDirtyWorldPackages(DirtyPackages);
			FEditorFileUtils::GetDirtyContentPackages(DirtyPackages);
			if (!DirtyPackages.IsEmpty())
			{
				UE_LOG(LogConvaiEditor, Warning, TEXT("ConvaiEditor: save or resolve unsaved editor changes before checking MetaHuman animations"));
				return false;
			}

			CheckOnStartup();
			return false;
		}), 0.25f);
		UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: MetaHuman animation check queued; wait for the readiness result and any native Yes/No dialog"));
	}


	void CheckWhenAssetsAreKnown()
	{
		IAssetRegistry& AssetRegistry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		if (AssetRegistry.IsLoadingAssets())
		{
			FilesLoadedHandle = AssetRegistry.OnFilesLoaded().AddLambda([]()
			{
				FModuleManager::GetModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().OnFilesLoaded().Remove(FilesLoadedHandle);
				FilesLoadedHandle.Reset();
				CheckOnStartup();
			});
			return;
		}
		CheckOnStartup();
	}

	void OnObjectPreSave(UObject* Object, FObjectPreSaveContext SaveContext)
	{
		if (!SaveContext.IsCooking())
		{
			return;
		}
		UAnimSequence* Sequence = Cast<UAnimSequence>(Object);
		if (!UsesStoredRetargetPose(Sequence))
		{
			return;
		}
		const USkeletalMesh* RetargetMesh = Sequence->GetRetargetSourceAsset().LoadSynchronous();
		if (RetargetMesh && IsStoredPoseOutOfDate(Sequence, RetargetMesh))
		{
			// The platform data was compressed with the stale pose before this point;
			// rebuild it before the package is serialized. The plugin file is untouched.
			Sequence->UpdateRetargetSourceAssetData();
			Sequence->CacheDerivedDataForPlatform(SaveContext.GetTargetPlatform());
			UE_LOG(LogConvaiEditor, Log, TEXT("ConvaiEditor: retargeted %s for cooking"), *Sequence->GetPathName());
		}
	}
}

#if WITH_DEV_AUTOMATION_TESTS
FConvaiRetargetPoseRefresher::FSampleRound FConvaiRetargetPoseRefresher::CheckAndRecordRoundForTesting(
	const FString& IniFile, const FString& UpToDateKey, int32 NumCandidates, TFunctionRef<bool(int32)> IsOutOfDate)
{
	return CheckAndRecordRound(IniFile, UpToDateKey, NumCandidates, IsOutOfDate);
}
#endif

void FConvaiRetargetPoseRefresher::Register()
{
	PreSaveHandle = FCoreUObjectDelegates::OnObjectPreSave.AddStatic(&OnObjectPreSave);

	if (GIsEditor && !IsRunningCommandlet())
	{
		RequestedCheckCommand = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("Convai.CheckMetaHumanAnimations"),
			TEXT("Queue the native MetaHuman animation readiness check after asset discovery. Save work before running; any repair still requires agreement in its Yes/No prompt."),
			FConsoleCommandDelegate::CreateStatic(&RequestAnimationCheck),
			ECVF_Default);
		EditorInitializedHandle = FEditorDelegates::OnEditorInitialized.AddLambda([](double)
		{
			FEditorDelegates::OnEditorInitialized.Remove(EditorInitializedHandle);
			EditorInitializedHandle.Reset();
			CheckWhenAssetsAreKnown();
		});
	}
}

void FConvaiRetargetPoseRefresher::Unregister()
{
	FCoreUObjectDelegates::OnObjectPreSave.Remove(PreSaveHandle);
	PreSaveHandle.Reset();
	if (RequestedCheckCommand)
	{
		IConsoleManager::Get().UnregisterConsoleObject(RequestedCheckCommand);
		RequestedCheckCommand = nullptr;
	}
	if (RequestedCheckTicker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(RequestedCheckTicker);
		RequestedCheckTicker.Reset();
	}
	if (EditorInitializedHandle.IsValid())
	{
		FEditorDelegates::OnEditorInitialized.Remove(EditorInitializedHandle);
		EditorInitializedHandle.Reset();
	}
	if (FilesLoadedHandle.IsValid())
	{
		if (FAssetRegistryModule* AssetRegistry = FModuleManager::GetModulePtr<FAssetRegistryModule>(TEXT("AssetRegistry")))
		{
			AssetRegistry->Get().OnFilesLoaded().Remove(FilesLoadedHandle);
		}
		FilesLoadedHandle.Reset();
	}
}

#undef LOCTEXT_NAMESPACE

#else

void FConvaiRetargetPoseRefresher::Register() {}
void FConvaiRetargetPoseRefresher::Unregister() {}

#endif
