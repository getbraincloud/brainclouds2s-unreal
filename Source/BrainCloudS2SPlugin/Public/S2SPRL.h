#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "BrainCloudS2STypes.h"

#include <functional>

#include "S2SPRL.generated.h"

class UBrainCloudS2S;

using US2SCallback = std::function<void(const FString&)>;
using US2SPRLCompleteCallback = std::function<void(bool proceedWithLaunch)>;

DECLARE_DYNAMIC_DELEGATE_OneParam(FS2SPRLCompleteDelegate, bool, bProceedWithLaunch);

/**
 * Pre-Ready Launch (PRL) flow for custom servers launched by brainCloud.
 *
 * When PRE_READY_LAUNCH is "true" the server waits for its lobby to reach "starting" before launching:
 *
 *   US2SPRL* Prl = US2SPRL::CreateS2SPRL();   // keep it referenced until complete
 *   if (US2SPRL::isPreReadyLaunch())
 *   {
 *       Prl->start(Context, LobbyId, [](bool bProceed) { ... });
 *       // keep calling Context->runCallbacks() until Prl->isComplete()
 *   }
 */
UCLASS(BlueprintType)
class BRAINCLOUDS2SPLUGIN_API US2SPRL : public UObject
{
    GENERATED_BODY()

public:
    virtual void BeginDestroy() override;

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Create S2S PRL"))
    static US2SPRL* CreateS2SPRL();

    /** True when PRE_READY_LAUNCH is "true" (any case). */
    static bool isPreReadyLaunch();

    /** PRL_TIMEOUT_SECS, else PRE_READY_LAUNCH_TIMEOUT_SECS, else 60. */
    static int32 getTimeoutSecs();

    /** SERVER_CONTEXT as a JSON string, unwrapping single quotes and \" escapes; "{}" when missing or not JSON. */
    static FString parseServerContext();

    bool isComplete() const;

    /**
     * Runs the PRL flow on an authenticated context: enable RTT, SYS_CHANNEL_CONNECT the lobby channel,
     * SYS_ROOM_SESSION_STARTED, GET_LOBBY_DATA, then wait for "starting" (proceed) or "disbanded"/missing (exit).
     * Times out after getTimeoutSecs(). Uses the context's RTT callback slot until complete.
     */
    void start(UBrainCloudS2S* s2s, const FString& lobbyId, const US2SPRLCompleteCallback& callback);

    /** Sends SYS_ROOM_SESSION_ENDED; call before the server exits. Callback may be null. */
    void sendSessionEnded(UBrainCloudS2S* s2s, const US2SCallback& callback);

    // -----------------------------------------------------------------------
    // Blueprint wrappers
    // -----------------------------------------------------------------------

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Is Pre Ready Launch"))
    static bool S2S_IsPreReadyLaunch();

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Get PRL Timeout Secs"))
    static int32 S2S_GetTimeoutSecs();

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Parse Server Context"))
    static FString S2S_ParseServerContext();

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Is PRL Complete"))
    bool S2S_IsComplete() const;

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Start PRL"))
    void S2S_Start(UBrainCloudS2S* Context, const FString& LobbyId, const FS2SPRLCompleteDelegate& OnComplete);

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S|PRL", meta = (DisplayName = "Send Session Ended"))
    void S2S_SendSessionEnded(UBrainCloudS2S* Context, const FS2SResponseDelegate& Callback);

private:
    enum class EPrlState : uint8
    {
        Idle,
        ConnectingRTT,
        SubscribingChannel,
        NotifyingSessionStarted,
        QueryingLobbyState,
        WaitingForLobbyReady,
        Complete
    };

    void onRTTConnected();
    void onRTTMessage(const FString& jsonData);
    bool tickTimeout(float deltaTime);
    void complete(bool proceed);
    FString buildChannelId() const;
    FString buildSessionRequest(const TCHAR* operation) const;
    static FString parseLobbyState(const FString& resultJson);
    static FString parseLobbyStateFromRTT(const FString& jsonData);
    void handleLobbyState(const FString& lobbyState);
    void stopTimeout();

    UPROPERTY()
    UBrainCloudS2S* _s2s = nullptr;

    FString _lobbyId;
    US2SPRLCompleteCallback _callback;
    EPrlState _state = EPrlState::Idle;
    bool _complete = false;
    double _deadline = 0;
    FTSTicker::FDelegateHandle _tickerHandle;
};
