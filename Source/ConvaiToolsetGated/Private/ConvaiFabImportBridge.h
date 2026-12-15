// Copyright Convai Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "ConvaiFabImportBridge.generated.h"

// Private adapter for Python to pass Fab delivery metadata to Unreal.
// Keep it outside ToolsetDefinition so signed delivery URLs stay internal.
UCLASS(MinimalAPI)
class UConvaiFabImportBridge : public UObject
{
    GENERATED_BODY()

public:
    UFUNCTION()
    static bool RequestFabAssetPack(const FString& AssetId, const FString& AssetName,
        const FString& AssetNamespace, const FString& ListingType, const FString& ManifestUrl,
        const TArray<FString>& BaseUrls);
};
