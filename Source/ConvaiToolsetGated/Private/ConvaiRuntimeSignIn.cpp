// Copyright Convai Inc. All Rights Reserved.

#include "ConvaiToolset.h"

#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Services/ConfigurationService.h"
#include "Services/ConvaiDIContainer.h"
#include "Services/IApiValidationService.h"
#include "Services/IAuthWindowManager.h"
#include "Services/IWelcomeWindowManager.h"
#include "Services/OAuth/IOAuthAuthenticationService.h"

namespace
{
FConvaiRuntimeStatus RuntimeStatus(bool bRequestWindow)
{
	FConvaiRuntimeStatus Status;
	if (!IsInGameThread() || !FConvaiDIContainerManager::IsInitialized())
	{
		return Status;
	}

	auto& Services = FConvaiDIContainerManager::Get();
	auto Config = Services.Resolve<IConfigurationService>();
	auto Validation = Services.Resolve<IApiValidationService>();
	if (Config.IsFailure() || Validation.IsFailure())
	{
		return Status;
	}

	const auto& Settings = Config.GetValue();
	const auto& Validator = Validation.GetValue();
	if (Validator->IsValidatingAuthentication() || Validator->IsValidatingApiKey() || Validator->IsValidatingAuthToken())
	{
		Status.Account = TEXT("Checking");
	}
	else if (!Settings->HasAuthentication())
	{
		Status.Account = TEXT("Missing");
	}
	else
	{
		// Presence alone cannot establish a working connection. Never return keys, identity or server messages.
		Status.Account = TEXT("Configured");
		const auto Result = Validator->GetLastAuthenticationValidationResultDetailed();
		if (Result.IsSet())
		{
			if (Result->bIsValid)
			{
				Status.Account = TEXT("Validated");
			}
			else if (Result->ErrorType == EApiValidationError::InvalidCredentials || Result->ErrorType == EApiValidationError::InvalidFormat)
			{
				Status.Account = TEXT("Rejected");
			}
			else
			{
				Status.Account = TEXT("ValidationFailed");
			}
		}
	}

	if (!GEditor || IsRunningCommandlet() || FApp::IsUnattended() ||
		FParse::Param(FCommandLine::Get(), TEXT("RenderOffscreen")) ||
		!FSlateApplication::IsInitialized() || !Settings->IsEditorUIEnabled())
	{
		Status.Window = TEXT("Unavailable");
		return Status;
	}

	auto Auth = Services.Resolve<IAuthWindowManager>();
	auto Login = Services.Resolve<IOAuthAuthenticationService>();
	auto Welcome = Services.Resolve<IWelcomeWindowManager>();
	if (Auth.IsFailure() || Login.IsFailure() || Welcome.IsFailure())
	{
		return Status;
	}

	// The welcome manager resets authentication on Show. Never restart an active flow.
	if (Auth.GetValue()->IsAuthWindowOpen() || Login.GetValue()->IsAuthInProgress())
	{
		Status.Window = TEXT("Authenticating");
		return Status;
	}
	const auto& Panel = Welcome.GetValue();
	if (bRequestWindow && (Status.Account == TEXT("Missing") || Status.Account == TEXT("Rejected")))
	{
		if (GEditor->PlayWorld || FSlateApplication::Get().GetActiveModalWindow().IsValid())
		{
			Status.Window = TEXT("Busy");
			return Status;
		}
		if (Panel->IsWelcomeWindowOpen())
		{
			Panel->BringWelcomeWindowToFront();
		}
		else
		{
			Panel->ShowWelcomeWindow();
		}
	}
	Status.Window = Panel->IsWelcomeWindowOpen() ? TEXT("Welcome") : TEXT("Closed");
	return Status;
}
}

FConvaiRuntimeStatus UConvaiSetupToolset::GetConvaiRuntimeStatus()
{
	return RuntimeStatus(false);
}

FConvaiRuntimeStatus UConvaiSetupToolset::OpenConvaiSignIn()
{
	return RuntimeStatus(true);
}
