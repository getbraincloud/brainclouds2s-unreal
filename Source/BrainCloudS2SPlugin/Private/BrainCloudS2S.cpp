// Copyright 2026 bitHeads, Inc. All Rights Reserved.
#include "BrainCloudS2S.h"
#include "S2SGlobalFileV3.h"
#include "S2SRTTComms.h"
#include "S2SServiceName.h"
#include "S2SServiceOperation.h"
#include "S2SOperationParam.h"
#include "S2SRequestBuilder.h"
#include "Logging/LogMacros.h"
#include "Http.h"
#include "Json.h"

// You should place include statements to your module's private header files here.  You only need to
// add includes for headers that are used in most of your module's source files though.
#include "Modules/ModuleManager.h"


// Error code for expired session
static const int SERVER_SESSION_EXPIRED = 40365;

// Consecutive re-auths for an expired session before the request fails
static const int MAX_SESSION_EXPIRED_RETRIES = 3;

// 30 minutes heartbeat interval
static const int HEARTBEAT_INTERVALE_S = 60 * 30;

// Strip newlines/tabs so pretty-printed JSON fits on a single UE_LOG line
static FString CollapseJson(const FString& Json)
{
    FString Result = Json;
    Result.ReplaceInline(TEXT("\r\n"), TEXT(""));
    Result.ReplaceInline(TEXT("\n"), TEXT(""));
    Result.ReplaceInline(TEXT("\t"), TEXT(""));
    return Result;
}

UBrainCloudS2S::UBrainCloudS2S()
{
}

UBrainCloudS2S::~UBrainCloudS2S()
{
    for (int32 i = 0; i < _requestQueue.Num(); ++i)
    {
        if (_requestQueue[i]->pHTTPRequest)
        {
            _requestQueue[i]->pHTTPRequest->CancelRequest();
        }
    }
    _requestQueue.Empty();
}

// -----------------------------------------------------------------------
// Factory
// -----------------------------------------------------------------------

UBrainCloudS2S* UBrainCloudS2S::CreateS2SContext(
    const FString& AppId,
    const FString& ServerName,
    const FString& ServerSecret,
    const FString& Url,
    bool bAutoAuth)
{
    UBrainCloudS2S* Context = NewObject<UBrainCloudS2S>();
    Context->Init(AppId, ServerName, ServerSecret, Url, bAutoAuth);
    return Context;
}

void UBrainCloudS2S::Init(const FString& appId,
    const FString& serverName,
    const FString& serverSecret,
    const FString& url,
    bool autoAuth)
{
    _sessionData.appId = appId;
    _sessionData.serverName = serverName;
    _sessionData.serverSecret = serverSecret;
    _sessionData.url = url;
    _autoAuth = autoAuth;
    _sessionData.state = S2SState::Disconnected;
    _sessionData.heartbeatInterval = HEARTBEAT_INTERVALE_S;

    InitServices();
}

void UBrainCloudS2S::InitServices()
{
    if (!_globalFileV3)
    {
        _globalFileV3 = NewObject<US2SGlobalFileV3>(this);
    }
    _globalFileV3->SetS2SContext(this);
    _globalFileV3->init(_sessionData.url);

    if (!_rttComms)
    {
        _rttComms = NewObject<US2SRTTComms>(this);
    }
    _rttComms->SetS2SContext(this);
}

// -----------------------------------------------------------------------
// Service accessors
// -----------------------------------------------------------------------

US2SGlobalFileV3* UBrainCloudS2S::GetGlobalFileV3() const
{
    return _globalFileV3;
}

US2SRTTComms* UBrainCloudS2S::GetRTTComms() const
{
    return _rttComms;
}

TSharedPtr<UBrainCloudS2S::Request> UBrainCloudS2S::makeAuthRequest(const US2SCallback& callback)
{
    TSharedRef<FJsonObject> AuthData = MakeShared<FJsonObject>();
    AuthData->SetStringField(S2SOperationParam::AppId,        _sessionData.appId);
    AuthData->SetStringField(S2SOperationParam::ServerName,   _sessionData.serverName);
    AuthData->SetStringField(S2SOperationParam::ServerSecret, _sessionData.serverSecret);

    TSharedPtr<Request> pAuthRequest = MakeShared<Request>();
    pAuthRequest->jsonString = S2SRequestBuilder::Build(
        S2SServiceName::AuthenticationV2, S2SServiceOperation::Authenticate, AuthData);
    pAuthRequest->callback = callback;
    pAuthRequest->bIsAuth = true;
    return pAuthRequest;
}

void UBrainCloudS2S::authenticate(const US2SCallback& callback)
{
    if (_sessionData.state != S2SState::Authenticated)
    {
        _sessionData.state = S2SState::Authenticating;
        enqueue(makeAuthRequest(callback));
    }
}

void UBrainCloudS2S::authenticate()
{
    authenticate(std::bind(&UBrainCloudS2S::onAuthenticateCallback, this, std::placeholders::_1));
}

void UBrainCloudS2S::disconnect()
{
    _sessionData.state = S2SState::Disconnected;
    _sessionData.packetId = 0;
    _sessionData.sessionId = "";

    if (_globalFileV3)
    {
        _globalFileV3->disconnect();
    }
    if (_rttComms)
    {
        _rttComms->disconnect();
    }
}

FString UBrainCloudS2S::getSessionID()
{
    return _sessionData.sessionId;
}

US2SSessionData UBrainCloudS2S::getSessionData()
{
    return _sessionData;
}

void UBrainCloudS2S::setTransport(const US2STransport& transport)
{
    _transport = transport;
}

void UBrainCloudS2S::setSessionIdForTesting(const FString& sessionId)
{
    _sessionData.sessionId = sessionId;
}

bool UBrainCloudS2S::isSessionExpired(const TSharedPtr<FJsonObject>& packet, const TSharedPtr<FJsonObject>& message)
{
    const TSharedPtr<FJsonObject>& response = message.IsValid() ? message : packet;
    if (!response.IsValid())
    {
        return false;
    }

    double status = 0;
    double reasonCode = 0;
    response->TryGetNumberField(S2SOperationParam::Status, status);
    response->TryGetNumberField(S2SOperationParam::ReasonCode, reasonCode);
    return static_cast<int32>(status) != 200 && static_cast<int32>(reasonCode) == SERVER_SESSION_EXPIRED;
}

void UBrainCloudS2S::setLogEnabled(bool enabled)
{
    _logEnabled = enabled;
}

void UBrainCloudS2S::setLogObfuscationEnabled(bool enabled)
{
    _logObfuscationEnabled = enabled;
}

FString UBrainCloudS2S::RedactSensitiveJson(const FString& Json)
{
    static const TArray<FString> SensitiveKeys = {
        TEXT("secretKey"), TEXT("serverSecret"), TEXT("ApiKey"),
        TEXT("secret"), TEXT("token"), TEXT("X-RTT-SECRET"), TEXT("sessionId")
    };

    FString Result = Json;
    for (const FString& Key : SensitiveKeys)
    {
        // Search for "key": — without the trailing quote so we can skip optional
        // whitespace between the colon and the opening quote of the value.
        // This handles both compact ("key":"val") and pretty-printed ("key": "val") JSON.
        const FString SearchFor = TEXT("\"") + Key + TEXT("\":");
        int32 KeyStart = Result.Find(SearchFor, ESearchCase::CaseSensitive);
        while (KeyStart != INDEX_NONE)
        {
            // Skip past the colon and any whitespace to find the opening quote
            int32 Pos = KeyStart + SearchFor.Len();
            while (Pos < Result.Len() && Result[Pos] != TCHAR('"')) Pos++;
            if (Pos >= Result.Len()) break;
            const int32 ValueStart = Pos + 1; // skip opening quote
            const int32 ValueEnd = Result.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, ValueStart);
            if (ValueEnd == INDEX_NONE) break;
            Result = Result.Left(ValueStart) + TEXT("[REDACTED]") + Result.Mid(ValueEnd);
            KeyStart = Result.Find(SearchFor, ESearchCase::CaseSensitive, ESearchDir::FromStart, ValueStart + 10);
        }
    }
    return Result;
}

FString UBrainCloudS2S::logJson(const FString& json) const
{
    return CollapseJson(_logObfuscationEnabled ? RedactSensitiveJson(json) : json);
}

void UBrainCloudS2S::sendHeartbeat()
{
    TSharedPtr<Request> pHeartbeatRequest = MakeShared<Request>();
    pHeartbeatRequest->jsonString = S2SRequestBuilder::Build(S2SServiceName::Heartbeat, S2SServiceOperation::Heartbeat);
    pHeartbeatRequest->callback = std::bind(&UBrainCloudS2S::onHeartbeatCallback, this, std::placeholders::_1);
    enqueue(pHeartbeatRequest);
}

// The head of the queue is the request in flight; anything behind it goes out when it reaches the head.
void UBrainCloudS2S::enqueue(const TSharedPtr<Request>& pRequest)
{
    _requestQueue.Add(pRequest);
    if (_requestQueue.Num() == 1)
    {
        queueRequest(pRequest);
    }
}

void UBrainCloudS2S::queueRequest(const TSharedPtr<Request>& pRequest)
{
    FString dataString = "{\"packetId\":" + FString::FromInt(_sessionData.packetId);
    if (_sessionData.sessionId.Len())
    {
        dataString += ",\"sessionId\":\"" + _sessionData.sessionId + "\"";
    }
    dataString += ",\"messages\":[" + pRequest->jsonString + "]}";

    if (_logEnabled)
    {
        UE_LOG(LogBrainCloudS2S, Log, TEXT("Sending request:%s"), *logJson(dataString));
    }

    ++_sessionData.packetId;
    pRequest->bSentWithSession = _sessionData.sessionId.Len() > 0;

    if (_transport)
    {
        pRequest->pHTTPRequest.Reset();
        pRequest->transportResponseCode = 0;
        pRequest->transportResponseBody.Empty();
        _transport(dataString, pRequest->transportResponseCode, pRequest->transportResponseBody);
        pRequest->bHasTransportResponse = true;
        return;
    }

    pRequest->bHasTransportResponse = false;
    pRequest->pHTTPRequest = FHttpModule::Get().CreateRequest();
    pRequest->pHTTPRequest->SetURL(_sessionData.url);
    pRequest->pHTTPRequest->SetVerb(TEXT("POST"));
    pRequest->pHTTPRequest->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
    pRequest->pHTTPRequest->SetContentAsString(dataString);
    pRequest->pHTTPRequest->ProcessRequest();
}

void UBrainCloudS2S::request(const FString& jsonString, const US2SCallback& callback)
{
    if (_logEnabled)
        UE_LOG(LogBrainCloudS2S, Log, TEXT("[S2SRequest] autoAuth: %s"), _autoAuth ? TEXT("true") : TEXT("false"));
    if (_autoAuth)
    {
        if (_sessionData.state != S2SState::Authenticated && !_requestQueue.Num())
        {
            _sessionData.state = S2SState::Authenticating;
            TSharedPtr<Request> pAuthRequest = makeAuthRequest(
                std::bind(&UBrainCloudS2S::onAuthenticateCallback, this, std::placeholders::_1));
            pAuthRequest->bFailsQueue = true;
            enqueue(pAuthRequest);
        }
    }

    TSharedPtr<Request> pRequest = MakeShared<Request>();
    pRequest->jsonString = jsonString;
    pRequest->callback = callback;
    enqueue(pRequest);
}

void UBrainCloudS2S::onHeartbeatCallback(const FString& jsonString)
{
    // Try to deserialize the json
    TSharedRef<TJsonReader<TCHAR>> reader = TJsonReaderFactory<TCHAR>::Create(jsonString);
    TSharedPtr<FJsonObject> pMessage = MakeShareable(new FJsonObject());
    if (FJsonSerializer::Deserialize(reader, pMessage))
    {
        if (pMessage->HasField(TEXT("status")))
        {
            if (pMessage->GetIntegerField(TEXT("status")) == 200)
            {
                return; // All good
            }
        }
    }

    disconnect(); // Something went wrong
}

void UBrainCloudS2S::CheckAuthCredentials(TSharedPtr<FJsonObject> authResponse)
{
    if (authResponse && authResponse->HasField(TEXT("data")))
    {
        const auto& pData = authResponse->GetObjectField(TEXT("data"));
        if (pData->HasField(S2SOperationParam::HeartbeatSeconds))
        {
            _sessionData.heartbeatInterval = pData->GetNumberField(S2SOperationParam::HeartbeatSeconds);
        }
        if (pData->HasField(S2SOperationParam::SessionId))
        {
            _sessionData.sessionId = pData->GetStringField(S2SOperationParam::SessionId);
        }
        _sessionData.heartbeatStartTime = FPlatformTime::Seconds();
        _sessionData.state = S2SState::Authenticated;

        if (_logEnabled)
            UE_LOG(LogBrainCloudS2S, Log, TEXT("S2S Authenticated - set heartbeatInterval to: %.0lf"), _sessionData.heartbeatInterval);
    }
    else
    {
        if (_logEnabled)
            UE_LOG(LogBrainCloudS2S, Error, TEXT("S2S Failed To Authenticate"));
    }
}

void UBrainCloudS2S::onAuthenticateCallback(const FString& jsonString)
{
    // Credentials are applied in handleResponse.
    if (_logEnabled)
        UE_LOG(LogBrainCloudS2S, Log, TEXT("S2S Authenticate result: %s"), *logJson(jsonString));
}

static FString MakeErrorJson(int32 status, const FString& message)
{
    TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
    Error->SetNumberField(S2SOperationParam::Status, status);
    Error->SetStringField(TEXT("message"), message);
    FString Output;
    TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Output);
    FJsonSerializer::Serialize(Error, Writer);
    return Output;
}

static int32 GetStatus(const TSharedPtr<FJsonObject>& json)
{
    double status = 0;
    if (json.IsValid())
    {
        json->TryGetNumberField(S2SOperationParam::Status, status);
    }
    return static_cast<int32>(status);
}

// Calls back the head of the queue, then sends the next one.
void UBrainCloudS2S::completeActiveRequest(const FString& result)
{
    TSharedPtr<Request> pActiveRequest = _requestQueue[0];
    if (!pActiveRequest->bIsAuth)
    {
        _sessionExpiredRetries = 0;
    }

    // Called before dequeuing so requests made from the callback queue up behind it.
    if (pActiveRequest->callback)
    {
        pActiveRequest->callback(result);
    }

    if (_requestQueue.Num() && _requestQueue[0] == pActiveRequest)
    {
        _requestQueue.RemoveAt(0);
    }
    if (_requestQueue.Num())
    {
        queueRequest(_requestQueue[0]);
    }
}

void UBrainCloudS2S::handleResponse(int32 responseCode, const FString& responseBody)
{
    TSharedPtr<Request> pActiveRequest = _requestQueue[0];
    pActiveRequest->pHTTPRequest.Reset();

    TSharedPtr<FJsonObject> jsonPacket;
    TSharedPtr<FJsonObject> jsonMessage;
    TSharedRef<TJsonReader<TCHAR>> reader = TJsonReaderFactory<TCHAR>::Create(responseBody);
    if (FJsonSerializer::Deserialize(reader, jsonPacket) && jsonPacket.IsValid())
    {
        const TArray<TSharedPtr<FJsonValue>>* messages = nullptr;
        if (jsonPacket->TryGetArrayField(S2SOperationParam::MessageResponses, messages) && messages && messages->Num())
        {
            const TSharedPtr<FJsonObject>* pMessage = nullptr;
            if ((*messages)[0]->TryGetObject(pMessage) && pMessage)
            {
                jsonMessage = *pMessage;
            }
        }
    }
    else
    {
        jsonPacket.Reset();
        UE_LOG(LogBrainCloudS2S, Error, TEXT("S2S Invalid JSON: %s"), *logJson(responseBody));
    }

    // The message when there is one, else the packet, else a generated error.
    FString result;
    if (jsonMessage.IsValid())
    {
        TSharedRef<TJsonWriter<>> writer = TJsonWriterFactory<>::Create(&result);
        FJsonSerializer::Serialize(jsonMessage.ToSharedRef(), writer);
    }
    else if (jsonPacket.IsValid())
    {
        result = responseBody;
    }
    else
    {
        result = MakeErrorJson(900, FString::Printf(TEXT("Invalid response, HTTP %d"), responseCode));
    }

    // A request sent without a session (manual context before authenticate) just fails.
    const bool bExpired = !pActiveRequest->bIsAuth && pActiveRequest->bSentWithSession
        && isSessionExpired(jsonPacket, jsonMessage);
    if (responseCode == 200 || bExpired)
    {
        if (_logEnabled)
        {
            UE_LOG(LogBrainCloudS2S, Log, TEXT("S2S Response: %s"), *logJson(result));
        }
    }
    else
    {
        UE_LOG(LogBrainCloudS2S, Error, TEXT("S2S Failed: %s"), *logJson(responseBody));
    }

    if (bExpired)
    {
        if (_sessionExpiredRetries < MAX_SESSION_EXPIRED_RETRIES)
        {
            ++_sessionExpiredRetries;
            UE_LOG(LogBrainCloudS2S, Warning, TEXT("S2S session expired, re-authenticating (retry %d of %d)"),
                _sessionExpiredRetries, MAX_SESSION_EXPIRED_RETRIES);

            // Drop the session; the heartbeat only runs while authenticated.
            _sessionData.state = S2SState::Authenticating;
            _sessionData.sessionId = "";
            _sessionData.packetId = 0;

            // Re-auth goes ahead of the expired request, which stays queued and is resent after it.
            TSharedPtr<Request> pAuthRequest = makeAuthRequest(
                std::bind(&UBrainCloudS2S::onAuthenticateCallback, this, std::placeholders::_1));
            pAuthRequest->bFailsQueue = true;
            _requestQueue.Insert(pAuthRequest, 0);
            queueRequest(pAuthRequest);
            return;
        }

        UE_LOG(LogBrainCloudS2S, Warning, TEXT("S2S session expired after %d retries"), MAX_SESSION_EXPIRED_RETRIES);
    }

    if (pActiveRequest->bIsAuth)
    {
        if (GetStatus(jsonMessage) == 200)
        {
            CheckAuthCredentials(jsonMessage);
        }
        else
        {
            _sessionData.state = S2SState::Disconnected;

            if (pActiveRequest->bFailsQueue)
            {
                // Re-auth or auto-auth failed: everything queued behind it gets the auth failure.
                TArray<TSharedPtr<Request>> failed = MoveTemp(_requestQueue);
                _requestQueue.Reset();
                _sessionExpiredRetries = 0;
                for (const TSharedPtr<Request>& pFailed : failed)
                {
                    if (pFailed->callback)
                    {
                        pFailed->callback(result);
                    }
                }
                return;
            }
        }
    }

    completeActiveRequest(result);
}

void UBrainCloudS2S::runCallbacks()
{
    if (_requestQueue.Num())
    {
        TSharedPtr<Request> pActiveRequest = _requestQueue[0];
        if (pActiveRequest->bHasTransportResponse)
        {
            pActiveRequest->bHasTransportResponse = false;
            handleResponse(pActiveRequest->transportResponseCode, pActiveRequest->transportResponseBody);
        }
        else if (pActiveRequest->pHTTPRequest.IsValid())
        {
            const EHttpRequestStatus::Type status = pActiveRequest->pHTTPRequest->GetStatus();
            if (status == EHttpRequestStatus::Succeeded)
            {
                FHttpResponsePtr resp = pActiveRequest->pHTTPRequest->GetResponse();
                if (resp.IsValid())
                {
                    handleResponse(resp->GetResponseCode(), resp->GetContentAsString());
                }
                else
                {
                    pActiveRequest->pHTTPRequest.Reset();
                    completeActiveRequest(MakeErrorJson(900, TEXT("HTTP Request failed")));
                }
            }
            else if (status != EHttpRequestStatus::Processing && status != EHttpRequestStatus::NotStarted)
            {
                UE_LOG(LogBrainCloudS2S, Error, TEXT("S2S Failed"));
                pActiveRequest->pHTTPRequest.Reset();
                completeActiveRequest(MakeErrorJson(900, TEXT("HTTP Request failed")));
            }
        }
        else
        {
            // Never sent; send it now.
            queueRequest(pActiveRequest);
        }
    }

    //Send heartbeat if we have to
    if (_sessionData.state == S2SState::Authenticated)
    {
        auto now = FPlatformTime::Seconds();
        auto timeDiff = now - _sessionData.heartbeatStartTime;

        if (timeDiff >= _sessionData.heartbeatInterval)
        {
            sendHeartbeat();
            _sessionData.heartbeatStartTime = now;
        }
    }

    // Drive service callbacks
    if (_globalFileV3)
    {
        _globalFileV3->runCallbacks();
    }
    if (_rttComms)
    {
        _rttComms->runCallbacks();
    }
}

// -----------------------------------------------------------------------
// Blueprint-callable RunCallbacks (uppercase, calls lowercase runCallbacks)
// -----------------------------------------------------------------------

void UBrainCloudS2S::RunCallbacks()
{
    runCallbacks();
}

// -----------------------------------------------------------------------
// Blueprint wrapper helper
// -----------------------------------------------------------------------

US2SCallback UBrainCloudS2S::WrapBPDelegate(const FS2SResponseDelegate& Delegate)
{
    FS2SResponseDelegate DelegateCopy = Delegate;
    return [DelegateCopy](const FString& JsonResponse)
    {
        bool bSuccess = false;
        TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(JsonResponse);
        TSharedPtr<FJsonObject> JsonObj;
        if (FJsonSerializer::Deserialize(Reader, JsonObj) && JsonObj->HasField(TEXT("status")))
        {
            bSuccess = (JsonObj->GetIntegerField(TEXT("status")) == 200);
        }
        DelegateCopy.ExecuteIfBound(bSuccess, JsonResponse);
    };
}

// -----------------------------------------------------------------------
// Blueprint wrappers
// -----------------------------------------------------------------------

void UBrainCloudS2S::S2S_SetLogEnabled(bool bEnabled)
{
    setLogEnabled(bEnabled);
}

void UBrainCloudS2S::S2S_SetLogObfuscationEnabled(bool bEnabled)
{
    setLogObfuscationEnabled(bEnabled);
}

void UBrainCloudS2S::S2S_Request(const FString& JsonString, const FS2SResponseDelegate& Callback)
{
    request(JsonString, WrapBPDelegate(Callback));
}

void UBrainCloudS2S::S2S_Authenticate(const FS2SResponseDelegate& Callback)
{
    authenticate(WrapBPDelegate(Callback));
}

void UBrainCloudS2S::S2S_Disconnect()
{
    disconnect();
}

FString UBrainCloudS2S::S2S_GetSessionID() const
{
    return _sessionData.sessionId;
}

bool UBrainCloudS2S::S2S_IsAuthenticated() const
{
    return _sessionData.state == S2SState::Authenticated;
}

bool UBrainCloudS2S::S2S_IsSessionExpired(const FString& JsonResponse)
{
    TSharedPtr<FJsonObject> Json;
    TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(JsonResponse);
    if (!FJsonSerializer::Deserialize(Reader, Json) || !Json.IsValid())
    {
        return false;
    }
    return isSessionExpired(Json, nullptr);
}
