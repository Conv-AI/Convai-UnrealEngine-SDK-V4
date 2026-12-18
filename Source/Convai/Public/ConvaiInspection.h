// Copyright Convai. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Features/IModularFeature.h"
#include "ConvaiInspection.generated.h"

USTRUCT(BlueprintType)
struct CONVAI_API FConvaiInspectionResult
{
	GENERATED_BODY()

	/** Original array index, including unavailable objects. */
	UPROPERTY(BlueprintReadOnly, Category="Convai|Inspection")
	int32 Index = 0;

	UPROPERTY(BlueprintReadOnly, Category="Convai|Inspection")
	AActor* Actor = nullptr;

	UPROPERTY(BlueprintReadOnly, Category="Convai|Inspection")
	FString Answer;

	/** Empty on success. No HTTP bodies or credentials. */
	UPROPERTY(BlueprintReadOnly, Category="Convai|Inspection")
	FString Error;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FConvaiObjectsInspected, FGuid, RequestId,
	const TArray<FConvaiInspectionResult>&, Results);

struct FConvaiInspectionTarget
{
	TWeakObjectPtr<AActor> Actor;
	TWeakObjectPtr<USceneComponent> Component;
	bool bScoped = false;
	FString Name;
};

// The platform-specific capture module depends on Convai, never the reverse.
class IConvaiObjectInspection : public IModularFeature
{
public:
	static FName Feature() { return TEXT("ConvaiObjectInspection"); }
	using FComplete = TFunction<void(TArray<FString>)>;
	/** Game thread only. Each entry is a plain answer, or empty on failure. */
	virtual void Inspect(const FString& Character, const FString& Question,
		TArray<FConvaiInspectionTarget> Targets, TFunction<bool()> StillValid, FComplete Complete) = 0;
};
