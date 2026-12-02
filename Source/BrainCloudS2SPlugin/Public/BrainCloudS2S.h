// Copyright 2026 bitHeads, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "BrainCloudS2STypes.h"

#include <functional>
#include <memory>
#include <string>

#include "BrainCloudS2S.generated.h"

/**
 *
 */

class IHttpRequest;
class US2SGlobalFileV3;
class US2SRTTComms;

using US2SCallback = std::function<void(const FString&)>;

// Stands in for HTTP: gets the packet, returns the HTTP status and body.
using US2STransport = std::function<void(const FString& packet, int32& responseCode, FString& responseBody)>;

enum S2SState : uint8 {
    Disconnected = 0,
    Authenticating = 1,
    Authenticated = 2
};

struct US2SSessionData
{
    FString appId;
    FString serverName;
    FString serverSecret;
    FString url;
    FString sessionId;
    int32 packetId = 0;
    double heartbeatStartTime = 0;
    double heartbeatInterval;
    S2SState state = S2SState::Disconnected;
};


UCLASS(BlueprintType)
class BRAINCLOUDS2SPLUGIN_API UBrainCloudS2S : public UObject
{
    GENERATED_BODY()

public:
	UBrainCloudS2S();

	virtual ~UBrainCloudS2S();

    // -----------------------------------------------------------------------
    // Factory
    // -----------------------------------------------------------------------

    /**
     * Creates and initializes a new S2S context. This is the recommended way
     * to create an instance from both C++ and Blueprints.
     *
     * @param AppId          Application ID
     * @param ServerName     Server name
     * @param ServerSecret   Server secret key
     * @param Url            The server url to send the request to.
     * @param bAutoAuth      When true, authentication happens automatically on the first request.
     * @return A fully initialized UBrainCloudS2S instance.
     */
    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Create S2S Context"))
    static UBrainCloudS2S* CreateS2SContext(
        const FString& AppId,
        const FString& ServerName,
        const FString& ServerSecret,
        const FString& Url,
        bool bAutoAuth);

    // -----------------------------------------------------------------------
    // Original C++ API (signatures preserved)
    // -----------------------------------------------------------------------

    /*
     * INIT - used to initialize s2s app settings if needed.
     * @param appId Application ID
     * @param serverName Server name
     * @param serverSecret Server secret key
     * @param url The server url to send the request to.
     */
    void Init(
        const FString& appId,
        const FString& serverName,
        const FString& serverSecret,
        const FString& url,
        bool autoAuth
    );

    /*
     * Set whether S2S messages and errors are logged to the console
     * @param enabled Will log if true. Default false
     */
    void setLogEnabled(bool enabled);

    /*
     * Set whether sensitive fields (e.g. serverSecret) are obfuscated in logs.
     * Obfuscation is enabled by default. Disable only for local debugging.
     * @param enabled Will obfuscate if true. Default true
     */
    void setLogObfuscationEnabled(bool enabled);

    /*
     * Send an S2S request.
     * @param json Content to be sent
     * @param callback Callback function
     */
    void request(const FString& jsonString, const US2SCallback& callback);

    /*
     * Update and perform callbacks on the calling thread.
     */
    void runCallbacks();

    /*
    * Authenticate with brainCloud. If autoAuth is set to false, which is
    * the default, this must be called successfully before doing other
    * requests. See S2SContext::create
    * @param callback Callback function
    */
    void authenticate(const US2SCallback& callback);

    /*
    Authenticate without custom callback, it will default to using
    ours instead.
    */
    void authenticate();

    /*
    * Disconnect
    */
    void disconnect();

    FString getSessionID();

    US2SSessionData getSessionData();

    /*
     * Expired when the message, or the packet if there's no message, has
     * status != 200 and reason_code 40365.
     */
    static bool isSessionExpired(const TSharedPtr<FJsonObject>& packet, const TSharedPtr<FJsonObject>& message);

    // -----------------------------------------------------------------------
    // Test seams
    // -----------------------------------------------------------------------

    /* Routes requests through transport instead of HTTP. Empty restores HTTP. */
    void setTransport(const US2STransport& transport);

    /* Replaces the session id, e.g. to force a packet-level expiry. */
    void setSessionIdForTesting(const FString& sessionId);

    // -----------------------------------------------------------------------
    // Service accessors
    // -----------------------------------------------------------------------

    /** Returns the Global File V3 service owned by this context. */
    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Get Global File V3"))
    US2SGlobalFileV3* GetGlobalFileV3() const;

    /** Returns the RTT communications service owned by this context. */
    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Get RTT Comms"))
    US2SRTTComms* GetRTTComms() const;

    // -----------------------------------------------------------------------
    // Blueprint-callable wrappers
    // -----------------------------------------------------------------------

    /** Blueprint-callable version of runCallbacks(). Drives all service callbacks and HTTP completions. */
    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Run Callbacks"))
    void RunCallbacks();

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Set Log Enabled"))
    void S2S_SetLogEnabled(bool bEnabled);

    /** Enables or disables obfuscation of sensitive fields (e.g. serverSecret) in logs. On by default. */
    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Set Log Obfuscation Enabled"))
    void S2S_SetLogObfuscationEnabled(bool bEnabled);

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Request"))
    void S2S_Request(const FString& JsonString, const FS2SResponseDelegate& Callback);

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Authenticate"))
    void S2S_Authenticate(const FS2SResponseDelegate& Callback);

    UFUNCTION(BlueprintCallable, Category = "BrainCloud|S2S", meta = (DisplayName = "Disconnect"))
    void S2S_Disconnect();

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S", meta = (DisplayName = "Get Session ID"))
    FString S2S_GetSessionID() const;

    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S", meta = (DisplayName = "Is Authenticated"))
    bool S2S_IsAuthenticated() const;

    /** True when a callback's JSON is a session expiry (status != 200, reason_code 40365), i.e. it ran out of re-auth retries. */
    UFUNCTION(BlueprintCallable, BlueprintPure, Category = "BrainCloud|S2S", meta = (DisplayName = "Is Session Expired"))
    static bool S2S_IsSessionExpired(const FString& JsonResponse);

private:
    struct Request
    {
        FString jsonString;
        US2SCallback callback;
        TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> pHTTPRequest;
        bool bIsAuth = false;
        bool bFailsQueue = false;      // auth whose failure fails everything queued (re-auth, auto-auth)
        bool bSentWithSession = false; // only these are recovered on expiry
        bool bHasTransportResponse = false;
        int32 transportResponseCode = 0;
        FString transportResponseBody;
    };

    TSharedPtr<Request> makeAuthRequest(const US2SCallback& callback);
    void enqueue(const TSharedPtr<Request>& pRequest);
    void queueRequest(const TSharedPtr<Request>& pRequest);
    void handleResponse(int32 responseCode, const FString& responseBody);
    void completeActiveRequest(const FString& result);
    void sendHeartbeat();
    FString logJson(const FString& json) const;

    void onAuthenticateCallback(const FString& jsonString);
    void onHeartbeatCallback(const FString& jsonString);

    void CheckAuthCredentials(TSharedPtr<FJsonObject> authResponse);

    /** Helper: wraps an FS2SResponseDelegate into a US2SCallback. */
    static US2SCallback WrapBPDelegate(const FS2SResponseDelegate& Delegate);

    /** Creates and initializes owned service sub-objects. Called after Init(). */
    void InitServices();

    /** Replaces the value of sensitive JSON fields (e.g. serverSecret) with "***". */
    static FString RedactSensitiveJson(const FString& Json);

    US2STransport _transport;
    int32 _sessionExpiredRetries = 0;
    bool _autoAuth = false;
    bool _logEnabled = false;
    bool _logObfuscationEnabled = true;

    US2SSessionData _sessionData;

    TArray<TSharedPtr<Request>> _requestQueue;

    // Owned service instances
    UPROPERTY()
    US2SGlobalFileV3* _globalFileV3 = nullptr;

    UPROPERTY()
    US2SRTTComms* _rttComms = nullptr;
};
