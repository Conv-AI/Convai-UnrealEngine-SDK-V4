// Copyright Convai Inc. All Rights Reserved.

#include "ConvaiFabImportBridge.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace ConvaiFabImport
{
    // Fab is optional and FFabAssetMetadata has no public Python constructor.
    // Fill the reflected parameters by name, failing closed on a schema change.
    static bool Fill(UFunction* Action, uint8* Params, const FString& Id, const FString& Name,
        const FString& Namespace, const FString& Type, const FString& Url, const TArray<FString>& Bases)
    {
        auto* Download = FindFProperty<FStrProperty>(Action, TEXT("DownloadUrl"));
        auto* Metadata = FindFProperty<FStructProperty>(Action, TEXT("AssetMetadata"));
        if (!Download || !Metadata || Action->NumParms != 2 ||
            Metadata->Struct->GetPathName() != TEXT("/Script/Fab.FabAssetMetadata"))
        {
            return false;
        }
        Download->SetPropertyValue_InContainer(Params, Url);
        void* Data = Metadata->ContainerPtrToValuePtr<void>(Params);
        auto Set = [Data, Metadata](FName Key, const FString& Value)
        {
            auto* Field = FindFProperty<FStrProperty>(Metadata->Struct, Key);
            if (Field) { Field->SetPropertyValue_InContainer(Data, Value); }
            return Field != nullptr;
        };
        auto* Array = FindFProperty<FArrayProperty>(Metadata->Struct, TEXT("DistributionPointBaseUrls"));
        if (!Array || !CastField<FStrProperty>(Array->Inner)) { return false; }
        *Array->ContainerPtrToValuePtr<TArray<FString>>(Data) = Bases;
        return Set(TEXT("AssetId"), Id) && Set(TEXT("AssetName"), Name) &&
            Set(TEXT("AssetNamespace"), Namespace) && Set(TEXT("ListingType"), Type) &&
            Set(TEXT("AssetType"), TEXT("unreal-engine"));
    }
}

bool UConvaiFabImportBridge::RequestFabAssetPack(const FString& AssetId, const FString& AssetName,
    const FString& AssetNamespace, const FString& ListingType, const FString& ManifestUrl,
    const TArray<FString>& BaseUrls)
{
    if (!IsInGameThread() || IsRunningCommandlet() || AssetId.IsEmpty() || AssetNamespace.IsEmpty()
        || ManifestUrl.Contains(TEXT(",")) || !BaseUrls.ContainsByPredicate([&](const FString& Base)
        { return ManifestUrl.StartsWith(Base + TEXT("/"), ESearchCase::CaseSensitive); }))
    {
        return false;
    }
    for (const FString& Base : BaseUrls)
    {
        FString Host = Base;
        if (!Host.RemoveFromStart(TEXT("https://")) || Base.Contains(TEXT(",")) || Base.Contains(TEXT("\\"))
            || Base.Contains(TEXT("?")) || Base.Contains(TEXT("#")) || Base.Contains(TEXT("@"))) { return false; }
        int32 Slash;
        if (Host.FindChar('/', Slash)) { Host.LeftInline(Slash); }
        if (!Host.EndsWith(TEXT(".epicgames.com")) && !Host.EndsWith(TEXT(".epicgamescdn.com"))
            && !Host.EndsWith(TEXT(".akamaized.net")) && !Host.EndsWith(TEXT(".cloudfront.net"))
            && !Host.EndsWith(TEXT(".fastly.net"))) { return false; }
    }
    UClass* Class = FindObject<UClass>(nullptr, TEXT("/Script/Fab.FabBrowserApi"));
    UObject* Api = Class ? Class->GetDefaultObject() : nullptr;
    UFunction* Action = Api ? Api->FindFunction(TEXT("AddToProject")) : nullptr;
    if (!Action) { return false; }
    FStructOnScope Params(Action);
    if (!ConvaiFabImport::Fill(Action, Params.GetStructMemory(), AssetId, AssetName,
        AssetNamespace, ListingType, ManifestUrl, BaseUrls)) { return false; }
    Api->ProcessEvent(Action, Params.GetStructMemory());
    return true;
}
