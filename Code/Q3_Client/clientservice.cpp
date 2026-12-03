#include <QNetworkReply>
#include <QDebug>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include "clientservice.h"
#include <QNetworkRequest> // describes one HTTP request
#include <QUrl>
#include <QDateTime>

static constexpr int RequestTimeoutMs = 15000;
#include "otherclientpublickeys.h"

ClientService::ClientService(QObject *parent)
    : QObject{parent}
{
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
    Q3Crypto::AES_256Result result = Q3Crypto::encryptWithAES_256_GCM(this->handshakeKeys[recipient], std::vector<uint8_t>(message.toStdString().begin(), message.toStdString().end()), std::vector<uint8_t>());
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

                if (wrapper.contains("id"))
                    event["id"] = wrapper.value("id");

                if(event.value("eventType").toString() == "start_chat")
                {
                    Q3Crypto::SecretData<32> SK = this->keys->getSKFromInitialMessage(Q3Crypto::initialMessageFromJson(event.value("data").toObject()));
                    this->handshakeKeys[event.value("sender").toString()]= std::move(SK);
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