// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerReportsV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "PlayerReportList.h"

namespace RH_PlayerReportsV2_Private
{
	const FRH_PlayerDataState& UnknownState()
	{
		static const FRH_PlayerDataState State;
		return State;
	}

	/** Reads one page of reports with either reports call (they share request fields and response model) */
	template<typename TraitsType>
	TFuture<FRH_PlayerReportsResult> CallReadReports(URH_PlayerReportsV2* Owner, const TSharedRef<typename TraitsType::API>& API, const FAuthContextPtr& AuthContext,
		bool bSent, const FString& Cursor, int32 PageSize, int32 Priority)
	{
		const FGuid PlayerUuid = Owner->GetPlayerUuid();
		const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);

		typename TraitsType::Request Request;
		Request.PlayerUuid = PlayerUuid;
		Request.AuthContext = AuthContext;
		if (!Cursor.IsEmpty())
		{
			Request.Cursor = Cursor;
		}
		if (PageSize > 0)
		{
			Request.PageSize = PageSize;
		}

		TWeakObjectPtr<URH_PlayerReportsV2> WeakOwner(Owner);
		return RH::Then(RH::CallAPI<TraitsType>(API, Request, Priority), Owner,
			[WeakOwner, PlayerUuid, ViewerUuid, bSent](RH::TAPIResponse<TraitsType> Response) -> FRH_PlayerReportsResult
			{
				FRH_PlayerReportsResult Result;
				Result.PlayerUuid = PlayerUuid;
				Result.ViewerUuid = ViewerUuid;
				const TCHAR* What = bSent ? TEXT("Reports sent") : TEXT("Reports received");
				if (!Response.IsValid())
				{
					Result.ErrorMessage = FString::Printf(TEXT("%s request could not be sent"), What);
					return Result;
				}
				if (!Response->IsSuccessful())
				{
					Result.ErrorInfo = FRH_ErrorInfo(*Response);
					Result.ErrorMessage = FString::Printf(TEXT("%s request failed with code %d"), What, static_cast<int32>(Response->GetHttpResponseCode()));
					return Result;
				}

				const FRHAPI_PlayerReportList* Content = Response->TryGetDefaultContentAsPointer();
				if (Content == nullptr)
				{
					Result.ErrorInfo = FRH_ErrorInfo(*Response);
					Result.ErrorMessage = FString::Printf(TEXT("%s response had no content"), What);
					return Result;
				}

				Result.Reports = Content->GetReports();
				if (const FString* NextCursor = Content->GetNextCursorOrNull())
				{
					Result.NextCursor = *NextCursor;
				}
				Result.bSuccess = true;

				if (URH_PlayerReportsV2* Pinned = WeakOwner.Get())
				{
					Pinned->MergeReports(ViewerUuid, bSent, Result.Reports);
				}
				return Result;
			});
	}
}

URH_PlayerInfoV2* URH_PlayerReportsV2::GetPlayer() const
{
	return Cast<URH_PlayerInfoV2>(GetOuter());
}

FGuid URH_PlayerReportsV2::GetPlayerUuid() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetPlayerUuid() : FGuid();
}

URH_PlayerDirectory* URH_PlayerReportsV2::GetDirectory() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetDirectory() : nullptr;
}

FAuthContextPtr URH_PlayerReportsV2::ResolveReadAuthContext(const FRH_PlayerRequestOptions& Options) const
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	return Directory != nullptr ? Directory->ResolveAuthContextForPlayer(GetPlayerUuid(), Options) : Options.AuthContext;
}

FGuid URH_PlayerReportsV2::GetDefaultViewerUuid() const
{
	return RH_PlayerData::GetViewerUuid(ResolveReadAuthContext(FRH_PlayerRequestOptions()));
}

const FRH_PlayerDataState& URH_PlayerReportsV2::GetState() const
{
	return GetStateForViewer(GetDefaultViewerUuid());
}

const FRH_PlayerDataState& URH_PlayerReportsV2::GetStateForViewer(const FGuid& ViewerUuid) const
{
	const FRH_PlayerReportsView* View = Views.Find(ViewerUuid);
	return View != nullptr ? View->State : RH_PlayerReportsV2_Private::UnknownState();
}

TArray<FRHAPI_PlayerReport> URH_PlayerReportsV2::GetReportsSent() const
{
	const FRH_PlayerReportsView* View = Views.Find(GetDefaultViewerUuid());
	return View != nullptr ? View->ReportsSent : TArray<FRHAPI_PlayerReport>();
}

TArray<FRHAPI_PlayerReport> URH_PlayerReportsV2::GetReportsReceived() const
{
	const FRH_PlayerReportsView* View = Views.Find(GetDefaultViewerUuid());
	return View != nullptr ? View->ReportsReceived : TArray<FRHAPI_PlayerReport>();
}

bool URH_PlayerReportsV2::HasSentReportAbout(const FGuid& TargetPlayerUuid) const
{
	const FRH_PlayerReportsView* View = Views.Find(GetDefaultViewerUuid());
	if (View == nullptr)
	{
		return false;
	}
	for (const FRHAPI_PlayerReport& Report : View->ReportsSent)
	{
		if (Report.TargetPlayerUuid == TargetPlayerUuid)
		{
			return true;
		}
	}
	return false;
}

void URH_PlayerReportsV2::MergeReports(const FGuid& ViewerUuid, bool bSent, const TArray<FRHAPI_PlayerReport>& InReports)
{
	FRH_PlayerReportsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	TArray<FRHAPI_PlayerReport>& List = bSent ? View.ReportsSent : View.ReportsReceived;

	bool bChanged = false;
	for (const FRHAPI_PlayerReport& Report : InReports)
	{
		FRHAPI_PlayerReport* Existing = List.FindByPredicate([&Report](const FRHAPI_PlayerReport& Held)
		{
			return Held.ReportId == Report.ReportId;
		});
		if (Existing == nullptr)
		{
			List.Add(Report);
			bChanged = true;
		}
		else if (!RH_PlayerData::ModelsEqual(*Existing, Report))
		{
			*Existing = Report;
			bChanged = true;
		}
	}

	if (bChanged)
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Reports);
		}
	}
}

TFuture<FRH_PlayerReportsResult> URH_PlayerReportsV2::ReadReports(const FAuthContextPtr& AuthContext, bool bSent, const FString& Cursor, int32 PageSize)
{
	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		FRH_PlayerReportsResult Failure;
		Failure.PlayerUuid = GetPlayerUuid();
		Failure.ErrorMessage = TEXT("Not logged in");
		return MakeFulfilledPromise<FRH_PlayerReportsResult>(MoveTemp(Failure)).GetFuture();
	}

	const URH_IntegrationSettings* IntegrationSettings = GetDefault<URH_IntegrationSettings>();
	TFuture<FRH_PlayerReportsResult> Read = bSent
		? RH_PlayerReportsV2_Private::CallReadReports<TGetReportsSent>(this, RH_APIs::GetReportsAPI(), AuthContext, true, Cursor, PageSize, IntegrationSettings->GetPlayerReportsSentPriority)
		: RH_PlayerReportsV2_Private::CallReadReports<TGetReportsReceived>(this, RH_APIs::GetReportsAPI(), AuthContext, false, Cursor, PageSize, IntegrationSettings->GetPlayerReportsReceivedPriority);

	// the cursor where the reads stop, for reading on
	return RH::Then(MoveTemp(Read), this, [this, bSent](FRH_PlayerReportsResult Result) -> FRH_PlayerReportsResult
	{
		if (Result.bSuccess)
		{
			FRH_PlayerReportsView& View = Views.FindOrAdd(Result.ViewerUuid);
			View.ViewerUuid = Result.ViewerUuid;
			(bSent ? View.ReportsSentNextCursor : View.ReportsReceivedNextCursor) = Result.NextCursor;
		}
		return Result;
	});
}

TFuture<FRH_PlayerReportsResult> URH_PlayerReportsV2::GetReportsSentAsync(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options)
{
	return ReadReports(ResolveReadAuthContext(Options), true, Cursor, PageSize);
}

void URH_PlayerReportsV2::GetReportsSent(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDelegate& OnComplete)
{
	RH::Then(GetReportsSentAsync(Cursor, PageSize, Options), this, [OnComplete](const FRH_PlayerReportsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerReportsV2::BLUEPRINT_GetReportsSent(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDynamicDelegate& OnComplete)
{
	GetReportsSent(Cursor, PageSize, Options, FRH_OnPlayerReportsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerReportsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerReportsResult> URH_PlayerReportsV2::GetReportsReceivedAsync(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options)
{
	return ReadReports(ResolveReadAuthContext(Options), false, Cursor, PageSize);
}

void URH_PlayerReportsV2::GetReportsReceived(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDelegate& OnComplete)
{
	RH::Then(GetReportsReceivedAsync(Cursor, PageSize, Options), this, [OnComplete](const FRH_PlayerReportsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerReportsV2::BLUEPRINT_GetReportsReceived(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDynamicDelegate& OnComplete)
{
	GetReportsReceived(Cursor, PageSize, Options, FRH_OnPlayerReportsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerReportsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerReportCreateResult> URH_PlayerReportsV2::CreateReportAsync(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options)
{
	// the reporter is the caller, not this player: no per-player credentials
	const URH_PlayerDirectory* Directory = GetDirectory();
	const FAuthContextPtr AuthContext = Directory != nullptr ? Directory->ResolveAuthContext(Options) : Options.AuthContext;
	const FGuid TargetUuid = GetPlayerUuid();
	const FGuid ReporterUuid = RH_PlayerData::GetViewerUuid(AuthContext);

	if (!AuthContext.IsValid() || !AuthContext->IsLoggedIn())
	{
		FRH_PlayerReportCreateResult Failure;
		Failure.TargetPlayerUuid = TargetUuid;
		Failure.ErrorMessage = TEXT("Not logged in");
		return MakeFulfilledPromise<FRH_PlayerReportCreateResult>(MoveTemp(Failure)).GetFuture();
	}

	TCreateReport::Request Request;
	Request.PlayerUuid = TargetUuid;
	Request.AuthContext = AuthContext;
	Request.PlayerReportCreate = Report;

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->CreatePlayerReportPriority;
	return RH::Then(RH::CallAPI<TCreateReport>(RH_APIs::GetReportsAPI(), Request, Priority), this,
		[this, TargetUuid, ReporterUuid](RH::TAPIResponse<TCreateReport> Response) -> FRH_PlayerReportCreateResult
		{
			FRH_PlayerReportCreateResult Result;
			Result.TargetPlayerUuid = TargetUuid;
			Result.ReporterUuid = ReporterUuid;
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Create report request could not be sent");
				return Result;
			}
			if (!Response->IsSuccessful())
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Create report request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			if (const FRHAPI_PlayerReport* Created = Response->TryGetDefaultContentAsPointer())
			{
				Result.Report = *Created;

				// about this player, as the reporter sees it
				MergeReports(ReporterUuid, false, { *Created });

				// by the reporter, if the directory holds the reporter
				URH_PlayerDirectory* Dir = GetDirectory();
				URH_PlayerInfoV2* Reporter = (Dir != nullptr && ReporterUuid.IsValid()) ? Dir->FindPlayer(ReporterUuid) : nullptr;
				if (Reporter != nullptr)
				{
					Reporter->GetOrCreateReports()->MergeReports(ReporterUuid, true, { *Created });
				}
			}
			Result.bSuccess = true;
			return Result;
		});
}

void URH_PlayerReportsV2::CreateReport(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportCreateCompleteDelegate& OnComplete)
{
	RH::Then(CreateReportAsync(Report, Options), this, [OnComplete](const FRH_PlayerReportCreateResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerReportsV2::BLUEPRINT_CreateReport(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportCreateCompleteDynamicDelegate& OnComplete)
{
	CreateReport(Report, Options, FRH_OnPlayerReportCreateCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerReportCreateResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

// For the fetcher

TFuture<FRH_PlayerFetchResult> URH_PlayerReportsV2::RefreshForFetch(const FAuthContextPtr& AuthContext)
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	const int32 PageSize = Directory != nullptr ? Directory->GetReportsPageSize() : 0;
	const FGuid PlayerUuid = GetPlayerUuid();

	return RH::Then(ReadReports(AuthContext, true, FString(), PageSize), this, [PlayerUuid](const FRH_PlayerReportsResult& Result) -> FRH_PlayerFetchResult
	{
		return Result.bSuccess
			? FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::Reports)
			: FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Reports, Result.ErrorMessage, Result.ErrorInfo);
	});
}

void URH_PlayerReportsV2::BeginViewFetch(const FGuid& ViewerUuid)
{
	FRH_PlayerReportsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	if (View.State.BeginRequest(FDateTime::UtcNow()))
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Reports);
		}
	}
}

void URH_PlayerReportsV2::CompleteViewFetch(const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	FRH_PlayerReportsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	if (View.State.CompleteRequest(bSuccess, ErrorInfo, ErrorMessage, FDateTime::UtcNow()))
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Reports);
		}
	}
}

void URH_PlayerReportsV2::MarkAllViewsStale()
{
	for (TPair<FGuid, FRH_PlayerReportsView>& Pair : Views)
	{
		Pair.Value.State.bStale = true;
	}
}
