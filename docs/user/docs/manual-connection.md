---
title: "Manual Connection"
slug: "/manual-connection"
description: "Connect to a radio by its IP address when automatic discovery cannot reach it, such as across a VPN or a routed network."
---

Connect to a radio by its IP address when automatic discovery cannot reach it, such as across a VPN or a routed network.

Use **Connect by IP** for:

- A radio on a different VLAN or subnet
- A radio behind a VPN, including a FLEX-8000/Aurora on your tailnet (see [Tailscale Remote Access](./tailscale-remote-access.md))
- Remote access via a public IP with port forwarding (without SmartLink)
- A networked Icom, which is always reached this way (see [Networked Icom](./networked-icom.md))

## Setup

<img src="/img/screens/connect-by-ip-card.png" width="912" alt="Connect to a radio manual form with Connection name above the radio family, host and source path, and Save connection beside Connect by IP." />

*The saved manual connection form, with a documentation address typed in.*

1. Open **File → Connect to Radio...** and select the destination location.
2. Choose **+ Add radio by IP**.

The **Radio IP address** group starts with two rows:

| Row | What to enter |
|-----|---------------|
| **Radio type:** | The radio family to look for: **FlexRadio**, **Hermes-Lite 2**, **ANAN-G2**, **Icom (network)** or **RTL-SDR (network)**. Only this family is probed. |
| **Radio IP:** | The IP address or host name, for example `10.0.0.25` or `ic-705.local`. |

**RTL-SDR (network)** appears only in builds that include the RTL-SDR backend. It adds **Server port:** and **Sample rate:** rows and connects to an `rtl_tcp` server; see [RTL-SDR](./rtl-sdr.md#a-dongle-on-another-computer). Choosing **Hermes-Lite 2** adds a **UDP port:** row: leave it at 1024, the radio's own port, unless the radio is reached through a relay or a port forward on another port; the port is saved with the address. Choosing **Icom (network)** adds its connection rows. **ANAN-G2** shows a pointer to **Settings → Radio Setup... → Radio → ANAN Front End**, where its receive options are configured before connecting; see [Networked Icom](./networked-icom.md) and [ANAN-G2](./anan-g2.md). For every family's status, see [Supported Radios](./supported-radios.md).

## Using Connect by IP

If a saved IP connection fails during startup, this page retains its saved name and connection context. Choose **‹ Back to Locations** to return to that radio’s Location and select another path or radio. Editing the destination or choosing another connection cancels the startup attempt; a late probe result cannot reconnect the old destination.

Enter an optional **Connection name:** at the top of the form, then choose **Save connection**, beside **Connect by IP**, to save without connecting. **Edit connection**, under **Connection settings** on the selected radio, restores its host, radio family, source interface, Icom settings and low bandwidth preference for editing. Signing in to a saved Icom by IP keeps its connection name and tab in that Location. A different network user, control port or source path can have its own saved connection. A saved connection stays visible while offline. An address is a saved locator; it is not proof that the same physical radio is still there.


### Connecting to a FlexRadio

1. Set **Radio type:** to **FlexRadio**.
2. Enter the radio's IP address in **Radio IP:**.
3. Click **Connect by IP**. AetherSDR probes the radio on TCP 4992.
4. If the probe fails, the panel shows the reason. **Network Diagnostics**, beside the button, helps you check the path.

If your VPN creates more than one active network adapter, open **Advanced: choose the VPN source path** and pick the **Source path:**. Most users can leave this on Auto. The list matches the address you entered: an IPv6 radio address lists this PC's IPv6 addresses, and an IPv4 address or a host name lists its IPv4 addresses. If a host name turns out to have only IPv6 addresses, Connect uses the IPv6 address of the adapter you picked.

### Port forwarding (FlexRadio remote access)

For FlexRadio remote access without SmartLink, forward these ports on your router:
- **TCP 4992** → radio's LAN IP (command channel)
- **UDP 4991** → radio's LAN IP (VITA-49 audio/spectrum)

Then enter your public IP in **Radio IP:**.

For a networked Icom behind NAT, see the **Icom ports:** row on [Networked Icom](./networked-icom.md).

### Slower links

**Use low bandwidth mode** is under **Connection options for slower links**. **Enable adaptive frame-rate throttle** is under **Startup and connection preferences**. See [Low Bandwidth Connections](./low-bandwidth-connections.md).

### Auto-reconnect

If a FlexRadio connection drops unexpectedly, AetherSDR retries every five seconds. During a radio reboot, **Connection refused** can appear until the radio's command service is ready. The retries continue in the same running app. If an explicitly selected source interface is unavailable, AetherSDR keeps retrying that source instead of switching interfaces. Disconnecting deliberately stops these retries.

For **Icom (network)**, enter a host name such as `ic-705.local` to follow address changes. AetherSDR saves the name in lowercase and looks it up again on automatic reconnect and at startup. It uses the first IPv4 address, even when IPv6 appears first. RS-BA1 needs IPv4, so a name with only IPv6 addresses cannot connect.

If you previously connected to an Icom by host name, your first connection by name after updating starts with fresh per-radio settings. This happens once. Operating state, band stacks, CWX macros, transverters and display settings saved under the old IP address stay under that address. Connections entered by IP keep their settings.

Connect by IP remembers the radio type you chose and the addresses you have used. With **Connect to last radio on start up** checked, AetherSDR reconnects to the last radio on the next launch. If startup auto-connect gives up, the Connect to Radio window opens again.

## Reference

### Connect by IP compared with SmartLink

This comparison applies to FlexRadio. Other radio families do not use SmartLink.

| Feature | Connect by IP | SmartLink |
|---------|---------------|-----------|
| Authentication | None | FlexRadio account |
| Port forwarding | TCP 4992 + UDP 4991 | TCP 4994 + UDP 4993 |
| TLS encryption | No | Yes |
| NAT traversal | No (needs a static IP or port forward) | Built-in |
| FlexRadio account | Not required | Required (SmartSDR+) |

See [SmartLink Setup](./smartlink-setup.md).

## Troubleshooting

### The probe fails

AetherSDR could not reach the radio on TCP 4992. The panel shows the reason.

1. Check that **Radio type:** matches the radio; only that family is probed.
2. Click **Network Diagnostics** beside the button to check the path.
3. For access from outside your network, check that TCP 4992 and UDP 4991 are forwarded to the radio's LAN IP.

### The connection fails over a VPN with several network adapters

AetherSDR may be using the wrong adapter to reach the radio.

1. Open **Advanced: choose the VPN source path**.
2. Pick the VPN's adapter in **Source path:** and connect again.

### Audio works over a VPN, but the spectrum and waterfall stay empty

Spectrum and waterfall packets are larger than the tunnel allows, so they are dropped while the smaller audio packets get through.

1. Lower **Network MTU**; see [Low Bandwidth Connections](./low-bandwidth-connections.md).

## See also

- [Tailscale Remote Access](./tailscale-remote-access.md)
- [SmartLink Setup](./smartlink-setup.md)
- [Low Bandwidth Connections](./low-bandwidth-connections.md)
- [First Connection](./first-connection.md)
- [Supported Radios](./supported-radios.md)
