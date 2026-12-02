// Copyright 2022-2023 RallyHere Interactive
// SPDX-License-Identifier: Apache-2.0

#include "RH_AgentBridgeReflection.h"
#include "RH_AgentBridgeCallbackReceiver.h"
#include "RH_AgentBridgeLog.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "JsonObjectConverter.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "RallyHereAPIBaseModel.h"
#include "RH_GameInstanceSubsystem.h"
#include "RH_LocalPlayerSubsystem.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

void URH_AgentBridgeCallbackReceiver::ProcessEvent(UFunction* Function, void* Parms)
{
	if (Function != nullptr && Function->GetFName() == GET_FUNCTION_NAME_CHECKED(URH_AgentBridgeCallbackReceiver, HandleCallback))
	{
		if (OnFired)
		{
			// Copy, the callback may reset this receiver while it runs.
			FOnFired LocalOnFired = OnFired;
			LocalOnFired(this, Parms);
		}
		return;
	}

	Super::ProcessEvent(Function, Parms);
}

namespace RH_AgentBridgeJson
{
	/** Game instance used to resolve object references while importing, only valid inside JsonToProperty. */
	static UGameInstance* GImportGameInstance = nullptr;
	static FString GImportError;

	static bool IsModelStruct(const FProperty* Property)
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		return StructProperty != nullptr && StructProperty->Struct != nullptr && StructProperty->Struct->IsChildOf(FRHAPI_Model::StaticStruct());
	}

	static bool IsDelegate(const FProperty* Property)
	{
		return Property->IsA<FDelegateProperty>() || Property->IsA<FMulticastDelegateProperty>();
	}

	static TSharedPtr<FJsonValue> ExportCallback(FProperty* Property, const void* Value)
	{
		if (IsModelStruct(Property))
		{
			// FRHAPI_Model is the polymorphic root of every generated model, so the value pointer is the model.
			return ModelToJson(*static_cast<const FRHAPI_Model*>(Value));
		}

		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			const UObject* Object = ObjectProperty->GetObjectPropertyValue(Value);
			if (Object == nullptr)
			{
				return MakeShared<FJsonValueNull>();
			}
			return MakeShared<FJsonValueObject>(ObjectRef(Object));
		}

		if (IsDelegate(Property))
		{
			return MakeShared<FJsonValueNull>();
		}

		if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			if (StructProperty->Struct == TBaseStructure<FDateTime>::Get())
			{
				return MakeShared<FJsonValueString>(static_cast<const FDateTime*>(Value)->ToIso8601());
			}
		}

		return nullptr;
	}

	static bool ImportCallback(const TSharedPtr<FJsonValue>& JsonValue, FProperty* Property, void* Value)
	{
		if (IsModelStruct(Property))
		{
			if (!JsonValue.IsValid() || JsonValue->Type != EJson::Object)
			{
				GImportError = FString::Printf(TEXT("%s must be given as a JSON object in the web API format"), *Property->GetCPPType());
				return true;
			}

			// FromJson reports failure when a required field is missing but still reads every field that is
			// present. That is deliberately accepted: SDK functions fill in fields such as client_version and
			// client_settings themselves, and the web API validates the final request.
			static_cast<FRHAPI_Model*>(Value)->FromJson(JsonValue);
			return true;
		}

		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			FString TargetName;
			if (JsonValue.IsValid() && JsonValue->Type == EJson::Object)
			{
				JsonValue->AsObject()->TryGetStringField(TEXT("object"), TargetName);
			}
			else if (JsonValue.IsValid() && JsonValue->Type == EJson::String)
			{
				TargetName = JsonValue->AsString();
			}

			UObject* Object = nullptr;
			if (!TargetName.IsEmpty())
			{
				FString Error;
				Object = RH_AgentBridgeReflection::ResolveTarget(GImportGameInstance, TargetName, Error);
				if (Object == nullptr)
				{
					GImportError = Error;
				}
				else if (!Object->IsA(ObjectProperty->PropertyClass))
				{
					GImportError = FString::Printf(TEXT("%s is a %s, expected %s"), *TargetName, *Object->GetClass()->GetName(), *ObjectProperty->PropertyClass->GetName());
					Object = nullptr;
				}
			}
			ObjectProperty->SetObjectPropertyValue(Value, Object);
			return true;
		}

		return false;
	}

	TSharedPtr<FJsonValue> ModelToJson(const FRHAPI_Model& Model)
	{
		FString Text;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Text);
		Model.WriteJson(Writer);
		Writer->Close();

		TSharedPtr<FJsonValue> Result = Parse(Text);
		if (!Result.IsValid())
		{
			Result = MakeShared<FJsonValueNull>();
		}
		return Result;
	}

	TSharedPtr<FJsonValue> PropertyToJson(FProperty* Property, const void* ValuePtr)
	{
		static const FJsonObjectConverter::CustomExportCallback ExportCb = FJsonObjectConverter::CustomExportCallback::CreateStatic(&ExportCallback);
		TSharedPtr<FJsonValue> Result = FJsonObjectConverter::UPropertyToJsonValue(Property, ValuePtr, 0, 0, &ExportCb, nullptr, EJsonObjectConversionFlags::SkipStandardizeCase);
		if (!Result.IsValid())
		{
			Result = MakeShared<FJsonValueNull>();
		}
		return Result;
	}

	TSharedPtr<FJsonValue> PropertyToJsonExpanded(FProperty* Property, const void* ValuePtr)
	{
		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			const UObject* Object = ObjectProperty->GetObjectPropertyValue(ValuePtr);
			if (Object != nullptr)
			{
				return MakeShared<FJsonValueObject>(DescribeObject(Object));
			}
			return MakeShared<FJsonValueNull>();
		}

		if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
		{
			if (const FObjectPropertyBase* InnerObjectProperty = CastField<FObjectPropertyBase>(ArrayProperty->Inner))
			{
				TArray<TSharedPtr<FJsonValue>> Values;
				FScriptArrayHelper Helper(ArrayProperty, ValuePtr);
				for (int32 Index = 0; Index < Helper.Num(); ++Index)
				{
					const UObject* Object = InnerObjectProperty->GetObjectPropertyValue(Helper.GetRawPtr(Index));
					if (Object != nullptr)
					{
						Values.Add(MakeShared<FJsonValueObject>(DescribeObject(Object)));
					}
					else
					{
						Values.Add(MakeShared<FJsonValueNull>());
					}
				}
				return MakeShared<FJsonValueArray>(Values);
			}
		}

		return PropertyToJson(Property, ValuePtr);
	}

	bool JsonToProperty(const TSharedPtr<FJsonValue>& Json, FProperty* Property, void* ValuePtr, UGameInstance* GameInstance, FString& OutError)
	{
		static const FJsonObjectConverter::CustomImportCallback ImportCb = FJsonObjectConverter::CustomImportCallback::CreateStatic(&ImportCallback);

		TGuardValue<UGameInstance*> GameInstanceGuard(GImportGameInstance, GameInstance);
		GImportError.Reset();

		FText FailReason;
		const bool bConverted = FJsonObjectConverter::JsonValueToUProperty(Json, Property, ValuePtr, 0, 0, false, &FailReason, &ImportCb);
		if (!bConverted)
		{
			OutError = FailReason.IsEmpty() ? FString::Printf(TEXT("could not convert JSON to %s"), *Property->GetCPPType()) : FailReason.ToString();
			return false;
		}
		if (!GImportError.IsEmpty())
		{
			OutError = GImportError;
			return false;
		}
		return true;
	}

	TSharedRef<FJsonObject> ObjectRef(const UObject* Object)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("object"), Object->GetPathName());
		Json->SetStringField(TEXT("class"), Object->GetClass()->GetName());
		return Json;
	}

	TSharedRef<FJsonObject> DescribeObject(const UObject* Object)
	{
		TSharedRef<FJsonObject> Json = ObjectRef(Object);
		TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();

		for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
		{
			FProperty* Property = *It;
			if (IsDelegate(Property) || Property->GetOwnerClass() == UObject::StaticClass())
			{
				continue;
			}
			Properties->SetField(Property->GetName(), PropertyToJson(Property, Property->ContainerPtrToValuePtr<void>(Object)));
		}

		Json->SetObjectField(TEXT("properties"), Properties);
		return Json;
	}

	static bool IsSensitiveKey(const FString& Key)
	{
		static const TCHAR* SensitiveKeys[] = { TEXT("access_token"), TEXT("refresh_token"), TEXT("client_secret"), TEXT("AccessToken"), TEXT("RefreshToken"),
			TEXT("ClientSecret"), TEXT("portal_access_token"), TEXT("portal_parent_access_token"), TEXT("password"), TEXT("authorization") };
		for (const TCHAR* Sensitive : SensitiveKeys)
		{
			if (Key.Equals(Sensitive, ESearchCase::IgnoreCase) || Key.StartsWith(FString(Sensitive) + TEXT("_"), ESearchCase::IgnoreCase))
			{
				return true;
			}
		}
		return false;
	}

	void Redact(const TSharedPtr<FJsonObject>& Object)
	{
		if (!Object.IsValid())
		{
			return;
		}

		TArray<FString> KeysToRedact;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Object->Values)
		{
			if (IsSensitiveKey(Pair.Key) && Pair.Value.IsValid() && Pair.Value->Type == EJson::String)
			{
				KeysToRedact.Add(Pair.Key);
			}
			else
			{
				Redact(Pair.Value);
			}
		}

		for (const FString& Key : KeysToRedact)
		{
			Object->SetStringField(Key, TEXT("<redacted>"));
		}
	}

	void Redact(const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value.IsValid())
		{
			return;
		}

		if (Value->Type == EJson::Object)
		{
			Redact(Value->AsObject());
		}
		else if (Value->Type == EJson::Array)
		{
			for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
			{
				Redact(Element);
			}
		}
	}

	FString ToString(const TSharedRef<FJsonObject>& Object, bool bPretty)
	{
		FString Text;
		if (bPretty)
		{
			TSharedRef<TJsonWriter<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text);
			FJsonSerializer::Serialize(Object, Writer);
		}
		else
		{
			TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
			FJsonSerializer::Serialize(Object, Writer);
		}
		return Text;
	}

	TSharedPtr<FJsonValue> Parse(const FString& Text)
	{
		TSharedPtr<FJsonValue> Value;
		if (Text.TrimStartAndEnd().IsEmpty())
		{
			return Value;
		}

		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		if (!FJsonSerializer::Deserialize(Reader, Value))
		{
			Value.Reset();

			// The reader only accepts an object or array at the root. Some endpoints return a bare scalar
			// (for example the UTC time string), so retry wrapped in an array, as the SDK itself does.
			TSharedPtr<FJsonValue> Wrapped;
			TSharedRef<TJsonReader<>> WrappedReader = TJsonReaderFactory<>::Create(TEXT("[") + Text + TEXT("]"));
			if (FJsonSerializer::Deserialize(WrappedReader, Wrapped) && Wrapped.IsValid() && Wrapped->Type == EJson::Array && Wrapped->AsArray().Num() == 1)
			{
				Value = Wrapped->AsArray()[0];
			}
		}
		return Value;
	}
}

namespace RH_AgentBridgeReflection
{
	bool IsRallyHereClass(const UClass* Class)
	{
		for (const UClass* Current = Class; Current != nullptr; Current = Current->GetSuperClass())
		{
			if (Current->GetOutermost()->GetName().StartsWith(TEXT("/Script/RallyHere")))
			{
				return true;
			}
		}
		return false;
	}

	static UObject* GetRootTarget(UGameInstance* GameInstance, const FString& RootName)
	{
		if (GameInstance == nullptr)
		{
			return nullptr;
		}

		if (RootName.Equals(TEXT("GameInstance"), ESearchCase::IgnoreCase))
		{
			return GameInstance->GetSubsystem<URH_GameInstanceSubsystem>();
		}

		static const FString LocalPlayerPrefix(TEXT("LocalPlayer"));
		if (RootName.StartsWith(LocalPlayerPrefix, ESearchCase::IgnoreCase))
		{
			const FString IndexString = RootName.Mid(LocalPlayerPrefix.Len());
			const int32 Index = IndexString.IsEmpty() ? 0 : FCString::Atoi(*IndexString);
			if (!IndexString.IsEmpty() && !IndexString.IsNumeric())
			{
				return nullptr;
			}
			const TArray<ULocalPlayer*>& LocalPlayers = GameInstance->GetLocalPlayers();
			if (LocalPlayers.IsValidIndex(Index) && LocalPlayers[Index] != nullptr)
			{
				return LocalPlayers[Index]->GetSubsystem<URH_LocalPlayerSubsystem>();
			}
		}

		return nullptr;
	}

	static void GatherOwnedTargets(const FString& RootName, UObject* Root, TArray<FRH_AgentBridgeTarget>& OutTargets, TSet<const UObject*>& Seen)
	{
		if (Root == nullptr)
		{
			return;
		}

		OutTargets.Add({ RootName, Root });
		Seen.Add(Root);

		auto AddChild = [&OutTargets, &Seen](const FString& Name, UObject* Object)
		{
			if (Object != nullptr && !Seen.Contains(Object) && IsRallyHereClass(Object->GetClass()))
			{
				Seen.Add(Object);
				OutTargets.Add({ Name, Object });
			}
		};

		for (TFieldIterator<FProperty> It(Root->GetClass()); It; ++It)
		{
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(*It))
			{
				AddChild(FString::Printf(TEXT("%s.%s"), *RootName, *ObjectProperty->GetName()), ObjectProperty->GetObjectPropertyValue_InContainer(Root));
			}
		}

		// Arrays second, so plugins that also have a named property are listed under the friendlier name.
		for (TFieldIterator<FProperty> It(Root->GetClass()); It; ++It)
		{
			const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(*It);
			const FObjectPropertyBase* InnerObjectProperty = ArrayProperty != nullptr ? CastField<FObjectPropertyBase>(ArrayProperty->Inner) : nullptr;
			if (InnerObjectProperty != nullptr)
			{
				FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Root));
				for (int32 Index = 0; Index < Helper.Num(); ++Index)
				{
					AddChild(FString::Printf(TEXT("%s.%s[%d]"), *RootName, *ArrayProperty->GetName(), Index), InnerObjectProperty->GetObjectPropertyValue(Helper.GetRawPtr(Index)));
				}
			}
		}
	}

	void GatherTargets(UGameInstance* GameInstance, TArray<FRH_AgentBridgeTarget>& OutTargets)
	{
		if (GameInstance == nullptr)
		{
			return;
		}

		TSet<const UObject*> Seen;
		GatherOwnedTargets(TEXT("GameInstance"), GetRootTarget(GameInstance, TEXT("GameInstance")), OutTargets, Seen);

		const int32 NumLocalPlayers = GameInstance->GetLocalPlayers().Num();
		for (int32 Index = 0; Index < NumLocalPlayers; ++Index)
		{
			const FString RootName = FString::Printf(TEXT("LocalPlayer%d"), Index);
			GatherOwnedTargets(RootName, GetRootTarget(GameInstance, RootName), OutTargets, Seen);
		}
	}

	/** Resolves one path segment below Object: an object property, an element of an object array, or a parameterless getter. */
	static UObject* ResolveSegment(UObject* Object, const FString& Segment)
	{
		FString Name = Segment;
		int32 ArrayIndex = INDEX_NONE;
		int32 BracketIndex = INDEX_NONE;
		if (Name.FindChar(TEXT('['), BracketIndex) && Name.EndsWith(TEXT("]")))
		{
			ArrayIndex = FCString::Atoi(*Name.Mid(BracketIndex + 1, Name.Len() - BracketIndex - 2));
			Name.LeftInline(BracketIndex);
		}

		if (FProperty* Property = Object->GetClass()->FindPropertyByName(FName(*Name)))
		{
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				return ArrayIndex == INDEX_NONE ? ObjectProperty->GetObjectPropertyValue_InContainer(Object) : nullptr;
			}

			const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
			const FObjectPropertyBase* InnerObjectProperty = ArrayProperty != nullptr ? CastField<FObjectPropertyBase>(ArrayProperty->Inner) : nullptr;
			if (InnerObjectProperty != nullptr)
			{
				FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Object));
				return Helper.IsValidIndex(ArrayIndex) ? InnerObjectProperty->GetObjectPropertyValue(Helper.GetRawPtr(ArrayIndex)) : nullptr;
			}
			return nullptr;
		}

		// A getter such as GetLocalPlayerInfo: no inputs, returns an object.
		UFunction* Function = FindCallableFunction(Object, Name);
		if (Function != nullptr && ArrayIndex == INDEX_NONE)
		{
			const FObjectPropertyBase* ReturnProperty = CastField<FObjectPropertyBase>(Function->GetReturnProperty());
			bool bHasInputs = false;
			for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
			{
				bHasInputs |= !It->HasAnyPropertyFlags(CPF_ReturnParm);
			}

			if (ReturnProperty != nullptr && !bHasInputs)
			{
				FStructOnScope Params(Function);
				Object->ProcessEvent(Function, Params.GetStructMemory());
				return ReturnProperty->GetObjectPropertyValue_InContainer(Params.GetStructMemory());
			}
		}

		return nullptr;
	}

	UObject* ResolveTarget(UGameInstance* GameInstance, const FString& TargetName, FString& OutError)
	{
		if (TargetName.IsEmpty())
		{
			OutError = TEXT("target is empty");
			return nullptr;
		}

		// Full object paths start with a package ("/Engine/Transient.GameEngine_0:...").
		if (TargetName.StartsWith(TEXT("/")))
		{
			UObject* Object = StaticFindObject(UObject::StaticClass(), nullptr, *TargetName);
			if (Object == nullptr)
			{
				OutError = FString::Printf(TEXT("no object at path '%s' (it may have been destroyed)"), *TargetName);
				return nullptr;
			}
			if (!IsRallyHereClass(Object->GetClass()))
			{
				OutError = FString::Printf(TEXT("'%s' is a %s, only Rally Here objects can be targeted"), *TargetName, *Object->GetClass()->GetName());
				return nullptr;
			}
			return Object;
		}

		TArray<FString> Segments;
		TargetName.ParseIntoArray(Segments, TEXT("."), true);
		if (Segments.Num() == 0)
		{
			OutError = TEXT("target is empty");
			return nullptr;
		}

		UObject* Current = GetRootTarget(GameInstance, Segments[0]);
		if (Current == nullptr)
		{
			OutError = FString::Printf(TEXT("unknown root '%s' (expected GameInstance or LocalPlayer<N>; a dedicated server has no local players)"), *Segments[0]);
			return nullptr;
		}

		for (int32 Index = 1; Index < Segments.Num(); ++Index)
		{
			UObject* Next = ResolveSegment(Current, Segments[Index]);
			if (Next == nullptr)
			{
				OutError = FString::Printf(TEXT("'%s' did not resolve to an object on %s"), *Segments[Index], *Current->GetClass()->GetName());
				return nullptr;
			}
			Current = Next;
		}

		return Current;
	}

	UFunction* FindCallableFunction(const UObject* Object, const FString& FunctionName)
	{
		if (Object == nullptr || FunctionName.IsEmpty())
		{
			return nullptr;
		}

		UFunction* Function = Object->FindFunction(FName(*FunctionName));
		if (Function == nullptr)
		{
			Function = Object->FindFunction(FName(*(TEXT("BLUEPRINT_") + FunctionName)));
		}

		if (Function != nullptr && !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_BlueprintPure | FUNC_Exec))
		{
			return nullptr;
		}
		return Function;
	}

	bool IsInputParam(const FProperty* Param)
	{
		if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			return false;
		}
		// "const T&" parameters are flagged as out + reference/const, a plain "T&" is a real output.
		return !Param->HasAnyPropertyFlags(CPF_OutParm) || Param->HasAnyPropertyFlags(CPF_ReferenceParm | CPF_ConstParm);
	}

	static FString GetTypeName(const FProperty* Property)
	{
		FString ExtendedType;
		const FString Type = Property->GetCPPType(&ExtendedType);
		return Type + ExtendedType;
	}

	TSharedRef<FJsonObject> DescribeFunction(const UFunction* Function)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("name"), Function->GetName());
		Json->SetBoolField(TEXT("pure"), Function->HasAnyFunctionFlags(FUNC_BlueprintPure));
		Json->SetStringField(TEXT("class"), Function->GetOwnerClass() != nullptr ? Function->GetOwnerClass()->GetName() : FString());

		bool bAsync = false;
		TArray<TSharedPtr<FJsonValue>> Params;
		for (TFieldIterator<FProperty> It(Function); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
		{
			const FProperty* Param = *It;
			TSharedRef<FJsonObject> ParamJson = MakeShared<FJsonObject>();
			ParamJson->SetStringField(TEXT("name"), Param->GetName());
			ParamJson->SetStringField(TEXT("type"), GetTypeName(Param));

			if (const FDelegateProperty* DelegateProperty = CastField<FDelegateProperty>(Param))
			{
				bAsync = true;
				ParamJson->SetStringField(TEXT("dir"), TEXT("callback"));
				TArray<TSharedPtr<FJsonValue>> CallbackParams;
				for (TFieldIterator<FProperty> SigIt(DelegateProperty->SignatureFunction); SigIt && SigIt->HasAnyPropertyFlags(CPF_Parm); ++SigIt)
				{
					TSharedRef<FJsonObject> CallbackParamJson = MakeShared<FJsonObject>();
					CallbackParamJson->SetStringField(TEXT("name"), SigIt->GetName());
					CallbackParamJson->SetStringField(TEXT("type"), GetTypeName(*SigIt));
					CallbackParams.Add(MakeShared<FJsonValueObject>(CallbackParamJson));
				}
				ParamJson->SetArrayField(TEXT("params"), CallbackParams);
			}
			else if (Param->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				ParamJson->SetStringField(TEXT("dir"), TEXT("return"));
			}
			else
			{
				ParamJson->SetStringField(TEXT("dir"), IsInputParam(Param) ? TEXT("in") : TEXT("out"));
			}

			Params.Add(MakeShared<FJsonValueObject>(ParamJson));
		}

		Json->SetBoolField(TEXT("async"), bAsync);
		Json->SetArrayField(TEXT("params"), Params);
		return Json;
	}

	void ListFunctions(const UClass* Class, TArray<TSharedPtr<FJsonValue>>& OutFunctions, bool bDetailed)
	{
		TSet<FName> Seen;
		for (TFieldIterator<UFunction> It(Class, EFieldIteratorFlags::IncludeSuper); It; ++It)
		{
			const UFunction* Function = *It;
			if (!Function->HasAnyFunctionFlags(FUNC_BlueprintCallable | FUNC_BlueprintPure | FUNC_Exec) || Function->GetOwnerClass() == UObject::StaticClass())
			{
				continue;
			}

			bool bAlreadySeen = false;
			Seen.Add(Function->GetFName(), &bAlreadySeen);
			if (bAlreadySeen)
			{
				continue;
			}

			if (bDetailed)
			{
				OutFunctions.Add(MakeShared<FJsonValueObject>(DescribeFunction(Function)));
			}
			else
			{
				OutFunctions.Add(MakeShared<FJsonValueString>(Function->GetName()));
			}
		}
	}

	TSharedRef<FJsonObject> CallGetters(UObject* Object)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		TSet<FName> Seen;

		for (TFieldIterator<UFunction> It(Object->GetClass(), EFieldIteratorFlags::IncludeSuper); It; ++It)
		{
			UFunction* Function = *It;
			if (!Function->HasAllFunctionFlags(FUNC_BlueprintPure | FUNC_Const | FUNC_Native) || Function->GetOwnerClass() == UObject::StaticClass())
			{
				continue;
			}

			bool bAlreadySeen = false;
			Seen.Add(Function->GetFName(), &bAlreadySeen);
			if (bAlreadySeen)
			{
				continue;
			}

			bool bHasInputs = false;
			bool bHasOutputs = false;
			for (TFieldIterator<FProperty> ParamIt(Function); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
			{
				bHasInputs |= IsInputParam(*ParamIt);
				bHasOutputs |= !IsInputParam(*ParamIt);
			}
			if (bHasInputs || !bHasOutputs)
			{
				continue;
			}

			FStructOnScope Params(Function);
			Object->ProcessEvent(Function, Params.GetStructMemory());

			const FProperty* ReturnProperty = Function->GetReturnProperty();
			TSharedRef<FJsonObject> Outputs = MakeShared<FJsonObject>();
			int32 NumOutputs = 0;
			for (TFieldIterator<FProperty> ParamIt(Function); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
			{
				Outputs->SetField(*ParamIt == ReturnProperty ? TEXT("return") : *ParamIt->GetName(),
					RH_AgentBridgeJson::PropertyToJson(*ParamIt, ParamIt->ContainerPtrToValuePtr<void>(Params.GetStructMemory())));
				++NumOutputs;
			}

			if (NumOutputs == 1 && ReturnProperty != nullptr)
			{
				Json->SetField(Function->GetName(), Outputs->TryGetField(TEXT("return")));
			}
			else
			{
				Json->SetObjectField(Function->GetName(), Outputs);
			}
		}

		return Json;
	}
}
