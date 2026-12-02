// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "RH_AgentBridgeCallbackReceiver.generated.h"

/**
 * Generic target for dynamic delegates of any signature.
 *
 * A dynamic delegate only stores an object and a function name, and invokes UObject::ProcessEvent with a
 * parameter block laid out for the delegate signature. By binding HandleCallback and intercepting
 * ProcessEvent, one receiver class can observe every delegate type without declaring a matching function.
 */
UCLASS(Transient, NotBlueprintable)
class URH_AgentBridgeCallbackReceiver : public UObject
{
	GENERATED_BODY()

public:
	/** Called with the receiver and the raw parameter block, which is laid out as SignatureFunction's parameters. */
	typedef TFunction<void(URH_AgentBridgeCallbackReceiver* Receiver, void* Parms)> FOnFired;

	void Setup(const UFunction* InSignatureFunction, const FString& InParamName, FOnFired InOnFired)
	{
		SignatureFunction = InSignatureFunction;
		ParamName = InParamName;
		OnFired = MoveTemp(InOnFired);
	}

	/** Drops the callback, later delegate executions are ignored. */
	void Reset()
	{
		OnFired = nullptr;
	}

	const UFunction* GetSignatureFunction() const { return SignatureFunction; }
	const FString& GetParamName() const { return ParamName; }

	/** Bind target for dynamic delegates, never executed directly (see ProcessEvent). */
	UFUNCTION()
	void HandleCallback() {}

	virtual void ProcessEvent(UFunction* Function, void* Parms) override;

private:
	const UFunction* SignatureFunction = nullptr;
	FString ParamName;
	FOnFired OnFired;
};
