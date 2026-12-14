// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "UObject/Object.h"
#include "RH_Common.h"
#include "RH_PlayerDataTypes.h"
#include "Common/RH_Future.h"
#include "ReportsAPI.h"
#include "PlayerReport.h"
#include "PlayerReportCreate.h"

#include "RH_PlayerReportsV2.generated.h"

class URH_PlayerInfoV2;
class URH_PlayerDirectory;

/** @addtogroup PlayerInfoV2
 *  @{
 */

/**
 * @brief The reports about and by a player, as one viewer sees them. Who may read reports depends on who asks (the
 * player and privileged credentials), so each viewer has its own.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerReportsView
{
	GENERATED_BODY()

	/** @brief The viewer (zero: credentials without a player, such as a server's). */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FGuid ViewerUuid;

	/** @brief State of the Reports kind (directory requests and watches) for this viewer. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FRH_PlayerDataState State;

	/** @brief Reports the player sent, merged by report id, in the order first seen. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	TArray<FRHAPI_PlayerReport> ReportsSent;

	/** @brief Cursor of the next page of reports sent after the last page read; empty if none or unknown. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FString ReportsSentNextCursor;

	/** @brief Reports about the player (received), merged by report id, in the order first seen. Reports this viewer made are added when created. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	TArray<FRHAPI_PlayerReport> ReportsReceived;

	/** @brief Cursor of the next page of reports received after the last page read; empty if none or unknown. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FString ReportsReceivedNextCursor;
};

/**
 * @brief One page of reports.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerReportsResult
{
	GENERATED_BODY()

	/** @brief True if the page was read. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	bool bSuccess = false;

	/** @brief The player the reports are by (sent) or about (received). */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FGuid PlayerUuid;

	/** @brief The viewer the call was made as. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FGuid ViewerUuid;

	/** @brief The reports of the page. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	TArray<FRHAPI_PlayerReport> Reports;

	/** @brief Cursor of the next page; empty if this was the last page. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FString NextCursor;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FString ErrorMessage;
};

/**
 * @brief The outcome of creating a report.
 */
USTRUCT(BlueprintType)
struct RALLYHEREINTEGRATION_API FRH_PlayerReportCreateResult
{
	GENERATED_BODY()

	/** @brief True if the report was created. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	bool bSuccess = false;

	/** @brief The player reported. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FGuid TargetPlayerUuid;

	/** @brief The reporter (the viewer of the credentials used). */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FGuid ReporterUuid;

	/** @brief The report as created. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FRHAPI_PlayerReport Report;

	/** @brief Error of the failed call, if the failure came from the API. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FRH_ErrorInfo ErrorInfo;

	/** @brief Description of the failure. */
	UPROPERTY(BlueprintReadOnly, Category = "Reports V2")
	FString ErrorMessage;
};

/** Completion of a URH_PlayerReportsV2 read */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerReportsCompleteDelegate, const FRH_PlayerReportsResult& /*Result*/);
/** Completion of a URH_PlayerReportsV2 read (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerReportsCompleteDynamicDelegate, const FRH_PlayerReportsResult&, Result);
/** Completion of URH_PlayerReportsV2::CreateReport */
DECLARE_DELEGATE_OneParam(FRH_OnPlayerReportCreateCompleteDelegate, const FRH_PlayerReportCreateResult& /*Result*/);
/** Completion of URH_PlayerReportsV2::CreateReport (Blueprint) */
DECLARE_DYNAMIC_DELEGATE_OneParam(FRH_OnPlayerReportCreateCompleteDynamicDelegate, const FRH_PlayerReportCreateResult&, Result);

/**
 * @brief Reports V2: reports by and about one player (Reports API, by player UUID). A subobject of the player's handle
 * (URH_PlayerInfoV2), created on first use. Mirrors V1's URH_PlayerReports: paged reads of reports sent and received,
 * and CreateReport, which reports this player.
 *
 * Cached per viewer. Reads use Options.AuthContext if set, else the credentials the directory resolves for the player.
 * CreateReport is made by the caller about this player, so it uses Options.AuthContext if set, else the game
 * instance's credentials (URH_PlayerDirectory::ResolveAuthContext); never LocalPlayers[0].
 *
 * Requesting or watching ERH_PlayerDataKinds::Reports reads, for the viewer, the first page of reports the player sent
 * (page size: the directory's ReportsPageSize). Reports received need privileged credentials and are read on demand.
 */
UCLASS(BlueprintType, Transient)
class RALLYHEREINTEGRATION_API URH_PlayerReportsV2 : public UObject
{
	GENERATED_BODY()

public:
	typedef RallyHereAPI::Traits_GetReportsFromSourcePlayerUuid TGetReportsSent;
	typedef RallyHereAPI::Traits_GetReportsForTargetPlayerUuid TGetReportsReceived;
	typedef RallyHereAPI::Traits_CreateReportForTargetPlayerUuid TCreateReport;

	/** @brief The handle these reports belong to. */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	URH_PlayerInfoV2* GetPlayer() const;

	/** @brief The player's UUID. */
	FGuid GetPlayerUuid() const;

	/** @brief The viewer of the default read credentials (those the directory resolves for this player). */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	FGuid GetDefaultViewerUuid() const;

	/** @brief State of the Reports kind for the default viewer. */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	const FRH_PlayerDataState& GetState() const;

	/** @brief State of the Reports kind for a viewer (Unknown if that viewer never requested it). */
	const FRH_PlayerDataState& GetStateForViewer(const FGuid& ViewerUuid) const;

	/** @brief Every viewer's cache, for the debug tool. */
	const TMap<FGuid, FRH_PlayerReportsView>& GetViews() const { return Views; }

	/** @brief A viewer's cache, or null. */
	const FRH_PlayerReportsView* FindView(const FGuid& ViewerUuid) const { return Views.Find(ViewerUuid); }

	// Cached reads (no call)

	/** @brief Reports the player sent, held for the default viewer. */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	TArray<FRHAPI_PlayerReport> GetReportsSent() const;

	/** @brief Reports about the player, held for the default viewer. */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	TArray<FRHAPI_PlayerReport> GetReportsReceived() const;

	/** @brief True if the default viewer's cache holds a report by this player about Target (from reads or CreateReport). */
	UFUNCTION(BlueprintPure, Category = "Reports V2")
	bool HasSentReportAbout(const FGuid& TargetPlayerUuid) const;

	// Reads

	/** @brief Reads one page of reports the player sent and merges it into the viewer's cache. An empty cursor reads the first page. */
	TFuture<FRH_PlayerReportsResult> GetReportsSentAsync(const FString& Cursor, int32 PageSize = 0, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As GetReportsSentAsync, with a delegate. */
	void GetReportsSent(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDelegate& OnComplete);
	/** @brief Reads one page of reports the player sent. */
	UFUNCTION(BlueprintCallable, Category = "Reports V2", Meta = (DisplayName = "Get Reports Sent", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_GetReportsSent(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDynamicDelegate& OnComplete);

	/** @brief Reads one page of reports about the player and merges it into the viewer's cache. An empty cursor reads the first page. */
	TFuture<FRH_PlayerReportsResult> GetReportsReceivedAsync(const FString& Cursor, int32 PageSize = 0, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As GetReportsReceivedAsync, with a delegate. */
	void GetReportsReceived(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDelegate& OnComplete);
	/** @brief Reads one page of reports about the player. */
	UFUNCTION(BlueprintCallable, Category = "Reports V2", Meta = (DisplayName = "Get Reports Received", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_GetReportsReceived(const FString& Cursor, int32 PageSize, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportsCompleteDynamicDelegate& OnComplete);

	// Writes

	/**
	 * @brief Reports this player. The reporter is whoever the credentials stand for (Options.AuthContext, else the game
	 * instance's). The report is added to this player's received reports for the reporter, and to the reporter's sent
	 * reports if the directory has a handle for the reporter.
	 */
	TFuture<FRH_PlayerReportCreateResult> CreateReportAsync(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options = FRH_PlayerRequestOptions());
	/** @brief As CreateReportAsync, with a delegate. */
	void CreateReport(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportCreateCompleteDelegate& OnComplete);
	/** @brief Reports this player with the game instance's credentials. */
	UFUNCTION(BlueprintCallable, Category = "Reports V2", Meta = (DisplayName = "Create Report", AutoCreateRefTerm = "Options,OnComplete"))
	void BLUEPRINT_CreateReport(const FRHAPI_PlayerReportCreate& Report, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerReportCreateCompleteDynamicDelegate& OnComplete);

	// For the fetcher, the handle and other reports objects (C++ only)

	/** @brief The Reports kind's refresh for the viewer of AuthContext: the first page of reports sent. */
	TFuture<FRH_PlayerFetchResult> RefreshForFetch(const FAuthContextPtr& AuthContext);
	/** @brief Marks the Reports kind as being fetched for a viewer. */
	void BeginViewFetch(const FGuid& ViewerUuid);
	/** @brief Records the outcome of the Reports kind's fetch for a viewer. */
	void CompleteViewFetch(const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage);
	/** @brief Marks every viewer's state stale (the handle's MarkStale). */
	void MarkAllViewsStale();
	/** @brief Merges reports into a viewer's sent or received list; queues a change if any differ. */
	void MergeReports(const FGuid& ViewerUuid, bool bSent, const TArray<FRHAPI_PlayerReport>& InReports);

protected:
	URH_PlayerDirectory* GetDirectory() const;
	/** @brief Options.AuthContext, else the credentials the directory resolves for the player. */
	FAuthContextPtr ResolveReadAuthContext(const FRH_PlayerRequestOptions& Options) const;

	/** @brief Reads a page of reports sent (bSent) or received and merges it in. */
	TFuture<FRH_PlayerReportsResult> ReadReports(const FAuthContextPtr& AuthContext, bool bSent, const FString& Cursor, int32 PageSize);

	/** @brief Reports by viewer. */
	UPROPERTY(VisibleInstanceOnly, Category = "Reports V2")
	TMap<FGuid, FRH_PlayerReportsView> Views;
};

/** @} */
