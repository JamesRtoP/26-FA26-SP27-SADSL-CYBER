#include <QNetworkReply>
#include <QDebug>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include "clientservice.h"
#include <QNetworkRequest> // describes one HTTP request
#include <QUrl>
#include <QDateTime>

// Longest we ever wait between reconnect attempts
static constexpr int MaxReconnectDelayMs = 30000;

// How many events the homeserver returns per request (its default page size).
static constexpr int EventPageSize = 100;

// How often we ping the homeserver to check the connection is alive.
static constexpr int LiveKeepAliveMs = 30000;

// How long a connection attempt may take before we give up and retry.
static constexpr int LiveConnectTimeoutMs = 10000;
static constexpr int RequestTimeoutMs = 15000;
#include "otherclientpublickeys.h"

ClientService::ClientService(QObject *parent)
    : QObject{parent}
{
    // When the live connection opens, tell the server who we are.
    // The server drops connections that don't authenticate quickly.
    connect(&liveSocket, &QWebSocket::connected, this, [this](){
        // The attempt finished opening, so cancel its timeout.
        connectTimeoutTimer.stop();

        QJsonObject auth;
        auth["type"] = "auth";
        auth["authToken"] = authToken;

        liveSocket.sendTextMessage(QString::fromUtf8(
            QJsonDocument(auth).toJson(QJsonDocument::Compact)));
    });

    // Every message the server pushes down the live connection goes to
    // handleLiveMessage
    connect(&liveSocket, &QWebSocket::textMessageReceived,
                this, &ClientService::handleLiveMessage);

    // The retry timer fires once per attempt. When it fires, try to connect.
    reconnectTimer.setSingleShot(true);
    connect(&reconnectTimer, &QTimer::timeout,
            this, &ClientService::connectLive);

    // If the live connection closes, or an attempt to open it fails, schedule
    // a retry. A failed attempt (for example, the server is down) may report
    // an error without a clean "disconnected", so we listen for both.
    connect(&liveSocket, &QWebSocket::disconnected,
            this, &ClientService::scheduleReconnect);
    connect(&liveSocket, &QWebSocket::errorOccurred,
            this, &ClientService::scheduleReconnect);

    // Heartbeat: every LiveKeepAliveMs, check the connection is still alive.
    keepAliveTimer.setInterval(LiveKeepAliveMs);
    connect(&keepAliveTimer, &QTimer::timeout,
            this, &ClientService::checkLiveConnection);

    // The server answered our ping, so the connection is alive.
    connect(&liveSocket, &QWebSocket::pong, this, [this]() {
        awaitingPong = false;
    });


    // Give up on an attempt that hasn't finished opening in time, so a server
    // that accepts the connection but never answers can't leave us stuck.
    connectTimeoutTimer.setSingleShot(true);
    connectTimeoutTimer.setInterval(LiveConnectTimeoutMs);
    connect(&connectTimeoutTimer, &QTimer::timeout, this, [this]() {
        qWarning() << "Live connection attempt timed out";
        liveSocket.abort();
        scheduleReconnect();
    });

    // The connection closed, so stop pinging until it is authenticated again.
    connect(&liveSocket, &QWebSocket::disconnected, this, [this]() {
        keepAliveTimer.stop();
        awaitingPong = false;
    });
    this->keys = nullptr;
}

/*
 * Sends a registration request to the homeserver
 * Register button -> POST /register
 */
void ClientService::registerUser(const QString &username,
                                 const QString &password)
{
    QNetworkRequest request(QUrl("http://127.0.0.1:8080/register"));
    request.setTransferTimeout(RequestTimeoutMs);

    // tells HTTP request that body will contain JSON
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    this->keys = std::make_unique<Q3Crypto::ClientKeyStorage>();

    Q3Crypto::SharedKeyBytesStorage shareMe = this->keys->getKeyBytes();

    QJsonObject data;
    data["username"] = username;
    data["password"] = password;
    data["SharedKeyBytesStorage"] = shareMe.toJson();


    // wrap JSON object in JSON document of bytes
    QByteArray jsonData = QJsonDocument(data).toJson(QJsonDocument::Compact);

    // Send post request and store homeserver's reply
    QNetworkReply *reply = networkManager.post(request, jsonData);

    // once homeserver finished responding run code
    // First 'this' lets Qt manage the connection
    // Second 'this' lets the lambda access the ClientService to emit registration signals
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString response = QString::fromUtf8(reply->readAll());
        if (statusCode == 200 || statusCode == 201){
            emit registrationSucceeded();
        } else{
            emit registrationFailed(response);
            this->keys = nullptr;
        }
        reply->deleteLater();
    });
}

/*
 * Sends a login request to the homeserver
 * Login button -> POST /login
 */
void ClientService::loginUser(const QString &username, const QString &password)
{
    QNetworkRequest request(QUrl("http://127.0.0.1:8080/login"));
    request.setTransferTimeout(RequestTimeoutMs);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["username"] = username;
    data["password"] = password;

    QByteArray jsonData = QJsonDocument(data).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = networkManager.post(request, jsonData);

    connect(reply, &QNetworkReply::finished, this, [this, reply, username](){
        int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString response = QString::fromUtf8(reply->readAll());
        if (statusCode == 200){
            QJsonDocument jsonDoc = QJsonDocument::fromJson(response.toUtf8());
            if (jsonDoc.isObject()){
                QJsonObject jsonObj = jsonDoc.object();
                QString authToken = jsonObj["authToken"].toString();
                if (!authToken.isEmpty()){
                    // open this account's local storage before showing the chat screen
                    if (!openDatabase(username)){
                        emit loginFailed("Could not open local message storage");
                    } else{
                        this->authToken = authToken;
                        this->currentUsername = username;
                        emit loginSucceeded(authToken);
                    }
                } else{
                    emit loginFailed("Authentication token missing");
                }
            } else{
                emit loginFailed("Invalid server response");
            }
        } else {
            emit loginFailed(response);
        }
        reply->deleteLater();
    });
}

/*
 * Starts a chat: fetches the recipient's keys, then sends the PQXDH initial message
 * Start chat -> GET /user/keys -> POST /user/events
 */
void ClientService::startChat(const QString &recipient)
{
    if (!this->keys) {
        emit chatFailed("Your keys are not loaded");
        return;
    }

    // Wait for this recipient's result only, then disconnect both handlers
    auto onSuccess = std::make_shared<QMetaObject::Connection>();
    auto onFailure = std::make_shared<QMetaObject::Connection>();

    *onSuccess = connect(this, &ClientService::publicKeysRetrieved, this,
                         [this, recipient, onSuccess, onFailure](const QString &who, const QJsonObject &keys) {
                             if (who != recipient)
                                 return;
                             disconnect(*onSuccess);
                             disconnect(*onFailure);
                             sendInitialMessage(recipient, keys);
                         });

    *onFailure = connect(this, &ClientService::publicKeysRetrievalFailed, this,
                         [this, recipient, onSuccess, onFailure](const QString &who, const QString &error) {
                             if (who != recipient)
                                 return;
                             disconnect(*onSuccess);
                             disconnect(*onFailure);
                             emit chatFailed("Could not get " + recipient + "'s keys: " + error);
                         });

    getPublicKeys(recipient);
}

/*
 * Runs PQXDH against the fetched bundle and sends the initial message
 */
void ClientService::sendInitialMessage(const QString &recipient, const QJsonObject &keys)
{
    Q3Crypto::PQXDHInitialMessage message;
    try {
        Q3Crypto::otherClientPublicKeys targetsKeys(keys);   // parse the fetched bundle

        Q3Crypto::EVP_PKEY_X25519_ptr EK_A = Q3Crypto::generateX25519Key();
        Q3Crypto::SecretData<32> SK;
        message = targetsKeys.generateInitialMessage(this->keys->getIdentityKey(), EK_A, "Initiate Chat", SK);
        EK_A.reset();   // spec 3.3: delete the ephemeral private key once SK exists
        this->handshakeKeys[recipient] = std::move(SK);

    } catch (const std::exception &e) {
        emit chatFailed(QString("Key Verification Failed") + e.what());
        return;
    }

    QNetworkRequest request(QUrl("http://127.0.0.1:8080/user/events"));
    request.setTransferTimeout(RequestTimeoutMs);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["authToken"] = authToken;
    data["recipient"] = recipient;
    data["sender"] = currentUsername;
    data["eventType"] = "start_chat";
    data["data"] = Q3Crypto::initialMessageToJson(message);
    data["timestamp"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    QByteArray jsonData = QJsonDocument(data).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = networkManager.post(request, jsonData);
    connect(reply, &QNetworkReply::finished, this, [this, reply, recipient]() {
        int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString response = QString::fromUtf8(reply->readAll());

        if (statusCode == 200 || statusCode == 201) {
            // remember the recipient locally once the homeserver accepts the chat
            if (database && !database->addContact(recipient)) {
                qWarning() << "Failed to store contact:" << database->lastError();
            }
            emit chatStarted();
        } else {
            this->handshakeKeys.erase(recipient);   // Bob never got the message, so drop SK
            emit chatFailed(response.isEmpty() ? "Failed to start chat" : response);
        }
        reply->deleteLater();
    });
}

/*
 * Sends a message event to the homeserver
 * Send message -> POST /user/events
 */
void ClientService::sendMessage(const QString &recipient, const QString &message){
    // save the message as pending before sending, so it is kept even if the request fails
    QDateTime sentAt = QDateTime::currentDateTimeUtc();
    std::optional<qint64> messageId;
    if (database){
        std::optional<qint64> contactId = database->addContact(recipient);
        if (contactId){
            messageId = database->addMessage(*contactId, MessageDirection::Outgoing, message,
                                             sentAt, MessageStatus::Pending);
        }
    }
    if (!messageId){
        qWarning() << "Failed to store message:" << (database ? database->lastError() : "not logged in");
        emit messageFailed("Could not save message locally");
        return;
    }

    QNetworkRequest request(QUrl("http://127.0.0.1:8080/user/events"));
    request.setTransferTimeout(RequestTimeoutMs);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["authToken"] = authToken;
    data["recipient"] = recipient;
    data["sender"] = currentUsername;
    data["eventType"] = "message";
    const std::string messageString = message.toStdString();
    Q3Crypto::AES_256Result result = Q3Crypto::encryptWithAES_256_GCM(this->handshakeKeys[recipient], std::vector<uint8_t>(messageString.begin(), messageString.end()), std::vector<uint8_t>());
    data["data"] = Q3Crypto::AESR_256ResultToJson(result); // TO-DO: Encrypt Message
    data["timestamp"] = sentAt.toString(Qt::ISODate);

    QByteArray jsonData = QJsonDocument(data).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = networkManager.post(request, jsonData);
    connect(reply, &QNetworkReply::finished, this, [this,reply,messageId = *messageId](){
        int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QString response = QString::fromUtf8(reply->readAll());

        if(statusCode == 200 || statusCode == 201){
            // keep the server's event ID (if returned) so a later sync won't duplicate this message
            std::optional<qint64> serverEventId;
            QJsonObject body = QJsonDocument::fromJson(response.toUtf8()).object();
            if (body.contains("id")){
                serverEventId = body["id"].toInteger();
            }
            database->updateMessageStatus(messageId, MessageStatus::Sent, serverEventId);
            emit messageSent();
        } else{
            database->updateMessageStatus(messageId, MessageStatus::Failed);
            emit messageFailed(response.isEmpty() ? "Failed to send message" : response);
        }
        reply->deleteLater();
    });
}

/*
 * Loads the logged-in user's event queue from the homeserver.
 * GET /user/events
 */
void ClientService::loadEvents()
{
    if (authToken.isEmpty() || currentUsername.isEmpty()) {
        emit eventsLoadFailed("Missing login information");
        return;
    }

    QNetworkRequest request(
        QUrl("http://127.0.0.1:8080/user/events"));
    request.setTransferTimeout(RequestTimeoutMs);

    request.setHeader(
        QNetworkRequest::ContentTypeHeader,
        "application/json");

    QJsonObject data;
    data["username"] = currentUsername;
    data["authToken"] = authToken;

    QByteArray jsonData =
        QJsonDocument(data).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = networkManager.sendCustomRequest(
        request,
        QByteArrayLiteral("GET"),
        jsonData);

    connect(reply, &QNetworkReply::finished, this,[this, reply]() {
        // Start the live connection only now. The history below sets the
        // catch-up bookmark synchronously, so by the time the connection
        // authenticates and syncs, it already knows what the UI has loaded.
        connectLive();
        const int statusCode = reply->attribute(
                                        QNetworkRequest::HttpStatusCodeAttribute
                                        ).toInt();

        const QByteArray response = reply->readAll();

        if (statusCode == 204
            || (statusCode == 200
                && response.trimmed().isEmpty())) {
            emit eventsLoaded(QVariantList{});
            reply->deleteLater();
            return;
        }

        if (statusCode != 200) {
            const QString message =
                QString::fromUtf8(response);

            emit eventsLoadFailed(
                message.isEmpty()
                    ? "Failed to load events"
                    : message);

            reply->deleteLater();
            return;
        }

        const QJsonDocument document =
            QJsonDocument::fromJson(response);

        if (!document.isArray()) {
            emit eventsLoadFailed(
                "Invalid event queue response");
            reply->deleteLater();
            return;
        }

        QVariantList events;

        for (const QJsonValue &value : document.array()) {
            if (!value.isObject())
                continue;

            const QJsonObject wrapper = value.toObject();
            QJsonObject event;

            // Homeserver returns { "id": ..., "body": {...} }.
            if (wrapper.value("body").isObject()) {
                event = wrapper.value("body").toObject();
                if(event.value("eventType").toString() == "start_chat")
                {
                    Q3Crypto::SecretData<32> SK = this->keys->getSKFromInitialMessage(Q3Crypto::initialMessageFromJson(event.value("data").toObject()));
                    this->handshakeKeys[event.value("sender").toString()]= std::move(SK);
                }
                if (wrapper.contains("id")) {
                    event["id"] = wrapper.value("id");

                    // History loaded at login counts as "seen", so catch-up
                    // only fetches what is newer than this.
                    rememberEventId(wrapper.value("id").toInteger());
                }


            } else {
                event = wrapper;
            }

            events.append(event.toVariantMap());
        }

        emit eventsLoaded(events);
        reply->deleteLater();
    });
}
/*
 * Returns the stored messages with a recipient, oldest first
 * Each entry: {id, direction: "in"/"out", body, sentAt (Date), status: "pending"/"sent"/"failed"/"deleted"}
 */
QVariantList ClientService::conversationHistory(const QString &recipient, int limit){
    QVariantList history;
    if (!database){
        return history;
    }
    std::optional<StoredContact> contact = database->contact(recipient);
    if (!contact){
        return history; // no conversation with this recipient yet
    }
    std::optional<QList<StoredMessage>> messages = database->messages(contact->id, 0, limit);
    if (!messages){
        qWarning() << "Failed to load messages:" << database->lastError();
        return history;
    }
    for (const StoredMessage &message : *messages){
        QVariantMap entry;
        entry["id"] = message.id;
        entry["direction"] = ClientDatabase::toText(message.direction);
        entry["body"] = message.body;
        entry["sentAt"] = message.sentAt;
        entry["status"] = ClientDatabase::toText(message.status);
        history.append(entry);
    }
    return history;
}

/*
 * Opens the signed-in user's local database, replacing any previous account's
 */
bool ClientService::openDatabase(const QString &username){
    std::unique_ptr<ClientDatabase> userDatabase = std::make_unique<ClientDatabase>();
    if (!userDatabase->open(ClientDatabase::pathForUser(username))){
        qWarning() << "Failed to open local database:" << userDatabase->lastError();
        return false;
    }
    database = std::move(userDatabase);
    return true;
}

/*
 * Opens the live WebSocket connection to the homeserver
 *
 * The connection stays open so the server can push new events to us that
 * moment they happen. This only starts the connection and returns immediately.
 * The socket's connected() signal fires once it is ready.
 */
void ClientService::connectLive()
{
    // Connection should be kept alive. If it drops, the
    // reconnect logic will retry.
    wantLive = true;

    // Don't dial again if already connected or an attempt is in
    // progress.
    if (liveSocket.state() != QAbstractSocket::UnconnectedState) {
        return;
    }

    // The homeserver uses port 8080 for HTTP and port 8081 for live
    // WebSockets connections. "ws://" is the WebSocket version of "http://"
    liveSocket.open(QUrl("ws://127.0.0.1:8081"));

    // Start the clock on this attempt. The connected lambda stops it.
    connectTimeoutTimer.start();
}

/*
 * Handles one message pushed by the homeserver on the live socket.
 *
 * Every message is a JSON object with a "type" field:
 *      "authenticated" -> the server accepted our token
 *      "event" -> a new event (chat message/request) for us
 *      "error" -> server rejected something and will close socket
 */
void ClientService::handleLiveMessage(const QString &text)
{
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isObject()){
        return; // not JSON we understand, so ignore it
    }

    const QJsonObject message = doc.object();
    const QString type = message.value("type").toString();

    if (type == "authenticated"){
        // The connection is healthy again, so the next failure starts from a
        // short wait instead of the long one.
        reconnectDelayMs = 1000;
        qDebug() << "Live connection authenticated";

        // Start the heartbeat now that the connection is confirmed good.
        awaitingPong = false;
        keepAliveTimer.start();

        // Fetch anything we missed while we were not connected.
        syncEvents();
    } else if (type == "event"){
        const qint64 id = message.value("id").toInteger();
        processEvent(id, message.value("body").toObject());

        // Move the catch-up bookmark forward, even for events processEvent
        // skipped (such as our own), so they are never requested again.
        rememberEventId(id);
    } else if (type == "error") {
        qWarning() << "Live connection error:" << message.value("message").toString();
    }
}

/*
 * Applies one event from the homeserver. Stores it locally and tells the UI.
 */
void ClientService::processEvent(qint64 id, const QJsonObject &body)
{
    if(!database) {
        return; // Not logged in, so there is no local database to store into
    }

    const QString sender = body.value("sender").toString();
    const QString eventType = body.value("eventType").toString();

    // ensures we don't store our messages twice if server sends ours back to us
    if(sender.compare(currentUsername, Qt::CaseInsensitive) == 0){
        return;
    }

    if(eventType == "message"){
        QDateTime sentAt = QDateTime::fromString(body.value("timestamp").toString(), Qt::ISODate);
        if(!sentAt.isValid()){
            sentAt = QDateTime::currentDateTimeUtc();
        }
        Q3Crypto::AES_256Result encrypted = Q3Crypto::AESR_256ResultFromJson(body.value("data").toObject()); //TO-DO: Decrypt message
        std::vector<uint8_t> plaintext = Q3Crypto::decryptWithAES_256_GCM(this->handshakeKeys[sender], encrypted, std::vector<uint8_t>());
        std::string str(plaintext.begin(), plaintext.end());
        const QString text = QString::fromStdString(str);
        // Make sure sender is in our contacts, then store message
        const std::optional<qint64> contactId = database->addContact(sender);
        if(!contactId || !database->addMessage(*contactId, MessageDirection::Incoming,
                                                  text, sentAt, MessageStatus::Sent, id)){
            qWarning() << "Failed to store incoming message:" << database ->lastError();
            return;
        }
        emit messageReceived(sender, text, sentAt);
    }
    else if (eventType == "start_chat")
    {
        Q3Crypto::SecretData<32> SK = this->keys->getSKFromInitialMessage(Q3Crypto::initialMessageFromJson(body.value("data").toObject()));
        this->handshakeKeys[body.value("sender").toString()]= std::move(SK);
    }
}

/*
 * Schedules another connection attempt after a delay that doubles each time
 * (1s, 2s, 4s ... up to MaxReconnectDelayMs).
 *
 * Does nothing if we are not supposed to be connected, or if an attempt is
 * already scheduled.
 */
void ClientService::scheduleReconnect()
{
    if (!wantLive || reconnectTimer.isActive()) {
        return;
    }
    qDebug() << "Live connection lost; retrying in" << reconnectDelayMs << "ms";
    reconnectTimer.start(reconnectDelayMs);
    reconnectDelayMs = qMin(reconnectDelayMs * 2, MaxReconnectDelayMs);
}

/**
 * Returns the highest homeserver event ID this account has processed.
 * Catch-up asks the server only for events newer than this.
 */
qint64 ClientService::lastEventId()
{
    if (!database) {
        return 0;
    }

    const std::optional<QString> value = database->setting("last_event_id");
    return value ? value->toLongLong() : 0;
}

/**
 * Saves id as the catch-up bookmark, but only if it is newer than the one we
 * already have, so an old event can never move the bookmark backwards.
 */
void ClientService::rememberEventId(qint64 id)
{
    if (!database || id <= lastEventId()) {
        return;
    }

    if (!database->setSetting("last_event_id", QString::number(id))) {
        qWarning() << "Failed to save last_event_id:" << database->lastError();
    }
}

/**
 * Asks the homeserver for events newer than our bookmark and feeds each one
 * to processEvent, the same path live pushes take. If a full page comes back
 * there may be more waiting, so it asks again.
 *
 * GET /user/events with {"username", "authToken", "afterId"}
 */
void ClientService::syncEvents()
{
    if (authToken.isEmpty() || currentUsername.isEmpty() || !database) {
        return;
    }

    QNetworkRequest request(QUrl("http://127.0.0.1:8080/user/events"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["username"] = currentUsername;
    data["authToken"] = authToken;
    data["afterId"] = lastEventId();

    QNetworkReply *reply = networkManager.sendCustomRequest(
        request, QByteArrayLiteral("GET"),
        QJsonDocument(data).toJson(QJsonDocument::Compact));

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const int statusCode =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray response = reply->readAll();
        reply->deleteLater();

        if (statusCode != 200) {
            qWarning() << "Event sync failed with status" << statusCode;
            return;
        }

        const QJsonDocument document = QJsonDocument::fromJson(response);
        if (!document.isArray()) {
            qWarning() << "Event sync returned an invalid response";
            return;
        }

        const qint64 bookmarkBefore = lastEventId();
        int count = 0;

        for (const QJsonValue &value : document.array()) {
            const QJsonObject wrapper = value.toObject();
            const qint64 id = wrapper.value("id").toInteger();
            if (id <= 0) {
                continue;
            }

            processEvent(id, wrapper.value("body").toObject());
            rememberEventId(id);
            ++count;
        }

        // A full page means there may be more. Only ask again if the bookmark
        // actually moved, so a misbehaving server can't make us loop forever.
        if (count >= EventPageSize && lastEventId() > bookmarkBefore) {
            syncEvents();
        }
    });
}

/*
 * Runs every LiveKeepAliveMs while the live connection is up.
 *
 * If our previous ping was never answered, the connection is dead even though
 * Qt hasn't told us, so we drop it and the reconnect logic dials again.
 * Otherwise we send a new ping and wait for the server's reply.
 */
void ClientService::checkLiveConnection()
{
    if (awaitingPong) {
        qWarning() << "Live connection stopped answering; reconnecting";
        liveSocket.abort();

        // abort() may not emit disconnected, so schedule the retry here.
        // scheduleReconnect ignores the call if one is already scheduled.
        scheduleReconnect();
        return;
    }

    awaitingPong = true;
    liveSocket.ping();
}
/*
 * Uploads the signed-in user's public keys to the homeserver.
 * Only public keys, IDs, and signatures belong in keys; private keys stay local.
 * Reports the result through publicKeysPushed() or publicKeysPushFailed().
 */
void ClientService::pushPublicKeys(const QJsonObject &keys)
{
    if (authToken.isEmpty() || currentUsername.isEmpty()) {
        emit publicKeysPushFailed("Sign in before uploading keys");
        return;
    }

    if (keys.isEmpty()) {
        emit publicKeysPushFailed("No public keys to upload");
        return;
    }

    QNetworkRequest request(QUrl("http://127.0.0.1:8080/user/keys"));
    request.setTransferTimeout(RequestTimeoutMs);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["authToken"] = authToken;
    data["username"] = currentUsername;
    data["keys"] = keys;

    QByteArray jsonData = QJsonDocument(data).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = networkManager.post(request, jsonData);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        const int statusCode =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString response = QString::fromUtf8(reply->readAll());

        if (reply->error() == QNetworkReply::NoError
            && (statusCode == 200 || statusCode == 201 || statusCode == 204)) {
            emit publicKeysPushed();
        } else {
            emit publicKeysPushFailed(
                response.isEmpty() ? reply->errorString() : response);
        }

        reply->deleteLater();
    });
}

/*
 * Retrieves a recipient's public-key bundle from the homeserver.
 * Reports the bundle or an error through the retrieval signals.
 */
void ClientService::getPublicKeys(const QString &recipient)
{
    if (authToken.isEmpty() || currentUsername.isEmpty()) {
        emit publicKeysRetrievalFailed(recipient, "Sign in before retrieving keys");
        return;
    }

    if (recipient.trimmed().isEmpty()) {
        emit publicKeysRetrievalFailed(recipient, "Enter a recipient");
        return;
    }

    QNetworkRequest request(QUrl("http://127.0.0.1:8080/user/keys"));
    request.setTransferTimeout(RequestTimeoutMs);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

    QJsonObject data;
    data["username"] = currentUsername;
    data["authToken"] = authToken;
    data["recipient"] = recipient;

    const QByteArray jsonData =
        QJsonDocument(data).toJson(QJsonDocument::Compact);

    QNetworkReply *reply = networkManager.sendCustomRequest(
        request, QByteArrayLiteral("GET"), jsonData);

    connect(reply, &QNetworkReply::finished, this, [this, reply, recipient]() {
        const int statusCode =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray response = reply->readAll();

        if (reply->error() != QNetworkReply::NoError || statusCode != 200) {
            const QString message = QString::fromUtf8(response);
            emit publicKeysRetrievalFailed(
                recipient,
                message.isEmpty() ? reply->errorString() : message);
        } else {
            const QJsonDocument document = QJsonDocument::fromJson(response);

            if (!document.isObject()
                || !document.object().value("keys").isObject()) {
                emit publicKeysRetrievalFailed(
                    recipient, "Invalid public-key response");
            } else {
                emit publicKeysRetrieved(
                    recipient, document.object().value("keys").toObject());
            }
        }

        reply->deleteLater();
    });
}