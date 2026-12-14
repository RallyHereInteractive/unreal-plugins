// Copyright 2022-2026 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_PlayerSettingsV2.h"
#include "RH_PlayerInfoV2.h"
#include "RH_PlayerDirectory.h"
#include "RH_IntegrationSettings.h"
#include "RallyHereIntegrationModule.h"
#include "RallyHereAPIAuthContext.h"
#include "Interfaces/IHttpResponse.h"

namespace RH_PlayerSettingsV2_Private
{
	const FRH_PlayerDataState& UnknownState()
	{
		static const FRH_PlayerDataState State;
		return State;
	}

	/** True if a read at Time is fresh per MaxAge (zero MaxAge: any read counts) */
	bool IsReadFresh(const FDateTime& Time, const FTimespan& MaxAge, const FDateTime& Now)
	{
		if (Time.GetTicks() == 0)
		{
			return false;
		}
		return MaxAge <= FTimespan::Zero() || Now - Time <= MaxAge;
	}

	FRH_PlayerSettingsResult MakeResult(const FGuid& PlayerUuid, const FGuid& ViewerUuid, const FString& SettingTypeId)
	{
		FRH_PlayerSettingsResult Result;
		Result.PlayerUuid = PlayerUuid;
		Result.ViewerUuid = ViewerUuid;
		Result.SettingTypeId = SettingTypeId;
		return Result;
	}

	FRH_PlayerSettingsResult MakeFailure(const FGuid& PlayerUuid, const FGuid& ViewerUuid, const FString& SettingTypeId, const FString& Message, const FRH_ErrorInfo& ErrorInfo = FRH_ErrorInfo())
	{
		FRH_PlayerSettingsResult Result = MakeResult(PlayerUuid, ViewerUuid, SettingTypeId);
		Result.ErrorMessage = Message;
		Result.ErrorInfo = ErrorInfo;
		return Result;
	}

	TFuture<FRH_PlayerSettingsResult> MakeReady(FRH_PlayerSettingsResult&& Result)
	{
		return MakeFulfilledPromise<FRH_PlayerSettingsResult>(MoveTemp(Result)).GetFuture();
	}

	bool IsLoggedIn(const FAuthContextPtr& AuthContext)
	{
		return AuthContext.IsValid() && AuthContext->IsLoggedIn();
	}
}

URH_PlayerInfoV2* URH_PlayerSettingsV2::GetPlayer() const
{
	return Cast<URH_PlayerInfoV2>(GetOuter());
}

FGuid URH_PlayerSettingsV2::GetPlayerUuid() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetPlayerUuid() : FGuid();
}

URH_PlayerDirectory* URH_PlayerSettingsV2::GetDirectory() const
{
	const URH_PlayerInfoV2* Player = GetPlayer();
	return Player != nullptr ? Player->GetDirectory() : nullptr;
}

FAuthContextPtr URH_PlayerSettingsV2::ResolveAuthContext(const FRH_PlayerRequestOptions& Options) const
{
	const URH_PlayerDirectory* Directory = GetDirectory();
	return Directory != nullptr ? Directory->ResolveAuthContextForPlayer(GetPlayerUuid(), Options) : Options.AuthContext;
}

FGuid URH_PlayerSettingsV2::GetDefaultViewerUuid() const
{
	return RH_PlayerData::GetViewerUuid(ResolveAuthContext(FRH_PlayerRequestOptions()));
}

const FRH_PlayerDataState& URH_PlayerSettingsV2::GetState() const
{
	return GetStateForViewer(GetDefaultViewerUuid());
}

const FRH_PlayerDataState& URH_PlayerSettingsV2::GetStateForViewer(const FGuid& ViewerUuid) const
{
	const FRH_PlayerSettingsView* View = Views.Find(ViewerUuid);
	return View != nullptr ? View->State : RH_PlayerSettingsV2_Private::UnknownState();
}

// Cached reads

bool URH_PlayerSettingsV2::GetCachedSettingForViewer(const FGuid& ViewerUuid, const FString& SettingTypeId, const FString& Key, FRHAPI_SettingData& OutSetting) const
{
	const FRH_PlayerSettingsView* View = Views.Find(ViewerUuid);
	const FRH_PlayerSettingsTypeData* TypeData = View != nullptr ? View->Types.Find(SettingTypeId) : nullptr;
	const FRHAPI_SettingData* Setting = TypeData != nullptr ? TypeData->Settings.Find(Key) : nullptr;
	if (Setting != nullptr)
	{
		OutSetting = *Setting;
		return true;
	}
	return false;
}

bool URH_PlayerSettingsV2::GetCachedSetting(const FString& SettingTypeId, const FString& Key, FRHAPI_SettingData& OutSetting) const
{
	return GetCachedSettingForViewer(GetDefaultViewerUuid(), SettingTypeId, Key, OutSetting);
}

TMap<FString, FRHAPI_SettingData> URH_PlayerSettingsV2::GetCachedSettings(const FString& SettingTypeId) const
{
	const FRH_PlayerSettingsView* View = Views.Find(GetDefaultViewerUuid());
	const FRH_PlayerSettingsTypeData* TypeData = View != nullptr ? View->Types.Find(SettingTypeId) : nullptr;
	return TypeData != nullptr ? TypeData->Settings : TMap<FString, FRHAPI_SettingData>();
}

FRH_ObjectVersionCheck URH_PlayerSettingsV2::MakeIfMatch(const FString& SettingTypeId, const FString& Key) const
{
	FRHAPI_SettingData Setting;
	if (GetCachedSetting(SettingTypeId, Key, Setting))
	{
		if (const FString* ETag = Setting.GetEtagOrNull())
		{
			if (!ETag->IsEmpty())
			{
				return FRH_ObjectVersionCheck(*ETag);
			}
		}
	}
	return FRH_ObjectVersionCheck();
}

bool URH_PlayerSettingsV2::TryGetFresh(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys, const FTimespan& MaxAge, FRH_PlayerSettingsResult& OutResult) const
{
	const FRH_PlayerSettingsView* View = Views.Find(ViewerUuid);
	if (View == nullptr || View->State.bStale)
	{
		return false;
	}
	const FRH_PlayerSettingsTypeData* TypeData = View->Types.Find(SettingTypeId);
	if (TypeData == nullptr)
	{
		return false;
	}

	const FDateTime Now = FDateTime::UtcNow();
	OutResult = RH_PlayerSettingsV2_Private::MakeResult(GetPlayerUuid(), ViewerUuid, SettingTypeId);

	if (Keys.Num() == 0)
	{
		if (!RH_PlayerSettingsV2_Private::IsReadFresh(TypeData->LastFullRead, MaxAge, Now))
		{
			return false;
		}
		OutResult.Settings = TypeData->Settings;
		OutResult.bSuccess = true;
		return true;
	}

	for (const FString& Key : Keys)
	{
		const FDateTime* KeyRead = TypeData->KeyLastRead.Find(Key);
		const FDateTime LastRead = FMath::Max(TypeData->LastFullRead, KeyRead != nullptr ? *KeyRead : FDateTime(0));
		if (!RH_PlayerSettingsV2_Private::IsReadFresh(LastRead, MaxAge, Now))
		{
			return false;
		}
		if (const FRHAPI_SettingData* Setting = TypeData->Settings.Find(Key))
		{
			OutResult.Settings.Add(Key, *Setting);
		}
	}
	OutResult.bSuccess = true;
	return true;
}

// Reads

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::GetSettingsAsync(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options)
{
	const FAuthContextPtr AuthContext = ResolveAuthContext(Options);
	if (!Options.bForce)
	{
		FRH_PlayerSettingsResult Cached;
		if (TryGetFresh(RH_PlayerData::GetViewerUuid(AuthContext), SettingTypeId, Keys, Options.MaxAge, Cached))
		{
			return RH_PlayerSettingsV2_Private::MakeReady(MoveTemp(Cached));
		}
	}
	return ReadSettings(AuthContext, SettingTypeId, Keys, false);
}

void URH_PlayerSettingsV2::GetSettings(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete)
{
	RH::Then(GetSettingsAsync(SettingTypeId, Keys, Options), this, [OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerSettingsV2::BLUEPRINT_GetSettings(const FString& SettingTypeId, const TArray<FString>& Keys, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete)
{
	GetSettings(SettingTypeId, Keys, Options, FRH_OnPlayerSettingsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::GetSettingAsync(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options)
{
	const FAuthContextPtr AuthContext = ResolveAuthContext(Options);
	const TArray<FString> Keys = { Key };
	if (!Options.bForce)
	{
		FRH_PlayerSettingsResult Cached;
		if (TryGetFresh(RH_PlayerData::GetViewerUuid(AuthContext), SettingTypeId, Keys, Options.MaxAge, Cached))
		{
			return RH_PlayerSettingsV2_Private::MakeReady(MoveTemp(Cached));
		}
	}
	return ReadSettings(AuthContext, SettingTypeId, Keys, true);
}

void URH_PlayerSettingsV2::GetSetting(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete)
{
	RH::Then(GetSettingAsync(SettingTypeId, Key, Options), this, [OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerSettingsV2::BLUEPRINT_GetSetting(const FString& SettingTypeId, const FString& Key, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete)
{
	GetSetting(SettingTypeId, Key, Options, FRH_OnPlayerSettingsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::ReadSettings(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const TArray<FString>& Keys, bool bSingleKey)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);
	if (!RH_PlayerSettingsV2_Private::IsLoggedIn(AuthContext))
	{
		return RH_PlayerSettingsV2_Private::MakeReady(RH_PlayerSettingsV2_Private::MakeFailure(PlayerUuid, ViewerUuid, SettingTypeId, TEXT("Not logged in")));
	}
	if (bSingleKey && Keys.Num() != 1)
	{
		return RH_PlayerSettingsV2_Private::MakeReady(RH_PlayerSettingsV2_Private::MakeFailure(PlayerUuid, ViewerUuid, SettingTypeId, TEXT("A single-key read needs exactly one key")));
	}

	// identical reads in flight are merged
	TArray<FString> SortedKeys = Keys;
	SortedKeys.Sort();
	const FString MergeKey = FString::Printf(TEXT("%s|%s|%s|%s"), *ViewerUuid.ToString(EGuidFormats::Digits), *SettingTypeId, bSingleKey ? TEXT("1") : TEXT("N"), *FString::Join(SortedKeys, TEXT(",")));

	TSharedRef<FResultGuard> Waiter = MakeShared<FResultGuard>();
	TFuture<FRH_PlayerSettingsResult> Future = Waiter->Promise.GetFuture();
	if (TArray<TSharedRef<FResultGuard>>* Existing = PendingReads.Find(MergeKey))
	{
		Existing->Add(Waiter);
		return Future;
	}
	PendingReads.Add(MergeKey).Add(Waiter);

	TFuture<FRH_PlayerSettingsResult> Call = bSingleKey ? CallGetSetting(AuthContext, SettingTypeId, Keys[0]) : CallGetSettings(AuthContext, SettingTypeId, Keys);

	// if the settings object is gone, its pending waiters complete as failures when their guards are destroyed
	TWeakObjectPtr<URH_PlayerSettingsV2> WeakThis(this);
	Call.Then([WeakThis, MergeKey](TFuture<FRH_PlayerSettingsResult> Completed)
	{
		const FRH_PlayerSettingsResult Result = Completed.Consume();
		if (URH_PlayerSettingsV2* Pinned = WeakThis.Get())
		{
			TArray<TSharedRef<FResultGuard>> Waiters;
			if (Pinned->PendingReads.RemoveAndCopyValue(MergeKey, Waiters))
			{
				for (const TSharedRef<FResultGuard>& Each : Waiters)
				{
					Each->Set(Result);
				}
			}
		}
	});

	return Future;
}

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::CallGetSetting(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const FString& Key)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);

	TGetSetting::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	Request.SettingTypeId = SettingTypeId;
	Request.Key = Key;

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->SettingsGetPriority;
	return RH::Then(RH::CallAPI<TGetSetting>(RH_APIs::GetSettingsAPI(), Request, Priority), this,
		[this, PlayerUuid, ViewerUuid, SettingTypeId, Key](RH::TAPIResponse<TGetSetting> Response) -> FRH_PlayerSettingsResult
		{
			FRH_PlayerSettingsResult Result = RH_PlayerSettingsV2_Private::MakeResult(PlayerUuid, ViewerUuid, SettingTypeId);
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Setting request could not be sent");
				return Result;
			}

			TMap<FString, FRHAPI_SettingData> Content;
			if (Response->IsSuccessful())
			{
				const FRHAPI_SettingData* Setting = Response->TryGetDefaultContentAsPointer();
				if (Setting == nullptr)
				{
					Result.ErrorInfo = FRH_ErrorInfo(*Response);
					Result.ErrorMessage = TEXT("Setting response had no content");
					return Result;
				}
				Content.Add(Key, *Setting);
			}
			else if (Response->GetHttpResponseCode() != EHttpResponseCodes::NotFound)
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Setting request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			// not found: the key is not set (fail forward: an absent value, not an error)
			ApplyRead(ViewerUuid, SettingTypeId, false, { Key }, Content);
			Result.Settings = MoveTemp(Content);
			Result.bSuccess = true;
			return Result;
		});
}

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::CallGetSettings(const FAuthContextPtr& AuthContext, const FString& SettingTypeId, const TArray<FString>& Keys)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);

	TGetSettings::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	Request.SettingTypeId = SettingTypeId;
	if (Keys.Num() > 0)
	{
		Request.Key = Keys;
	}

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->SettingsGetPriority;
	return RH::Then(RH::CallAPI<TGetSettings>(RH_APIs::GetSettingsAPI(), Request, Priority), this,
		[this, PlayerUuid, ViewerUuid, SettingTypeId, Keys](RH::TAPIResponse<TGetSettings> Response) -> FRH_PlayerSettingsResult
		{
			FRH_PlayerSettingsResult Result = RH_PlayerSettingsV2_Private::MakeResult(PlayerUuid, ViewerUuid, SettingTypeId);
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Settings request could not be sent");
				return Result;
			}
			if (!Response->IsSuccessful())
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Settings request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			const TMap<FString, FRHAPI_SettingData>* Content = Response->TryGetDefaultContentAsPointer();
			if (Content == nullptr)
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = TEXT("Settings response had no content");
				return Result;
			}

			ApplyRead(ViewerUuid, SettingTypeId, Keys.Num() == 0, Keys, *Content);
			Result.Settings = *Content;
			Result.bSuccess = true;
			return Result;
		});
}

// Writes

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::SetSettingAsync(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options)
{
	const FAuthContextPtr AuthContext = ResolveAuthContext(Options);
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);
	if (!RH_PlayerSettingsV2_Private::IsLoggedIn(AuthContext))
	{
		return RH_PlayerSettingsV2_Private::MakeReady(RH_PlayerSettingsV2_Private::MakeFailure(PlayerUuid, ViewerUuid, SettingTypeId, TEXT("Not logged in")));
	}

	TSetSetting::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	Request.SettingTypeId = SettingTypeId;
	Request.Key = Key;
	Request.SetSinglePlayerSettingRequest = Document;
	VersionCheck.ApplyToRequest(Request);

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->SettingsUpdatePriority;
	return RH::Then(RH::CallAPI<TSetSetting>(RH_APIs::GetSettingsAPI(), Request, Priority), this,
		[this, PlayerUuid, ViewerUuid, SettingTypeId](RH::TAPIResponse<TSetSetting> Response) -> FRH_PlayerSettingsResult
		{
			FRH_PlayerSettingsResult Result = RH_PlayerSettingsV2_Private::MakeResult(PlayerUuid, ViewerUuid, SettingTypeId);
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Set setting request could not be sent");
				return Result;
			}
			if (!Response->IsSuccessful())
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Set setting request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			// the server reports every setting it updated (legacy setting types can update several keys)
			if (const TMap<FString, FRHAPI_SettingData>* Content = Response->TryGetDefaultContentAsPointer())
			{
				ApplyWrite(ViewerUuid, SettingTypeId, *Content);
				Result.Settings = *Content;
			}
			Result.bSuccess = true;
			return Result;
		});
}

void URH_PlayerSettingsV2::SetSetting(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete)
{
	RH::Then(SetSettingAsync(SettingTypeId, Key, Document, VersionCheck, Options), this, [OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerSettingsV2::BLUEPRINT_SetSetting(const FString& SettingTypeId, const FString& Key, const FRHAPI_SetSinglePlayerSettingRequest& Document, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete)
{
	SetSetting(SettingTypeId, Key, Document, VersionCheck, Options, FRH_OnPlayerSettingsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

TFuture<FRH_PlayerSettingsResult> URH_PlayerSettingsV2::DeleteSettingAsync(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options)
{
	const FAuthContextPtr AuthContext = ResolveAuthContext(Options);
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);
	if (!RH_PlayerSettingsV2_Private::IsLoggedIn(AuthContext))
	{
		return RH_PlayerSettingsV2_Private::MakeReady(RH_PlayerSettingsV2_Private::MakeFailure(PlayerUuid, ViewerUuid, SettingTypeId, TEXT("Not logged in")));
	}

	TDeleteSetting::Request Request;
	Request.PlayerUuid = PlayerUuid;
	Request.AuthContext = AuthContext;
	Request.SettingTypeId = SettingTypeId;
	Request.Key = Key;
	VersionCheck.ApplyToRequest(Request);

	const int32 Priority = GetDefault<URH_IntegrationSettings>()->SettingsUpdatePriority;
	return RH::Then(RH::CallAPI<TDeleteSetting>(RH_APIs::GetSettingsAPI(), Request, Priority), this,
		[this, PlayerUuid, ViewerUuid, SettingTypeId, Key](RH::TAPIResponse<TDeleteSetting> Response) -> FRH_PlayerSettingsResult
		{
			FRH_PlayerSettingsResult Result = RH_PlayerSettingsV2_Private::MakeResult(PlayerUuid, ViewerUuid, SettingTypeId);
			if (!Response.IsValid())
			{
				Result.ErrorMessage = TEXT("Delete setting request could not be sent");
				return Result;
			}
			// already gone counts as deleted
			if (!Response->IsSuccessful() && Response->GetHttpResponseCode() != EHttpResponseCodes::NotFound)
			{
				Result.ErrorInfo = FRH_ErrorInfo(*Response);
				Result.ErrorMessage = FString::Printf(TEXT("Delete setting request failed with code %d"), static_cast<int32>(Response->GetHttpResponseCode()));
				return Result;
			}

			ApplyDelete(ViewerUuid, SettingTypeId, Key);
			Result.bSuccess = true;
			return Result;
		});
}

void URH_PlayerSettingsV2::DeleteSetting(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDelegate& OnComplete)
{
	RH::Then(DeleteSettingAsync(SettingTypeId, Key, VersionCheck, Options), this, [OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	});
}

void URH_PlayerSettingsV2::BLUEPRINT_DeleteSetting(const FString& SettingTypeId, const FString& Key, const FRH_ObjectVersionCheck& VersionCheck, const FRH_PlayerRequestOptions& Options, const FRH_OnPlayerSettingsCompleteDynamicDelegate& OnComplete)
{
	DeleteSetting(SettingTypeId, Key, VersionCheck, Options, FRH_OnPlayerSettingsCompleteDelegate::CreateLambda([OnComplete](const FRH_PlayerSettingsResult& Result)
	{
		OnComplete.ExecuteIfBound(Result);
	}));
}

// Cache updates

void URH_PlayerSettingsV2::ApplyRead(const FGuid& ViewerUuid, const FString& SettingTypeId, bool bAllKeys, const TArray<FString>& Keys, const TMap<FString, FRHAPI_SettingData>& Content)
{
	const FDateTime Now = FDateTime::UtcNow();
	FRH_PlayerSettingsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	FRH_PlayerSettingsTypeData& TypeData = View.Types.FindOrAdd(SettingTypeId);

	TArray<FString> Changed;
	auto StoreKey = [&TypeData, &Changed, &Now](const FString& Key, const FRHAPI_SettingData* NewValue)
	{
		const FRHAPI_SettingData* OldValue = TypeData.Settings.Find(Key);
		if (NewValue == nullptr)
		{
			if (OldValue != nullptr)
			{
				TypeData.Settings.Remove(Key);
				Changed.AddUnique(Key);
			}
		}
		else if (OldValue == nullptr || !RH_PlayerData::ModelsEqual(*OldValue, *NewValue))
		{
			TypeData.Settings.Add(Key, *NewValue);
			Changed.AddUnique(Key);
		}
		TypeData.KeyLastRead.Add(Key, Now);
	};

	if (bAllKeys)
	{
		// keys held and no longer sent were removed
		TArray<FString> HeldKeys;
		TypeData.Settings.GetKeys(HeldKeys);
		for (const FString& Key : HeldKeys)
		{
			if (!Content.Contains(Key))
			{
				StoreKey(Key, nullptr);
			}
		}
		for (const TPair<FString, FRHAPI_SettingData>& Pair : Content)
		{
			StoreKey(Pair.Key, &Pair.Value);
		}
		TypeData.KeyLastRead.Reset();
		TypeData.LastFullRead = Now;
	}
	else
	{
		for (const FString& Key : Keys)
		{
			StoreKey(Key, Content.Find(Key));
		}
		// legacy setting types can return keys besides those asked for
		for (const TPair<FString, FRHAPI_SettingData>& Pair : Content)
		{
			if (!Keys.Contains(Pair.Key))
			{
				StoreKey(Pair.Key, &Pair.Value);
			}
		}
	}

	if (Changed.Num() > 0)
	{
		NotifyChanged(ViewerUuid, SettingTypeId, Changed);
	}
}

void URH_PlayerSettingsV2::ApplyWrite(const FGuid& ViewerUuid, const FString& SettingTypeId, const TMap<FString, FRHAPI_SettingData>& Content)
{
	TArray<FString> Keys;
	Content.GetKeys(Keys);
	if (Keys.Num() == 0)
	{
		return;
	}

	// what the server reports as written is current for the writer
	ApplyRead(ViewerUuid, SettingTypeId, false, Keys, Content);
	InvalidateOtherViews(ViewerUuid, SettingTypeId, Keys);
}

void URH_PlayerSettingsV2::ApplyDelete(const FGuid& ViewerUuid, const FString& SettingTypeId, const FString& Key)
{
	const TArray<FString> Keys = { Key };
	ApplyRead(ViewerUuid, SettingTypeId, false, Keys, TMap<FString, FRHAPI_SettingData>());
	InvalidateOtherViews(ViewerUuid, SettingTypeId, Keys);
}

void URH_PlayerSettingsV2::InvalidateOtherViews(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys)
{
	for (TPair<FGuid, FRH_PlayerSettingsView>& Pair : Views)
	{
		if (Pair.Key == ViewerUuid)
		{
			continue;
		}
		if (FRH_PlayerSettingsTypeData* TypeData = Pair.Value.Types.Find(SettingTypeId))
		{
			// visibility can differ per viewer, so the new values are not copied: the next read fetches them
			TypeData->LastFullRead = FDateTime(0);
			for (const FString& Key : Keys)
			{
				TypeData->KeyLastRead.Remove(Key);
			}
		}
	}
}

void URH_PlayerSettingsV2::NotifyChanged(const FGuid& ViewerUuid, const FString& SettingTypeId, const TArray<FString>& Keys)
{
	URH_PlayerInfoV2* Player = GetPlayer();
	if (Player != nullptr)
	{
		Player->QueueChanged(ERH_PlayerDataKinds::Settings);
	}

	SCOPED_NAMED_EVENT(RallyHere_BroadcastPlayerSettingsV2Changed, FColor::Purple);
	OnSettingsChanged.Broadcast(Player, ViewerUuid, SettingTypeId, Keys);
	BLUEPRINT_OnSettingsChanged.Broadcast(Player, ViewerUuid, SettingTypeId, Keys);
}

// For the fetcher

TFuture<FRH_PlayerFetchResult> URH_PlayerSettingsV2::RefreshForFetch(const FAuthContextPtr& AuthContext)
{
	const FGuid PlayerUuid = GetPlayerUuid();
	const FGuid ViewerUuid = RH_PlayerData::GetViewerUuid(AuthContext);

	// types read whole: the configured ones plus those read whole before; types read by key: those keys again
	TArray<FString> FullTypes;
	if (const URH_PlayerDirectory* Directory = GetDirectory())
	{
		for (const FString& TypeId : Directory->GetSettingsTypeIds())
		{
			if (!TypeId.IsEmpty())
			{
				FullTypes.AddUnique(TypeId);
			}
		}
	}

	TArray<TFuture<FRH_PlayerSettingsResult>> Reads;
	if (const FRH_PlayerSettingsView* View = Views.Find(ViewerUuid))
	{
		for (const TPair<FString, FRH_PlayerSettingsTypeData>& Pair : View->Types)
		{
			if (Pair.Value.LastFullRead.GetTicks() != 0)
			{
				FullTypes.AddUnique(Pair.Key);
			}
		}
		for (const TPair<FString, FRH_PlayerSettingsTypeData>& Pair : View->Types)
		{
			if (FullTypes.Contains(Pair.Key))
			{
				continue;
			}
			TArray<FString> Keys;
			Pair.Value.KeyLastRead.GetKeys(Keys);
			for (const TPair<FString, FRHAPI_SettingData>& Setting : Pair.Value.Settings)
			{
				Keys.AddUnique(Setting.Key);
			}
			if (Keys.Num() > 0)
			{
				Reads.Add(ReadSettings(AuthContext, Pair.Key, Keys, false));
			}
		}
	}
	for (const FString& TypeId : FullTypes)
	{
		Reads.Add(ReadSettings(AuthContext, TypeId, TArray<FString>(), false));
	}

	if (Reads.Num() == 0)
	{
		// nothing configured or read yet: nothing to refresh
		return MakeFulfilledPromise<FRH_PlayerFetchResult>(FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::Settings)).GetFuture();
	}

	return RH::Then(RH::WhenAll(MoveTemp(Reads)), this, [PlayerUuid](const TArray<FRH_PlayerSettingsResult>& Results) -> FRH_PlayerFetchResult
	{
		for (const FRH_PlayerSettingsResult& Result : Results)
		{
			if (!Result.bSuccess)
			{
				return FRH_PlayerFetchResult::MakeFailure(PlayerUuid, ERH_PlayerDataKinds::Settings,
					FString::Printf(TEXT("Settings of type %s: %s"), *Result.SettingTypeId, *Result.ErrorMessage), Result.ErrorInfo);
			}
		}
		return FRH_PlayerFetchResult::MakeSuccess(PlayerUuid, ERH_PlayerDataKinds::Settings);
	});
}

void URH_PlayerSettingsV2::BeginViewFetch(const FGuid& ViewerUuid)
{
	FRH_PlayerSettingsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	if (View.State.BeginRequest(FDateTime::UtcNow()))
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Settings);
		}
	}
}

void URH_PlayerSettingsV2::CompleteViewFetch(const FGuid& ViewerUuid, bool bSuccess, const FRH_ErrorInfo& ErrorInfo, const FString& ErrorMessage)
{
	FRH_PlayerSettingsView& View = Views.FindOrAdd(ViewerUuid);
	View.ViewerUuid = ViewerUuid;
	if (View.State.CompleteRequest(bSuccess, ErrorInfo, ErrorMessage, FDateTime::UtcNow()))
	{
		if (URH_PlayerInfoV2* Player = GetPlayer())
		{
			Player->QueueChanged(ERH_PlayerDataKinds::Settings);
		}
	}
}

void URH_PlayerSettingsV2::MarkAllViewsStale()
{
	for (TPair<FGuid, FRH_PlayerSettingsView>& Pair : Views)
	{
		Pair.Value.State.bStale = true;
	}
}
