---
title: "SmartLink Setup"
slug: "/smartlink-setup"
description: "SmartLink lets you operate your FlexRadio over the internet."
status: "Supported"
applies_to: ["FlexRadio"]
---

:::info[Status]

**Status:** Supported · **Applies to:** FlexRadio

:::

SmartLink lets you operate your FlexRadio over the internet. AetherSDR supports the full SmartLink sign-in and connection flow, including audio, panadapter and waterfall streaming.

Can't forward ports at the location (CGNAT, Starlink, cellular)? On a FLEX-8000 series or Aurora radio with firmware 4.2.18 or later, see [Tailscale Remote Access](./tailscale-remote-access.md). It needs no port forwarding and runs on Tailscale's free plan.

## Requirements

- A FlexRadio registered with SmartLink
- Port forwarding on the router at the radio's location (TCP 4994, UDP 4993), or UPnP

## Setup

At the location, using SmartSDR for Windows:

1. Open SmartSDR for Windows → **Settings** → **SmartLink Setup**.
2. Log in with your FlexRadio account.
3. Click **Register** to register the radio with SmartLink.
4. Under **Network Settings**, configure port forwarding:
   - **Forward TCP Port:** 4994 (external) → 4994 (internal)
   - **Forward UDP Port:** 4993 (external) → 4993 (internal)
   - Target: the radio's LAN IP address
5. Click **Test** — both indicators should be green.

## Connecting with SmartLink

<img src="/img/screens/connect-smartlink-card.png" width="912" alt="Connect to a radio SmartLink page with saved account selection, Add, Rename and Remove actions, sign-in fields and a remote radio list." />

*Saved SmartLink accounts and sign-in, before authentication.*

1. Open **File → Connect to Radio...** and select the location that will contain the remote radio.
2. Choose **Accounts…**. Use **Add** to name an account and enter its email address.
3. Enter that account's password and click **Sign In**.
4. Select a remote radio and click **Save selected radio to location**. Return with **Back to location**, select the radio and press **Connect**.

### Switching accounts

Each saved remote connection remembers its account. Pressing **Connect** selects that identity and looks up its current radio list. A saved credential lets the connection continue automatically. If sign-in is required, authenticate that account and retry **Connect**.

When a connection started from the SmartLink radio list fails, the desktop opens **Radio Disconnected** and retries. Choose **Disconnect** to stop retrying. Rejecting a certificate change, signing out, or switching accounts also stops the retry.

The account selector supports **Add**, **Rename** and **Remove**. Signing out or removing an account forgets only that account's credential. Connections that reference a removed account remain saved and explain that the account must be added again. Disconnect a live SmartLink radio before switching, signing out or removing an account. Local radios remain available independently of SmartLink authentication.

Account discovery uses one account at a time. Switching clears the previous account's list; an offline saved radio is not presented as a freshly discovered radio. A remote radio that is also on your local network is marked *also on your local network*; connect to it through **Nearby radios** for the faster path. Account labels and email addresses survive restart. Refresh tokens survive restart only in builds with a working platform keychain; other builds display a session-only notice.

On a slow or metered connection, tick **Use low bandwidth mode** under *Connection options for slower links* before connecting, and consider Opus audio compression — see [Low Bandwidth Connections](./low-bandwidth-connections.md).

## Headless startup

The experimental `aetherd` engine can make one explicitly selected SmartLink connection using an account already saved in this computer's operating-system keychain. Sign in through the desktop application first, then close its radio connection.

Run the daemon as the same operating-system user, with access to that user's unlocked keychain. On Windows, launch it from your signed-in desktop session. An SSH or service session may be unable to decrypt the saved credential even when it uses the same username; SmartLink startup then fails without connecting.

List the saved account identifiers without reading their credentials:

```sh
aetherd --list-smartlink-accounts
```

Select an account identifier from that output and the radio's serial number:

```sh
aetherd --allow-local-control --smartlink-account ACCOUNT_ID --smartlink-radio RADIO_SERIAL
```

Startup reserves the engine connection while authentication, discovery and connection are in progress. It connects only to that account's matching radio. A failed or disconnected headless session requires a new explicit startup; it does not automatically reconnect or disconnect other radio users. The existing control service can observe and control the connected receiver. SmartLink startup does not enable transmit grants or add a SmartLink route to the public discovery catalogue.

The daemon and desktop share certificate pins. The daemon requires writable settings and saves the certificate the first time it connects to a host. If it cannot save the pin, the peer supplies no certificate, or a saved pin changes, the headless connection fails. Review a changed certificate in the desktop application before retrying. Disconnecting a radio leaves the account signed in; signing out remains a separate action.

## Certificate pinning

AetherSDR pins each SmartLink radio's TLS certificate on first use, to protect you from a man-in-the-middle.

- AetherSDR stores the SHA-256 fingerprint on the first connection to each public host address. If the radio’s public address changes, the next connection creates a first-use pin for the new address.
- On later connections the certificate must match. If it does not, the connection **pauses before authentication** and a warning shows the expected and presented fingerprints with two choices:
  - **Accept new certificate** — only if you know the certificate changed (for example after a firmware update or a radio replacement);
  - **Reject and disconnect** ends the attempt and stops automatic reconnect. This is the default choice.
- Nothing is sent that would authenticate you until you accept, so an impostor never gets a working session.
- If AetherSDR cannot save settings (a read-only or unwritable store), it refuses the first SmartLink connection to a radio it has not pinned. Automatic reconnect stops after this refusal, and when a radio presents no certificate.

### Managing pins

**Settings → Radio Setup... → SmartLink → Pinned SmartLink Certificates** lists each pinned radio with its **Host**, **SHA-256 Fingerprint** and the date it was **Pinned**.

- **Forget Selected** removes one pin.
- **Forget All** clears every pin after confirmation. Each radio is pinned again, silently, on its next connection.

Forget a pin only when you have deliberately changed a radio's certificate.

## Reference

### Security

- Sign-in and broker discovery use certificate-validated HTTPS/TLS. The radio's command connection uses TLS with certificate pinning (above); audio, spectrum and other streaming data use a separate UDP connection.
- Your password is not stored. The SmartLink **refresh token** is saved in the operating system's keychain, so AetherSDR signs you in automatically on the next launch. Builds without keychain support keep it for the current session only. See [Settings and Backups](./settings-and-backups.md).
- Logs redact email addresses, tokens, IP addresses and serial numbers — see [Support and Logging](./support-and-logging.md).

### UDP session maintenance

AetherSDR registers the SmartLink UDP endpoint every 50 ms until it receives a packet with a complete Flex VITA-49 preamble, including compressed audio. It then sends a registration keepalive every five seconds for the rest of the connection to maintain the NAT mapping. Disconnecting stops these keepalives; reconnecting registers the new session. This happens automatically and needs no client-side setting.

### Limitations

- Port forwarding (or working UPnP) is required at the radio's location.
- Profile import/export (**Profiles → Import/Export Profiles...**) is disabled over SmartLink; use a direct LAN connection for it.
- [RADE Digital Voice](./rade-digital-voice.md) (RAD2) isn't offered over SmartLink; use a direct LAN connection or a VPN to the radio's network.

## Known issues

- **TUNE** may not work on a remote radio over SmartLink while AetherSDR is connected to Genius peripherals (Antenna Genius, PGXL, TGXL) ([#6001](https://github.com/aethersdr/AetherSDR/issues/6001)).
- On a remote link, receive audio can drop out briefly several times a minute when packets arrive out of order ([#6051](https://github.com/aethersdr/AetherSDR/issues/6051)).

## Troubleshooting

Before reporting a SmartLink problem, turn on the **SmartLink**, **Audio** and **VITA-49** log categories in **Help → Support & Diagnostics...**.

### The radio is not listed after you sign in

The radio is not registered with SmartLink, or its port test does not pass.

1. At the location, open SmartSDR for Windows → **Settings** → **SmartLink Setup**.
2. Check that the radio is registered, and click **Test**: both indicators should be green.

### The connection drops after about 10 seconds

Port forwarding at the location is probably not set up correctly.

1. Check that TCP 4994 and UDP 4993 are forwarded to the radio's LAN IP address.
2. Run the SmartLink **Test** in SmartSDR again.

### The radio is listed, but you cannot connect

TCP 4994 is probably not forwarded to the radio.

1. Check the TCP 4994 forward on the location's router.

### A certificate mismatch warning appears

The radio presented a different certificate from the one AetherSDR pinned. See [Certificate pinning](#certificate-pinning).

1. If you did not change anything at the location, choose **Reject and disconnect**.
2. If you know the certificate changed (for example after a firmware update or a radio replacement), choose **Accept new certificate**.

## See also

- [Tailscale Remote Access](./tailscale-remote-access.md)
- [Low Bandwidth Connections](./low-bandwidth-connections.md)
- [Manual Connection](./manual-connection.md)
- [Support and Logging](./support-and-logging.md)
- [FlexRadio](./flexradio.md)
