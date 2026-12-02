// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class UGameInstance;
struct FRHAPI_Model;

/** JSON conversion helpers shared by the bridge endpoints. */
namespace RH_AgentBridgeJson
{
	/** Serializes a generated API model with its own WriteJson, so the result matches the web API wire format. */
	TSharedPtr<FJsonValue> ModelToJson(const FRHAPI_Model& Model);

	/**
	 * Converts a reflected value. API models use their wire format, object references become
	 * {"object": path, "class": name} and delegates are skipped.
	 */
	TSharedPtr<FJsonValue> PropertyToJson(FProperty* Property, const void* ValuePtr);

	/** As PropertyToJson, but an object (or array of objects) at the top level also lists its properties. */
	TSharedPtr<FJsonValue> PropertyToJsonExpanded(FProperty* Property, const void* ValuePtr);

	/** Fills a reflected value from JSON. Objects are given by target name or object path. */
	bool JsonToProperty(const TSharedPtr<FJsonValue>& Json, FProperty* Property, void* ValuePtr, UGameInstance* GameInstance, FString& OutError);

	TSharedRef<FJsonObject> ObjectRef(const UObject* Object);

	/** Object reference plus the values of its reflected properties. */
	TSharedRef<FJsonObject> DescribeObject(const UObject* Object);

	/** Replaces the values of token and secret fields, in place. */
	void Redact(const TSharedPtr<FJsonValue>& Value);
	void Redact(const TSharedPtr<FJsonObject>& Object);

	FString ToString(const TSharedRef<FJsonObject>& Object, bool bPretty = false);
	TSharedPtr<FJsonValue> Parse(const FString& Text);
}

/** A named object that /call can be pointed at. */
struct FRH_AgentBridgeTarget
{
	FString Name;
	UObject* Object = nullptr;
};

/** Discovery of the Rally Here objects and functions that can be driven through reflection. */
namespace RH_AgentBridgeReflection
{
	/** True if the class, or one of its super classes, is declared in a Rally Here script package. */
	bool IsRallyHereClass(const UClass* Class);

	/** Lists the game instance subsystem, every local player subsystem and the Rally Here objects they own. */
	void GatherTargets(UGameInstance* GameInstance, TArray<FRH_AgentBridgeTarget>& OutTargets);

	/**
	 * Resolves a target name. Accepted forms:
	 *   GameInstance, LocalPlayer0 (the root subsystems)
	 *   Root.Property, Root.ArrayProperty[2], Root.GetterFunction (walks object properties / parameterless getters)
	 *   a full object path of a Rally Here object, as returned in "object" fields
	 */
	UObject* ResolveTarget(UGameInstance* GameInstance, const FString& TargetName, FString& OutError);

	/** Finds a BlueprintCallable / BlueprintPure / Exec function, also trying the BLUEPRINT_ prefix the SDK uses. */
	UFunction* FindCallableFunction(const UObject* Object, const FString& FunctionName);

	bool IsInputParam(const FProperty* Param);

	TSharedRef<FJsonObject> DescribeFunction(const UFunction* Function);

	void ListFunctions(const UClass* Class, TArray<TSharedPtr<FJsonValue>>& OutFunctions, bool bDetailed);

	/** Calls every const BlueprintPure function without inputs and collects the results by function name. */
	TSharedRef<FJsonObject> CallGetters(UObject* Object);
}
