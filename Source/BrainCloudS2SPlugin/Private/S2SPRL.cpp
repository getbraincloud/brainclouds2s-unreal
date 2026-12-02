#include "S2SPRL.h"
#include "BrainCloudS2S.h"
#include "S2SRTTComms.h"
#include "S2SServiceName.h"
#include "S2SOperationParam.h"
#include "HAL/PlatformMisc.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

static FString PrlToJson(const TSharedRef<FJsonObject>& Json)
{
    FString Out;
    TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
    FJsonSerializer::Serialize(Json, Writer);
    return Out;
}

static TSharedPtr<FJsonObject> PrlParse(const FString& Json)
{
    TSharedPtr<FJsonObject> Obj;
    TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Json);
    if (FJsonSerializer::Deserialize(Reader, Obj) && Obj.IsValid())
    {
        return Obj;
    }
    return nullptr;
}

static int32 PrlStatus(const FString& Json)
{
    TSharedPtr<FJsonObject> Obj = PrlParse(Json);
    double Status = 0;
    if (Obj.IsValid())
    {
        Obj->TryGetNumberField(S2SOperationParam::Status, Status);
    }
    return static_cast<int32>(Status);
}

// Leading integer like std::stoi: optional whitespace and sign, then at least one digit.
static bool PrlParseInt(const FString& Value, int32& Out)
{
    int32 i = 0;
    while (i < Value.Len() && FChar::IsWhitespace(Value[i])) ++i;
    const int32 Start = i;
    if (i < Value.Len() && (Value[i] == TCHAR('-') || Value[i] == TCHAR('+'))) ++i;
    const int32 DigitsStart = i;
    while (i < Value.Len() && FChar::IsDigit(Value[i])) ++i;
    if (i == DigitsStart)
    {
        return false;
    }
    Out = FCString::Atoi(*Value.Mid(Start, i - Start));
    return true;
}

static void PrlLog(const FString& Message)
{
    UE_LOG(LogBrainCloudS2S, Log, TEXT("[PRL] %s"), *Message);
}

// --------------------------------------------------------------------------
// Environment helpers
// --------------------------------------------------------------------------

US2SPRL* US2SPRL::CreateS2SPRL()
{
    return NewObject<US2SPRL>();
}

bool US2SPRL::isPreReadyLaunch()
{
    return FPlatformMisc::GetEnvironmentVariable(TEXT("PRE_READY_LAUNCH")).Equals(TEXT("true"), ESearchCase::IgnoreCase);
}

int32 US2SPRL::getTimeoutSecs()
{
    int32 Secs = 0;
    if (PrlParseInt(FPlatformMisc::GetEnvironmentVariable(TEXT("PRL_TIMEOUT_SECS")), Secs))
    {
        return Secs;
    }
    if (PrlParseInt(FPlatformMisc::GetEnvironmentVariable(TEXT("PRE_READY_LAUNCH_TIMEOUT_SECS")), Secs))
    {
        return Secs;
    }
    return 60;
}

FString US2SPRL::parseServerContext()
{
    FString Value = FPlatformMisc::GetEnvironmentVariable(TEXT("SERVER_CONTEXT"));
    if (Value.Len() >= 2 && Value[0] == TCHAR('\'') && Value[Value.Len() - 1] == TCHAR('\''))
    {
        Value = Value.Mid(1, Value.Len() - 2);
    }
    Value.ReplaceInline(TEXT("\\\""), TEXT("\""), ESearchCase::CaseSensitive);
    if (Value.IsEmpty() || Value[0] != TCHAR('{'))
    {
        return TEXT("{}");
    }
    return Value;
}

bool US2SPRL::isComplete() const
{
    return _complete;
}

// --------------------------------------------------------------------------
// Session requests
// --------------------------------------------------------------------------

FString US2SPRL::buildSessionRequest(const TCHAR* operation) const
{
    TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
    Data->SetStringField(TEXT("serverId"), FPlatformMisc::GetEnvironmentVariable(TEXT("SERVER_ID")));
    TSharedPtr<FJsonObject> ServerContext = PrlParse(parseServerContext());
    Data->SetObjectField(TEXT("serverContext"), ServerContext.IsValid() ? ServerContext : MakeShared<FJsonObject>());

    TSharedRef<FJsonObject> Request = MakeShared<FJsonObject>();
    Request->SetStringField(TEXT("service"), TEXT("roomServer"));
    Request->SetStringField(TEXT("operation"), operation);
    Request->SetObjectField(TEXT("data"), Data);
    return PrlToJson(Request);
}

void US2SPRL::sendSessionEnded(UBrainCloudS2S* s2s, const US2SCallback& callback)
{
    if (!s2s)
    {
        return;
    }
    PrlLog(TEXT("Sending SYS_ROOM_SESSION_ENDED."));
    s2s->request(buildSessionRequest(TEXT("SYS_ROOM_SESSION_ENDED")), callback);
}

// --------------------------------------------------------------------------
// start: main PRL flow
// --------------------------------------------------------------------------

void US2SPRL::start(UBrainCloudS2S* s2s, const FString& lobbyId, const US2SPRLCompleteCallback& callback)
{
    _s2s = s2s;
    _lobbyId = lobbyId;
    _callback = callback;
    _state = EPrlState::ConnectingRTT;
    _complete = false;

    if (!_s2s)
    {
        complete(false);
        return;
    }

    const int32 TimeoutSecs = getTimeoutSecs();
    PrlLog(FString::Printf(TEXT("Starting PRL flow. lobbyId=%s, timeoutSecs=%d"), *lobbyId, TimeoutSecs));

    TWeakObjectPtr<US2SPRL> Weak(this);
    _s2s->GetRTTComms()->registerRTTCallback([Weak](const FString& JsonData)
    {
        if (Weak.IsValid()) Weak->onRTTMessage(JsonData);
    });

    // Ticker rather than a thread so completion stays on the game thread.
    stopTimeout();
    if (TimeoutSecs > 0)
    {
        _deadline = FPlatformTime::Seconds() + TimeoutSecs;
        _tickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &US2SPRL::tickTimeout));
    }

    _s2s->GetRTTComms()->enableRTT(
        [Weak](const FString&)
        {
            if (Weak.IsValid()) Weak->onRTTConnected();
        },
        [Weak](const FString& Error)
        {
            if (!Weak.IsValid()) return;
            PrlLog(TEXT("RTT connection failed: ") + Error);
            Weak->complete(false);
        });
}

void US2SPRL::onRTTConnected()
{
    if (_complete) return;

    const FString ChannelId = buildChannelId();
    PrlLog(TEXT("RTT connected. Subscribing to channel: ") + ChannelId);
    _state = EPrlState::SubscribingChannel;

    TSharedRef<FJsonObject> ChannelData = MakeShared<FJsonObject>();
    ChannelData->SetStringField(TEXT("channelId"), ChannelId);
    ChannelData->SetNumberField(TEXT("maxReturn"), 50);
    TSharedRef<FJsonObject> ChannelRequest = MakeShared<FJsonObject>();
    ChannelRequest->SetStringField(TEXT("service"), S2SServiceName::Chat);
    ChannelRequest->SetStringField(TEXT("operation"), TEXT("SYS_CHANNEL_CONNECT"));
    ChannelRequest->SetObjectField(TEXT("data"), ChannelData);

    TWeakObjectPtr<US2SPRL> Weak(this);
    _s2s->request(PrlToJson(ChannelRequest), [Weak](const FString& ChannelResult)
    {
        if (!Weak.IsValid() || Weak->_complete) return;
        if (PrlStatus(ChannelResult) != 200)
        {
            PrlLog(TEXT("Failed to subscribe to channel: ") + ChannelResult);
            Weak->complete(false);
            return;
        }

        PrlLog(TEXT("Channel subscribed. Notifying session started."));
        Weak->_state = EPrlState::NotifyingSessionStarted;

        Weak->_s2s->request(Weak->buildSessionRequest(TEXT("SYS_ROOM_SESSION_STARTED")), [Weak](const FString& SessionResult)
        {
            if (!Weak.IsValid() || Weak->_complete) return;
            if (PrlStatus(SessionResult) != 200)
            {
                PrlLog(TEXT("SYS_ROOM_SESSION_STARTED failed: ") + SessionResult);
                Weak->complete(false);
                return;
            }

            PrlLog(TEXT("Session started. Querying lobby state."));
            Weak->_state = EPrlState::QueryingLobbyState;

            TSharedRef<FJsonObject> LobbyData = MakeShared<FJsonObject>();
            LobbyData->SetStringField(TEXT("lobbyId"), Weak->_lobbyId);
            TSharedRef<FJsonObject> LobbyRequest = MakeShared<FJsonObject>();
            LobbyRequest->SetStringField(TEXT("service"), TEXT("lobby"));
            LobbyRequest->SetStringField(TEXT("operation"), TEXT("GET_LOBBY_DATA"));
            LobbyRequest->SetObjectField(TEXT("data"), LobbyData);

            Weak->_s2s->request(PrlToJson(LobbyRequest), [Weak](const FString& LobbyResult)
            {
                if (!Weak.IsValid() || Weak->_complete) return;
                const FString LobbyState = parseLobbyState(LobbyResult);
                PrlLog(TEXT("Initial lobby state: ") + (LobbyState.IsEmpty() ? FString(TEXT("null")) : LobbyState));
                Weak->handleLobbyState(LobbyState);
            });
        });
    });
}

// Lobby state pushes arrive here.
void US2SPRL::onRTTMessage(const FString& jsonData)
{
    if (_complete || _state != EPrlState::WaitingForLobbyReady) return;
    const FString LobbyState = parseLobbyStateFromRTT(jsonData);
    if (!LobbyState.IsEmpty())
    {
        PrlLog(TEXT("RTT lobby state update: ") + LobbyState);
        handleLobbyState(LobbyState);
    }
}

bool US2SPRL::tickTimeout(float deltaTime)
{
    if (_complete)
    {
        _tickerHandle.Reset();
        return false;
    }
    if (FPlatformTime::Seconds() >= _deadline)
    {
        PrlLog(TEXT("Timeout elapsed, exiting."));
        _tickerHandle.Reset();
        complete(false);
        return false;
    }
    return true;
}

// --------------------------------------------------------------------------
// Internal helpers
// --------------------------------------------------------------------------

void US2SPRL::stopTimeout()
{
    if (_tickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(_tickerHandle);
        _tickerHandle.Reset();
    }
}

void US2SPRL::complete(bool proceed)
{
    if (_complete) return;
    _complete = true;
    _state = EPrlState::Complete;
    stopTimeout();

    if (_s2s)
    {
        _s2s->GetRTTComms()->deregisterRTTCallback();
    }
    if (_callback)
    {
        _callback(proceed);
    }
}

void US2SPRL::BeginDestroy()
{
    stopTimeout();
    Super::BeginDestroy();
}

// Lobby id <appId>:<instanceId> -> channel <appId>:sy:_lobby_<instanceId>
FString US2SPRL::buildChannelId() const
{
    FString InstanceId = _lobbyId;
    int32 Colon = INDEX_NONE;
    if (_lobbyId.FindChar(TCHAR(':'), Colon))
    {
        InstanceId = _lobbyId.Mid(Colon + 1);
    }
    return _s2s->getSessionData().appId + TEXT(":sy:_lobby_") + InstanceId;
}

// GET_LOBBY_DATA: { "status": 200, "data": { "state": "..." } }
FString US2SPRL::parseLobbyState(const FString& resultJson)
{
    TSharedPtr<FJsonObject> Json = PrlParse(resultJson);
    if (!Json.IsValid() || PrlStatus(resultJson) != 200) return FString();
    const TSharedPtr<FJsonObject>* Data = nullptr;
    FString State;
    if (Json->TryGetObjectField(TEXT("data"), Data) && Data)
    {
        (*Data)->TryGetStringField(TEXT("state"), State);
    }
    return State;
}

// RTT push: { "service":"chat", "operation":"INCOMING", "data":{ "content":{ "data":{ "lobby":{ "state":"..." } } } } }
FString US2SPRL::parseLobbyStateFromRTT(const FString& jsonData)
{
    TSharedPtr<FJsonObject> Json = PrlParse(jsonData);
    FString Service, Operation, State;
    if (!Json.IsValid()
        || !Json->TryGetStringField(TEXT("service"), Service) || Service != TEXT("chat")
        || !Json->TryGetStringField(TEXT("operation"), Operation) || Operation != TEXT("INCOMING"))
    {
        return FString();
    }

    const TSharedPtr<FJsonObject>* Data = nullptr;
    const TSharedPtr<FJsonObject>* Content = nullptr;
    const TSharedPtr<FJsonObject>* ContentData = nullptr;
    const TSharedPtr<FJsonObject>* Lobby = nullptr;
    if (Json->TryGetObjectField(TEXT("data"), Data) && Data
        && (*Data)->TryGetObjectField(TEXT("content"), Content) && Content
        && (*Content)->TryGetObjectField(TEXT("data"), ContentData) && ContentData
        && (*ContentData)->TryGetObjectField(TEXT("lobby"), Lobby) && Lobby)
    {
        (*Lobby)->TryGetStringField(TEXT("state"), State);
    }
    return State;
}

void US2SPRL::handleLobbyState(const FString& lobbyState)
{
    if (lobbyState.IsEmpty())
    {
        PrlLog(TEXT("Lobby not found, exiting."));
        complete(false);
    }
    else if (lobbyState == TEXT("disbanded"))
    {
        PrlLog(TEXT("Lobby disbanded, exiting."));
        complete(false);
    }
    else if (lobbyState == TEXT("starting"))
    {
        PrlLog(TEXT("Lobby is starting, proceeding with launch."));
        complete(true);
    }
    else
    {
        PrlLog(FString::Printf(TEXT("Lobby state is '%s', waiting for RTT update."), *lobbyState));
        _state = EPrlState::WaitingForLobbyReady;
    }
}

// --------------------------------------------------------------------------
// Blueprint wrappers
// --------------------------------------------------------------------------

bool US2SPRL::S2S_IsPreReadyLaunch()
{
    return isPreReadyLaunch();
}

int32 US2SPRL::S2S_GetTimeoutSecs()
{
    return getTimeoutSecs();
}

FString US2SPRL::S2S_ParseServerContext()
{
    return parseServerContext();
}

bool US2SPRL::S2S_IsComplete() const
{
    return isComplete();
}

void US2SPRL::S2S_Start(UBrainCloudS2S* Context, const FString& LobbyId, const FS2SPRLCompleteDelegate& OnComplete)
{
    FS2SPRLCompleteDelegate Copy = OnComplete;
    start(Context, LobbyId, [Copy](bool bProceed) { Copy.ExecuteIfBound(bProceed); });
}

void US2SPRL::S2S_SendSessionEnded(UBrainCloudS2S* Context, const FS2SResponseDelegate& Callback)
{
    FS2SResponseDelegate Copy = Callback;
    sendSessionEnded(Context, [Copy](const FString& JsonResponse)
    {
        Copy.ExecuteIfBound(PrlStatus(JsonResponse) == 200, JsonResponse);
    });
}
