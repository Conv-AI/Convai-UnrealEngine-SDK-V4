// Copyright Convai. All Rights Reserved.
#include "ConvaiGuideLibrary.h"
#include "ConvaiObjectComponent.h"
#include "ConvaiSceneTaggingEditor.h"
#include "Editor.h"
#include "GameFramework/Actor.h"
#include "SceneAutoTaggerApply.h"
#include "SceneAutoTaggerController.h"
#include "SceneObjects/ConvaiMovementPointGenerator.h"
#include "Serialization/JsonSerializer.h"

namespace ConvaiGuide
{
    static bool InEditor(const AActor* Actor)
    {
        return IsInGameThread() && GEditor && !GEditor->PlayWorld && IsValid(Actor)
            && Actor->GetWorld() && Actor->GetWorld() == GEditor->GetEditorWorldContext().World()
            && !Actor->IsTemplate() && !Actor->IsActorBeingDestroyed();
    }

    static FString Json(const TSharedRef<FJsonObject>& Data)
    {
        FString Result;
        FJsonSerializer::Serialize(Data, TJsonWriterFactory<>::Create(&Result));
        return Result;
    }

    static FString Error(const FString& Why)
    {
        auto Data = MakeShared<FJsonObject>();
        Data->SetStringField(TEXT("error"), Why);
        return Json(Data);
    }

    static TSharedPtr<FSceneAutoTaggerController>& Review()
    {
        return FModuleManager::GetModuleChecked<FConvaiSceneTaggingEditorModule>(TEXT("ConvaiSceneTaggingEditor")).GuideReview;
    }
}

FString UConvaiGuideLibrary::ReviewObjects(const TArray<AActor*>& Actors, const FString& VisionCharacterId, const FString& Context)
{
    if (Actors.Num() == 0 || VisionCharacterId.TrimStartAndEnd().IsEmpty())
        return ConvaiGuide::Error(TEXT("Provide explicit actors and a Vision character ID."));
    FSceneAutoTaggerRunOptions Options;
    for (AActor* Actor : Actors)
    {
        if (!ConvaiGuide::InEditor(Actor))
            return ConvaiGuide::Error(TEXT("Select only live actors in the current editor world outside Play."));
        Options.ScopedActors.AddUnique(TWeakObjectPtr<AActor>(Actor));
    }
    auto& Review = ConvaiGuide::Review();
    if (Review && Review->IsBusy())
        return ConvaiGuide::Error(TEXT("A review is running. Poll read_guide_review."));
    if (!Review) Review = MakeShared<FSceneAutoTaggerController>();
    Options.VisionCharacterID = VisionCharacterId;
    Options.SceneContext = Context;
    Options.bForceAnalyzeScopedActors = true;
    Review->StartExploration(Actors[0]->GetWorld(), Options);
    return ReadReview();
}

FString UConvaiGuideLibrary::ReadReview()
{
    if (!IsInGameThread() || !GEditor || GEditor->PlayWorld)
        return ConvaiGuide::Error(TEXT("Read the review in the editor outside Play."));
    auto& Review = ConvaiGuide::Review();
    if (!Review) return ConvaiGuide::Error(TEXT("No tool review started."));
    auto Data = MakeShared<FJsonObject>();
    Data->SetBoolField(TEXT("busy"), Review->IsBusy());
    Data->SetStringField(TEXT("status"), Review->GetProgress().Message.ToString());
    if (!Review->GetLastError().IsEmpty()) Data->SetStringField(TEXT("error"), Review->GetLastError());
    TArray<TSharedPtr<FJsonValue>> Rows;
    for (const auto& Candidate : Review->GetCandidates())
    {
        if (!Candidate || !ConvaiGuide::InEditor(Candidate->Actor.Get())) continue;
        auto Row = MakeShared<FJsonObject>();
        Row->SetStringField(TEXT("actor"), Candidate->Actor->GetPathName());
        Row->SetStringField(TEXT("name"), Candidate->SuggestedName);
        Row->SetStringField(TEXT("description"), Candidate->Description);
        Row->SetStringField(TEXT("source"), LexToString(Candidate->Source));
        Row->SetStringField(TEXT("error"), Candidate->Error);
        Row->SetBoolField(TEXT("complete"), Candidate->bTagComplete);
        Rows.Add(MakeShared<FJsonValueObject>(Row));
    }
    Data->SetArrayField(TEXT("candidates"), Rows);
    return ConvaiGuide::Json(Data);
}

FString UConvaiGuideLibrary::ApplyObject(AActor* Actor, const FString& DisplayName, const FString& Description)
{
    if (!ConvaiGuide::InEditor(Actor) || DisplayName.TrimStartAndEnd().IsEmpty() || Description.TrimStartAndEnd().IsEmpty())
        return ConvaiGuide::Error(TEXT("Provide a live editor actor, name and description outside Play."));
    FSceneAutoTaggerApplyRequest Request;
    Request.Actor = Actor;
    Request.Name = DisplayName;
    Request.Description = Description;
    const auto Result = FSceneAutoTaggerApply::ApplyAcceptedRequests({Request});
    if (Result.ActorOutcomes.Num() != 1) return ConvaiGuide::Error(TEXT("No apply result."));
    const auto& Outcome = Result.ActorOutcomes[0];
    if (!Outcome.WasApplied() || !Outcome.Component.IsValid()) return ConvaiGuide::Error(Outcome.Message.ToString());
    auto Data = MakeShared<FJsonObject>();
    Data->SetStringField(TEXT("component"), Outcome.Component->GetPathName());
    Data->SetBoolField(TEXT("changed"), Outcome.ChangedEditorState());
    return ConvaiGuide::Json(Data);
}

FString UConvaiGuideLibrary::GenerateStandingPoints(UConvaiObjectComponent* Component)
{
    if (!IsValid(Component) || !ConvaiGuide::InEditor(Component->GetOwner()))
        return ConvaiGuide::Error(TEXT("Provide a live Convai Object component in the current editor world."));
    const auto Result = FConvaiMovementPointGenerator::Apply(
        {TWeakObjectPtr<UConvaiObjectComponent>(Component)}, EConvaiMovementPointGenerationOperation::Generate);
    auto Data = MakeShared<FJsonObject>();
    Data->SetNumberField(TEXT("generated"), Result.GeneratedPoints);
    Data->SetNumberField(TEXT("manual"), FConvaiMovementPointGenerator::CountManualPoints(*Component));
    Data->SetNumberField(TEXT("existing"), Result.ExistingPointComponents);
    Data->SetNumberField(TEXT("missingNavigation"), Result.MissingNavigationComponents);
    Data->SetNumberField(TEXT("noVisibleCandidate"), Result.NoValidCandidateComponents);
    Data->SetNumberField(TEXT("skipped"), Result.SkippedComponents);
    return ConvaiGuide::Json(Data);
}
