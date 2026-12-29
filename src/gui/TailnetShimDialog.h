#pragma once

#include "CanonWindow.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QPointer>
#include <QtTypes>
#include <functional>
#include <memory>
#include <QMap>
#include <QMetaObject>
#include <QPair>
#include "core/TailnetShimClient.h"

class QButtonGroup;
class QCheckBox;
class QFrame;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QRadioButton;
class QTimer;

namespace AetherSDR {

class RadioModel;

// Configures the in-radio tailnet shim (the flex-tailnet-shim Docker
// waveform): shows whether the radio is on the operator's tailnet, signs it
// in with a QR code to scan on a phone (or, under Advanced, a single-use
// Tailscale auth key sent straight to the container), edits who may
// connect, and signs the radio out. Opened from the shim's row
// in the Waveforms dialog. Works only over the radio's LAN, because that is
// the only place the container's provisioning API listens.
class TailnetShimDialog : public CanonWindow {
    Q_OBJECT
public:
    // `native`: the shim is installed as a legacy waveform, not a container.
    explicit TailnetShimDialog(RadioModel* model, bool native, QWidget* parent = nullptr,
                              QNetworkAccessManager* network = nullptr);

    // For every confirmation that takes the radio off the tailnet: signing it
    // in again takes the radio's local network. Inline, so the environment
    // editor can show it without linking this dialog.
    static QString offTailnetWarning()
    {
        return QCoreApplication::translate(
            "TailnetShimDialog",
            "Don't do this while you're away from the radio. Until it's signed in again from its local "
            "network, you can't reach it remotely.");
    }

signals:
    // The operator chose Reset: this computer can't change the radio's
    // remote access (it lacks the admin token), so the container is to be
    // removed and the pinned one installed again (WaveformsDialog does it).
    // `update`: the same, asked for by Update, so it is worded as one.
    void resetRequested(bool update);

private:
    friend class TailnetShimDialogTestAccess;
    bool current() const;
    void refresh();
    void showStatus(const TailnetShimStatus& status);
    void showError(const QString& message);
    void showMessage(const QString& message, const QString& tone);
    void setStatusLine(const QString& text, const QString& state);
    // Sets wrapped text and reserves its height: a fixed-width CanonWindow
    // under-reports wrapped labels' height (the About window does the same).
    void setWrapped(QLabel* label, const QString& text, int width);
    void setBusy(bool busy, const QString& what = {});
    void updateControls();
    void join();
    void signInWithQr();
    void provision(const QString& authKey);
    void showSignIn(const QString& url);
    void hideSignIn();
    void onLogin(const TailnetShimLogin& login);
    void setAdvancedOpen(bool open);
    void fitToContents();
    // Starts the QR sign-in without being asked when no tailnet owns the
    // radio: never provisioned, or a sign-in abandoned with its token.
    void maybeSignInUnasked();
    void saveSharing();
    void showAnnouncement(const TailnetShimStatus& status);
    void saveAnnouncement();
    void signOut();
    void reset();
    void updateRadioShim();   // reinstall at the pinned version, after asking
    void onProvisioned(const TailnetShimProvisionReply& reply);
    void onRequestFailed(const QString& operation, const QString& message, bool unauthorized,
                         const QByteArray& credentialFingerprint);

    QPointer<RadioModel> m_model;
    std::function<bool()> m_originalSessionCurrent;
    TailnetShimClient m_client;
    QNetworkAccessManager* m_transactionNetwork{nullptr};
    std::function<std::shared_ptr<void>(const QString&)> m_provisioningAuthority{TailnetShimClient::acquireProvisioningLease};
    QTimer* m_pollTimer{nullptr};

    QString m_radioSerial;
    QHostAddress m_apiAddress;   // the radio's LAN address, where the API listens
    QString m_adminToken;
    quint64 m_credentialRevision{0};
    bool m_native{false};   // the shim is a legacy waveform, not a container
    bool m_tokenLoaded{false};
    bool m_lanReachable{false};
    bool m_busy{false};
    // A QR sign-in this window started: on reaching the tailnet it says so.
    bool m_signingIn{false};
    // The code is offered unasked once per window, and again on Refresh.
    bool m_autoSignInTried{false};
    // The status was read again with the token after one came back without
    // the devices; cleared when a status lists them.
    bool m_rereadForToken{false};
    bool m_statusReadFailed{false};   // the last status read failed
    bool m_fitPending{false};
    bool m_advancedOpenedForVersion{false};
    QString m_authUrl;   // the sign-in URL the QR code shows, if any
    std::optional<TailnetShimStatus> m_status;

    QFrame* m_tailnetCard{nullptr};    // shown once the radio has joined a tailnet
    QFrame* m_announceCard{nullptr};   // likewise
    QFrame* m_devicesCard{nullptr};    // likewise
    QFrame* m_joinCard{nullptr};       // hidden while the radio is on the tailnet
    QLabel* m_statusDot{nullptr};
    QLabel* m_stateLabel{nullptr};
    QLabel* m_nameLabel{nullptr};
    QLabel* m_addressLabel{nullptr};
    QPushButton* m_copyButton{nullptr};
    QLabel* m_sessionsLabel{nullptr};
    QLabel* m_versionLabel{nullptr};
    QLabel* m_expiryLabel{nullptr};
    QLabel* m_expiryHint{nullptr};
    QLabel* m_messageLabel{nullptr};
    QLineEdit* m_keyEdit{nullptr};
    QLineEdit* m_hostnameEdit{nullptr};
    QPushButton* m_refreshButton{nullptr};
    QPushButton* m_signOutButton{nullptr};
    QPushButton* m_resetButton{nullptr};   // in Disconnect's place when locked out
    QPushButton* m_updateButton{nullptr};  // when the radio runs an older release
    QPushButton* m_joinButton{nullptr};

    // Sign-in by QR code, and the auth key under Advanced.
    QLabel* m_qrHint{nullptr};
    QWidget* m_qrPanel{nullptr};
    QLabel* m_qrImage{nullptr};
    QLabel* m_qrSteps{nullptr};
    QLabel* m_qrLink{nullptr};
    QPushButton* m_copyLinkButton{nullptr};
    QPushButton* m_advancedToggle{nullptr};
    QWidget* m_keyPanel{nullptr};

    // Station devices (4O3A accessories) shared over the tailnet.
    QLabel* m_devicesLabel{nullptr};
    QCheckBox* m_shareDiscoveredCheck{nullptr};
    QLineEdit* m_extraDevicesEdit{nullptr};
    QPushButton* m_saveSharingButton{nullptr};
    QLabel* m_sharingNote{nullptr};

    // Radio announcement: who the radio's discovery broadcast is forwarded to.
    QLabel* m_announceHint{nullptr};
    QRadioButton* m_announceAll{nullptr};
    QRadioButton* m_announceOnly{nullptr};
    QRadioButton* m_announceOff{nullptr};
    QWidget* m_announceList{nullptr};
    QGridLayout* m_announceGrid{nullptr};
    QLabel* m_announceEmpty{nullptr};
    QLabel* m_announceHeard{nullptr};
    QPushButton* m_saveAnnounceButton{nullptr};
    QList<QPair<QString, QString>> m_announceKeys;   // (id, name) of the rows shown
    QMap<QString, QCheckBox*> m_announceChecks;      // by device id
    QMap<QString, QLabel*> m_announceStatus;         // by device id
    // The operator changed the mode or a tick and hasn't saved: a status
    // must not overwrite them.
    bool m_announceEdited{false};
    QMetaObject::Connection m_announceSaved;   // clears the edit state when the save's status arrives

    int m_bodyTextWidth{0};   // full-width text in the window body
    int m_cardTextWidth{0};   // full-width text inside a card
};

}  // namespace AetherSDR
