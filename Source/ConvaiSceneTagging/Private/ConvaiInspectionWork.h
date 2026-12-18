// Copyright Convai. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "ConvaiInspection.h"
#include "ConvaiVisionService.h"

namespace ConvaiInspect
{
using FVision = FConvaiVisionService;

TArray<FString> ParseAnswers(FString Text, int32 Count);

struct FWork : TSharedFromThis<FWork>
{
	FString Character, Question;
	TArray<FConvaiInspectionTarget> Targets;
	TFunction<bool()> StillValid;
	IConvaiObjectInspection::FComplete Complete;
	TArray<FString> Answers;
	TArray<int32> Slots;
	TArray<FVision::FVisionImage> Sheets;
	TArray<TArray<FColor>> Cells;
	TArray<FVector> Directions;
	int32 Next = 0;
	bool bWaiting = false;
	double Started = FPlatformTime::Seconds();

	bool CaptureNext();
	void Send();
	bool Tick();
};
}
