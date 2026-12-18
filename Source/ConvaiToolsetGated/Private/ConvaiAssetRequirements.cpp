// Copyright Convai Inc. All Rights Reserved.

#include "ConvaiToolset.h"

#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Interfaces/IProjectManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/Text/SRichTextBlock.h"
#include "Widgets/Text/STextBlock.h"

namespace ConvaiAssetRequirements
{
	// UE 5.8 keeps UAssetGuideline::EnableMissingGuidelines private. Use its
	// bound Slate action so the editor owns INI validation, persistence and restart UI.
	struct FPending
	{
		TWeakPtr<SNotificationItem> Item;
		TWeakPtr<SButton> Enable;
		FString Details;
	};

	static TMap<FString, FPending> Pending;

	static void Inspect(const TSharedRef<SWidget>& Widget, FPending& Entry, TSharedPtr<SButton> ParentButton = nullptr)
	{
		const FName Type = Widget->GetType();
		if (Type == TEXT("SButton"))
		{
			ParentButton = StaticCastSharedRef<SButton>(Widget);
		}
		else if (Type == TEXT("STextBlock") && ParentButton)
		{
			const FText Text = StaticCastSharedRef<STextBlock>(Widget)->GetText();
			// The spelling is the engine's LOCTEXT_NAMESPACE in AssetGuideline.cpp.
			if (FTextInspector::GetNamespace(Text).Get(FString()) == TEXT("AssetGuideine") &&
				FTextInspector::GetKey(Text).Get(FString()) == TEXT("GuidelineEnableMissing"))
			{
				Entry.Enable = ParentButton;
			}
		}
		else if (Type == TEXT("SRichTextBlock") && !ParentButton)
		{
			Entry.Details = StaticCastSharedRef<SRichTextBlock>(Widget)->GetText().ToString();
		}

		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			Inspect(Children->GetChildAt(Index), Entry, ParentButton);
		}
	}

	static void Collect(const TSharedRef<SWidget>& Widget, TArray<FPending>& Results)
	{
		if (Widget->GetType() == TEXT("SNotificationItemImpl"))
		{
			FPending Entry;
			const auto Item = StaticCastSharedRef<SNotificationItem>(Widget);
			if (Item->GetCompletionState() == SNotificationItem::CS_None)
			{
				Entry.Item = Item;
				Inspect(Widget, Entry);
				if (Entry.Enable.IsValid() && !Entry.Details.IsEmpty())
				{
					Results.Add(MoveTemp(Entry));
				}
			}
			return;
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			Collect(Children->GetChildAt(Index), Results);
		}
	}

	static void Refresh()
	{
		TArray<FPending> Active;
		TArray<TSharedRef<SWindow>> Windows;
		FSlateNotificationManager::Get().GetWindows(Windows);
		for (const auto& Window : Windows)
		{
			Collect(Window, Active);
		}
		TMap<FString, FPending> Current;
		for (const FPending& Entry : Active)
		{
			const FString* Id = nullptr;
			for (const auto& Pair : Pending)
			{
				if (Pair.Value.Enable.Pin() == Entry.Enable.Pin() && Pair.Value.Details == Entry.Details)
				{
					Id = &Pair.Key;
					break;
				}
			}
			Current.Add(Id ? *Id : FGuid::NewGuid().ToString(), Entry);
		}
		Pending = MoveTemp(Current);
	}
}

FString UConvaiSetupToolset::ListPendingAssetRequirements()
{
	using namespace ConvaiAssetRequirements;
	if (!IsInGameThread() || !FSlateApplication::IsInitialized() || IsRunningCommandlet())
	{
		return TEXT("Unavailable. Requires a running interactive editor.");
	}
	Refresh();
	FString Result;
	for (const auto& Pair : Pending)
	{
		Result += FString::Printf(TEXT("NotificationId=%s\n%s\n"), *Pair.Key, *Pair.Value.Details);
	}
	return Result.IsEmpty() ? TEXT("No pending Enable Missing notifications. Check compile results separately.") : Result;
}

FString UConvaiSetupToolset::EnableMissingAssetRequirements(const FString& NotificationId)
{
	using namespace ConvaiAssetRequirements;
	if (!IsInGameThread() || !FSlateApplication::IsInitialized() || IsRunningCommandlet())
	{
		return TEXT("Unavailable. Requires a running interactive editor.");
	}
	if (!Pending.Contains(NotificationId))
	{
		return TEXT("Unknown notification. List pending requirements first.");
	}
	Refresh();
	FPending Entry;
	if (!Pending.RemoveAndCopyValue(NotificationId, Entry))
	{
		return TEXT("Notification changed or expired. List pending requirements again.");
	}
	const auto Button = Entry.Enable.Pin();
	const auto Item = Entry.Item.Pin();
	bool bCanModify = true;
	GConfig->GetBool(TEXT("EditorSettings"), TEXT("bCanModifyPluginsFromBrowser"), bCanModify, GEditorIni);
	if (!bCanModify || !Item || !Button || !Button->IsEnabled() || !Button->GetVisibility().IsVisible() ||
		FSlateApplication::Get().GetActiveModalWindow().IsValid() || IProjectManager::Get().IsCurrentProjectDirty())
	{
		return TEXT("Blocked. Check editor permissions, modal dialogs and unsaved project descriptor changes.");
	}
	Button->SimulateClick();
	if (Item->GetCompletionState() != SNotificationItem::CS_Success)
	{
		return TEXT("Unreal did not confirm success. Check project files for partial changes and review the log.");
	}
	return TEXT("Unreal applied the requirements. Restart required. Protect unsaved work, reconnect and verify compilation.");
}
