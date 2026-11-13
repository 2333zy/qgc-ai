/****************************************************************************
 *
 * (c) 2009-2024 QGROUNDCONTROL PROJECT <http://www.qgroundcontrol.org>
 *
 * QGroundControl is licensed according to the terms in the file
 * COPYING.md in the root of the source code directory.
 *
 ****************************************************************************/

/**
 * @file AIDiagnosticController.h
 * @brief PX4 diagnostic conversations, local draft tools and human-authorized flight proposals.
 * @author lvguofei; Codex (M1/M3 updates)
 * @date 2026-08-11
 * @ingroup AnalyzeView
 */
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QDateTime>
#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QList>
#include <QtCore/QMetaObject>
#include <QtCore/QObject>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QUrl>
#include <QtCore/QVariant>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtPositioning/QGeoCoordinate>

#include "PX4DiagnosticProvider.h"
#include "Vehicle.h"

class Fact;
class FactGroup;
class AIAssistantSettings;

class AIDiagnosticController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(bool configured READ configured NOTIFY configuredChanged)
    Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
    Q_PROPERTY(bool pendingActionAvailable READ pendingActionAvailable NOTIFY pendingActionChanged)
    Q_PROPERTY(QString pendingActionTitle READ pendingActionTitle NOTIFY pendingActionChanged)
    Q_PROPERTY(QString pendingActionDescription READ pendingActionDescription NOTIFY pendingActionChanged)
    Q_PROPERTY(QString pendingActionCommand READ pendingActionCommand NOTIFY pendingActionChanged)
    Q_PROPERTY(QString pendingActionRisk READ pendingActionRisk NOTIFY pendingActionChanged)
    Q_PROPERTY(bool activeVehicleAvailable READ activeVehicleAvailable NOTIFY activeVehicleChanged)
    Q_PROPERTY(bool activeVehicleSupported READ activeVehicleSupported NOTIFY activeVehicleChanged)
    Q_PROPERTY(QString activeVehicleStatusText READ activeVehicleStatusText NOTIFY activeVehicleChanged)

public:
    explicit AIDiagnosticController(QObject *parent = nullptr);
    ~AIDiagnosticController() override;

    bool busy() const { return _busy; }
    bool configured() const;
    QString errorText() const { return _errorText; }
    bool pendingActionAvailable() const { return _pendingActionAvailable; }
    QString pendingActionTitle() const { return _pendingActionTitle; }
    QString pendingActionDescription() const { return _pendingActionDescription; }
    QString pendingActionCommand() const { return _pendingActionCommand; }
    QString pendingActionRisk() const { return _pendingActionRisk; }
    bool activeVehicleAvailable() const;
    bool activeVehicleSupported() const;
    QString activeVehicleStatusText() const;

    /**
     * @brief Start a model conversation or prepare local mission facts for a clear flight request.
     * @param question Current user text; never an authorization to send flight commands.
     */
    Q_INVOKABLE void ask(const QString &question);
    /**
     * @brief Answer with current draft facts, optional vehicle context and attached diagnostic evidence.
     * @param question Latest user text for diagnostic, local planning or a separate mission proposal.
     * @param consoleText Untrusted diagnostic evidence, excluded from mission authorization.
     */
    Q_INVOKABLE void askWithEvidence(const QString &question, const QString &consoleText);
    /**
     * @brief Explain historical ULog evidence and separately labeled frozen task context without tools.
     * @param analysis Versioned numerical evidence and optional same-flight taskContext.
     * @param question Optional report focus, or empty for the standard report.
     */
    void analyzeFlightLog(const QJsonObject &analysis, const QString &question = QString());
    /**
     * @brief Explain a bounded event batch, with no tools or active-vehicle binding.
     * @param evidence Versioned event JSON with the flight ID and reception timestamps.
     */
    void explainFlightEvents(const QJsonObject &evidence);
    /**
     * @brief Recognize clear mission requests for the local fallback and initial facts.
     * @param question Latest user text, excluding history and attached evidence.
     * @return Whether to prepare a proposal locally; the model can recognize additional expressions.
     */
    Q_INVOKABLE bool isMissionExecutionRequest(const QString &question) const;
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clearConversation();
    Q_INVOKABLE void approvePendingAction();
    Q_INVOKABLE void rejectPendingAction();

signals:
    void busyChanged();
    void configuredChanged();
    void errorTextChanged();
    void pendingActionChanged();
    void answerDelta(const QString &delta);
    void answerFinalized(const QString &answer);
    void answerReady(const QString &answer);
    void conversationCleared();
    void requestFailed(const QString &errorText);
    void activeVehicleChanged();

private slots:
    void _replyFinished();
    void _replyReadyRead();
    void _requestTimedOut();
    void _consoleCommandTimedOut();
    void _receiveConsoleData(uint8_t device, uint8_t flags, uint16_t timeout, uint32_t baudrate, const QByteArray &data);
    void _activeVehicleChanged(Vehicle *vehicle);

private:
    friend class AIDiagnosticControllerTest;

    enum ToolExecutionKind {
        ToolExecutionImmediate,
        ToolExecutionConsole,
        ToolExecutionRequestMessage,
        ToolExecutionSetMessageInterval
    };

    struct PendingConsoleToolCommand {
        QString toolCallId;
        QString toolName;
        QString command;
        QJsonObject arguments;
        ToolExecutionKind executionKind = ToolExecutionImmediate;
        int componentId = MAV_COMP_ID_AUTOPILOT1;
        int messageId = 0;
        int intervalUsec = 0;
        int ttlSeconds = 0;
    };

    struct AIToolCallbackData {
        QPointer<AIDiagnosticController> controller;
        QPointer<Vehicle> vehicle;
        PendingConsoleToolCommand toolCommand;
        quint64 requestGeneration = 0;
        bool restoreScheduled = false;
    };

    static QString _responseLanguagePolicy();
    QString _standardSystemPrompt() const;
    bool _checkTlsAvailable(const QUrl &url, QString *errorText) const;
    QString _tlsUnavailableText() const;
    QString _formatNetworkErrorText(QNetworkReply::NetworkError networkError, const QUrl &url, const QString &errorText, const QByteArray &payload = QByteArray(), int httpStatusCode = 0) const;
    QString _responseErrorText(const QByteArray &payload) const;
    bool _shouldRetryNetworkError(QNetworkReply::NetworkError networkError) const;
    static QString _resolvedEndpointUrl(AIAssistantSettings *settings);
    void _applyProviderPreset(AIAssistantSettings *settings);
    QString _authorizationHeaderValue(AIAssistantSettings *settings) const;
    QByteArray _formData(const QList<QPair<QString, QString>> &fields) const;
    bool _postChatRequest(const QJsonArray &messages, bool includeTools, const QString &toolChoice = QString());
    void _handleSseLine(const QByteArray &line);
    void _applyStreamChunk(const QJsonObject &chunk);
    void _handleAssistantReply(const QJsonObject &messageObject);
    void _resetStreamState();
    QJsonArray _buildToolDefinitions() const;
    QJsonObject _buildVehicleSnapshot(Vehicle *vehicle) const;
    QJsonObject _buildRequestContext(Vehicle *vehicle, const QString &consoleText, bool *consoleTextTruncated = nullptr) const;
    QJsonObject _buildHealthAndArmingCheckReportJson(Vehicle *vehicle) const;
    QJsonObject _buildLinkStatusJson(Vehicle *vehicle) const;
    QJsonObject _factGroupToJson(const FactGroup *factGroup) const;
    QJsonObject _parameterToJson(const Fact *fact) const;
    QJsonObject _mavlinkMessageToJson(const mavlink_message_t &message) const;
    QString _trimConsoleContext(const QString &consoleText, bool *truncated) const;
    QList<PendingConsoleToolCommand> _automaticConsoleToolCommandsForQuestion(const QString &question) const;
    PendingConsoleToolCommand _makeSensorStatusToolCommand(const QString &toolCallId, const QString &sensorType) const;
    PendingConsoleToolCommand _makeParamToolCommand(const QString &toolCallId, const QString &paramName) const;
    QJsonObject _toolCallMessageForCommands(const QList<PendingConsoleToolCommand> &toolCommands) const;
    QJsonObject _toolCallObjectForCommand(const PendingConsoleToolCommand &toolCommand) const;
    void _startToolExecution(const QJsonArray &toolCalls);
    void _appendToolResult(const PendingConsoleToolCommand &toolCommand, const QJsonObject &result);
    bool _buildAIToolCommand(const QJsonObject &toolCall, PendingConsoleToolCommand *toolCommand, QJsonObject *immediateResult) const;
    QJsonObject _executeImmediateToolCommand(const PendingConsoleToolCommand &toolCommand);
    bool _missionProposalAllowed(const QString &question) const;
    void _answerMissionLocally(const QString &question, const QVariantMap &execution);
    QJsonObject _missionPlanForRequest() const;
    QString _consoleCommandForSensorStatus(const QString &sensorType) const;
    QString _normalizedSensorType(const QString &sensorType) const;
    bool _isSafePx4ParameterName(const QString &paramName) const;
    bool _isWhitelistedConsoleCommand(const QString &command) const;
    bool _isSafeMavlinkMessageId(int messageId) const;
    bool _validateVehicleForAITool(Vehicle *vehicle, const QString &toolName, QString *errorText) const;
    bool _toolRequiresUserApproval(const PendingConsoleToolCommand &toolCommand) const;
    void _setPendingApproval(const PendingConsoleToolCommand &toolCommand);
    void _clearPendingApproval();
    QJsonObject _toolResultObject(const QString &toolCallId, const QString &toolName, const QJsonObject &arguments, const QString &status, const QString &message, const QString &command = QString(), const QString &output = QString(), bool outputTruncated = false) const;
    void _executeNextConsoleToolCommand();
    void _executePendingMavlinkToolCommand(const PendingConsoleToolCommand &toolCommand);
    QJsonObject _consoleToolResult(const PendingConsoleToolCommand &toolCommand, const QString &output, bool outputTruncated) const;
    void _finishActiveConsoleToolCommand();
    void _finishActiveMavlinkToolCommand(const PendingConsoleToolCommand &toolCommand, const QJsonObject &result);
    QJsonObject _requestMessageToolResult(const PendingConsoleToolCommand &toolCommand, MAV_RESULT commandResult, Vehicle::RequestMessageResultHandlerFailureCode_t failureCode, const mavlink_message_t &message) const;
    QJsonObject _messageIntervalToolResult(const PendingConsoleToolCommand &toolCommand, int compId, const mavlink_command_ack_t &ack, Vehicle::MavCmdResultFailureCode_t failureCode, bool restoreScheduled) const;
    static bool _scheduleMessageIntervalRestore(Vehicle *vehicle, const PendingConsoleToolCommand &toolCommand);
    void _finishToolExecution();
    void _clearConsoleToolExecution(bool sendClose);
    void _sendSerialData(const QByteArray &data, bool close = false);
    QString _cleanConsoleOutput(const QByteArray &output, bool *truncated) const;
    bool _answerContainsInternalToolMarkup(const QString &answer) const;
    static void _requestMessageResultHandler(void *resultHandlerData, MAV_RESULT commandResult, Vehicle::RequestMessageResultHandlerFailureCode_t failureCode, const mavlink_message_t &message);
    static void _mavCommandResultHandler(void *resultHandlerData, int compId, const mavlink_command_ack_t &ack, Vehicle::MavCmdResultFailureCode_t failureCode);
    void _clearPendingChatState();
    void _bindRequestVehicle(Vehicle *vehicle);
    void _unbindRequestVehicle();
    void _observeActiveVehicle(Vehicle *vehicle);
    void _appendConversationMessage(const QString &role, const QString &content);
    void _setBusy(bool busy);
    void _setErrorText(const QString &errorText);
    void _failRequest(const QString &errorText);
    void _clearReply(bool abortReply);

    QNetworkAccessManager _networkManager;
    PX4DiagnosticProvider _px4Provider;
    QPointer<Vehicle> _requestVehicle;
    QPointer<Vehicle> _observedVehicle;
    QDateTime _lastVehicleMessageReceivedAt;
    QElapsedTimer _lastVehicleMessageAge;
    QDateTime _lastRadioStatusReceivedAt;
    QElapsedTimer _lastRadioStatusAge;
    QNetworkReply *_reply = nullptr;
    QTimer _timeoutTimer;
    QTimer _consoleCommandTimer;
    QJsonArray _conversationHistory;
    QJsonArray _pendingMessages;
    QJsonArray _pendingToolResultMessages;
    QJsonObject mission_execution_for_request_;
    QList<PendingConsoleToolCommand> _pendingConsoleToolCommands;
    PendingConsoleToolCommand _activeConsoleToolCommand;
    PendingConsoleToolCommand _activeMavlinkToolCommand;
    PendingConsoleToolCommand _pendingApprovalToolCommand;
    QMetaObject::Connection _consoleDataConnection;
    QMetaObject::Connection _requestVehicleDestroyedConnection;
    QMetaObject::Connection _requestVehicleCommunicationConnection;
    QList<QMetaObject::Connection> _activeVehicleStatusConnections;
    QByteArray _activeConsoleOutput;
    QString _errorText;
    QString _pendingActionTitle;
    QString _pendingActionDescription;
    QString _pendingActionCommand;
    QString _pendingActionRisk;
    QString _pendingQuestion;
    QString _pendingToolChoice;
    QByteArray _responseBody;
    QByteArray _sseBuffer;
    QJsonArray _streamToolCalls;
    QString _streamContent;
    QString _streamErrorText;
    int _remainingToolRounds = 0;
    int _remainingConsoleCommands = 0;
    int _remainingLowPrivilegeMavlinkCommands = 0;
    int _networkRetryCount = 0;
    quint64 _requestGeneration = 0;
    bool _pendingRequestIncludesTools = false;
    bool _internalToolMarkupRetryUsed = false;
    bool _automaticToolExecution = false;
    bool _activeConsoleOutputTruncated = false;
    bool _pendingActionAvailable = false;
    bool _busy = false;
    bool _streamDetected = false;
    bool _answerStreamedThisQuestion = false;

    static constexpr int kRequestTimeoutMsec = 30000;
    static constexpr int kNetworkRetryDelayMsec = 1200;
    static constexpr int kConsoleCommandTimeoutMsec = 3000;
    static constexpr int kConsoleContextMaxChars = 12000;
    static constexpr int kConsoleCommandOutputMaxChars = 8192;
    static constexpr int kNetworkErrorBodyMaxChars = 2000;
    static constexpr int kConversationMessageLimit = 16;
    static constexpr int kMaxToolRounds = 3;
    static constexpr int kMaxToolCallsPerRound = 10;
    static constexpr int kMaxConsoleCommandsPerQuestion = 3;
    static constexpr int kMaxLowPrivilegeMavlinkCommandsPerQuestion = 1;
    static constexpr int kMaxMavlinkMessageIntervalHz = 5;
    static constexpr int kMaxMavlinkMessageIntervalTtlSeconds = 30;
    static constexpr int kMaxNetworkRetryCount = 2;
};
