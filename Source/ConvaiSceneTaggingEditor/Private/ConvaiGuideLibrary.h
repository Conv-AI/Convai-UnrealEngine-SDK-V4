// Copyright Convai. All Rights Reserved.
#pragma once

#include "Kismet/BlueprintFunctionLibrary.h"
#include "ConvaiGuideLibrary.generated.h"

class UConvaiObjectComponent;

/** Thin editor bridge to the same review, apply and movement-point code used by Slate. */
UCLASS()
class UConvaiGuideLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()
public:
    UFUNCTION(BlueprintCallable, Category="Convai|Scene Objects")
    static FString ReviewObjects(const TArray<AActor*>& Actors, const FString& VisionCharacterId, const FString& Context);

    UFUNCTION(BlueprintCallable, Category="Convai|Scene Objects")
    static FString ReadReview();

    UFUNCTION(BlueprintCallable, Category="Convai|Scene Objects")
    static FString ApplyObject(AActor* Actor, const FString& DisplayName, const FString& Description);

    UFUNCTION(BlueprintCallable, Category="Convai|Scene Objects")
    static FString GenerateStandingPoints(UConvaiObjectComponent* Component);
};
