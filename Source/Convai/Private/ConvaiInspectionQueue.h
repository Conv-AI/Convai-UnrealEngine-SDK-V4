// Copyright Convai. All Rights Reserved.
#pragma once

#include "ConvaiInspection.h"

// A burst closes on the existing context quiet window (bounded by its maximum).
// Its deadline is independent of the quiet window: network completion order never
// decides which requests belong together.
struct FConvaiInspectionQueue
{
	struct FJob
	{
		FGuid Id = FGuid::NewGuid();
		TArray<FConvaiInspectionTarget> Targets;
		FString Focus;
		TArray<FString> Answers;
		bool bContext = false;
		bool bDone = false;
		bool bTimedOut = false;

		void Finish(TArray<FString> Values)
		{
			if (bDone) return;
			bDone = true;
			if (Values.Num() == Targets.Num()) Answers = MoveTemp(Values);
		}
	};
	struct FBurst
	{
		TArray<TSharedPtr<FJob>> Jobs;
		double Close = 0;
		double Limit = 0;
		double Deadline = 0;
	};
	static void Deliver(class UConvaiChatbotComponent& Bot, const FBurst& Group, TFunctionRef<bool()> Current);
	TArray<FBurst> Bursts;

	void Add(TSharedPtr<FJob> Job, double Now, double Quiet, double MaxWindow)
	{
		if (Bursts.IsEmpty() || Now >= Bursts.Last().Close)
		{
			Bursts.AddDefaulted_GetRef().Limit = Now + FMath::Max(Quiet, MaxWindow);
		}
		FBurst& Group = Bursts.Last();
		Group.Close = FMath::Min(Now + Quiet, Group.Limit);
		Group.Deadline = Group.Close + 30.0;
		Group.Jobs.Add(MoveTemp(Job));
	}

	bool Take(double Now, FBurst& Out)
	{
		if (Bursts.IsEmpty() || Now < Bursts[0].Close) return false;
		for (auto& Job : Bursts[0].Jobs)
		{
			if (Job->bDone) continue;
			if (Now < Bursts[0].Deadline) return false;
			Job->bTimedOut = true;
			Job->Finish({});
		}
		Out = MoveTemp(Bursts[0]);
		Bursts.RemoveAt(0);
		return true;
	}
};
