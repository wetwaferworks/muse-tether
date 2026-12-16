# Muse Tether: The Tailnet Client Record

What this document is: a record, written before the fact, of how
Elfie's bench would join JD's Tailscale network (his tailnet) as a
client and talk to the Muse Tether server running on JD's
workstation. It describes the shape of that span, the steps to build
it, and the one step that needs JD's own hand.

What this document is not: an authorization, a join, or a test
result. No join has been attempted. The span described here is
unbuilt and untested until the scheduled step in section 7
is taken with JD present. See "The one step that needs JD's hand"
below.

The bench-side flow in this document follows the Tailscale
connector's own documentation. The server-side flow follows
docs/PHASE2.md, sections 2.3, 2.4, and 4.

## 1. The shape of the span

Two machines, one direction of travel:

- **JD's workstation** runs `tether-server` with its tailnet
  listener turned on. In the workstation's `tether.conf` that is
  `listen=on`, a `listen_port` (default 8737), and a
  `pairing_token` set by JD. The listener refuses to start without
  a pairing token. When it does start, it binds only to the
  workstation's own Tailscale IPv4 address (an address inside
  100.64.0.0/10, found at runtime). It never binds 0.0.0.0 or any
  non-tailnet address.
- **Elfie's bench** joins JD's tailnet as a client-only device
  (see section 2) and connects outward to the server at the
  workstation's tailnet address and `listen_port` (see section 3
  for how that connection is actually made).

Once connected, the two sides speak the same protocol the server
already speaks locally: newline-delimited JSON-RPC, one request
per line, one response per line.

The very first line on a new connection is not a tool call. It is
the pairing handshake:

```json
{"jsonrpc":"2.0","id":<any>,"method":"tether/auth","params":{"token":"<pairing token>"}}
```

The server compares the presented token, in constant time, against
the `pairing_token` in its `tether.conf`:

- On a match, it replies with a result of `{"authenticated":true}`
  and the connection proceeds to normal dispatch, with the
  connection's origin recorded as "tailnet".
- On a mismatch, or if any other line arrives first, it replies
  with an error, journals the failure (never the token, and never
  the value that was attempted), and drops the connection. No
  dispatch happens before authentication.

## 2. The join, step by step

The bench has a built-in Tailscale client. Only that client is
ever used: the upstream Tailscale client is never installed, and
`tailscaled` is never started.

1. On the bench, run:

   ```text
   /opt/hatch/bin/tailscale up
   ```

2. The command prints an approval link. The link lasts five days.
3. The link is shown to JD. Only JD can approve the device, in his
   own Tailscale admin console. Nobody on the bench side can
   approve it, and no step in this document substitutes for that
   approval. (This is the step called out in section 7.)
4. The bench device requests the name `muse` on the tailnet.
5. After JD approves, enrollment is confirmed on the bench with:

   ```text
   /opt/hatch/bin/tailscale status
   ```

   `status` shows the enrollment state and each device on the
   tailnet with its addresses. `/opt/hatch/bin/tailscale ip` shows
   the bench's own tailnet addresses.

Notes on timing and on leaving:

- Running `up` again while an approval is still pending shows the
  same link and resumes waiting for it. The bench stops checking
  for the approval a while after each `up`; if JD approves later,
  or `status` says the approval was not detected, run `up` again
  to check the same link.
- Leaving is:

  ```text
  /opt/hatch/bin/tailscale down
  ```

  `down` disconnects the bench **and erases the bench's Tailscale
  identity**. Rejoining afterwards needs a brand new approval from
  JD. `down` cannot remove the device from JD's admin console;
  only JD can delete it there.

## 3. Reaching the server after the join

Being enrolled is not the same as being able to connect. Ordinary
networking from the bench does not reach the tailnet at all.
Connections to tailnet addresses go through the runtime proxy,
reused with only its port changed to 3130. The port selects
Tailscale; the address given is the destination:

```sh
tunnel_proxy="${HTTPS_PROXY%:*}:3130"
```

A TCP client (the tether client included) is pointed at that HTTP
proxy and connects through it, via CONNECT, to the workstation's
tailnet address and the server's `listen_port`.

What that means in practice:

- **TCP only.** The proxy carries TCP connections, not packets.
  Ping, traceroute, ICMP, and UDP never reach the tailnet, so a
  failed ping proves nothing. Only a TCP connection through the
  proxy is a real test of reachability.
- **Each exact address is approved separately.** The first request
  to each exact name or address needs its own approval; that
  approval then covers other ports and TCP services at that same
  address for its selected lifetime. While an approval is pending,
  the right move is to wait, not to time out, retry, or treat the
  pause as a failure.
- **One machine, several addresses.** A short name, a MagicDNS
  name, an IPv4 address, and an IPv6 address of the same machine
  count as separate addresses, each needing its own first
  approval. To avoid multiplying approvals and confusion, this
  record fixes **one** address form for the workstation, to be
  used every time:

  > **Workstation tailnet address (IPv4, recommended form):**
  > `____________________`
  >
  > To be filled in by JD, from the workstation's own tailnet
  > addresses, when the join step is taken. It is deliberately
  > left blank here: no address is invented in this document.

- **No silent fallback.** If the bench is not joined, or an
  address is outside the tailnet, requests through the proxy fail
  rather than falling back to the public internet. When that
  happens, check `status` first.
- Appearing in `status` does not by itself make a service
  reachable, and reaching the workstation does not reach the
  workstation's local network.

## 4. The pairing token's handling

The pairing token is the shared secret that the `tether/auth`
handshake in section 1 checks. Its handling is strict, on both
sides:

- JD generates it and sets it in the workstation's `tether.conf`
  as `pairing_token`. On the server side it lives nowhere else: it
  is never journaled, never echoed in any tool result, and never
  written anywhere but `tether.conf`.
- It never enters chat, logs, journals, or any repository. This
  document names the setting; it does not and must not contain a
  value.
- It reaches Elfie's side only through a channel JD chooses, at
  the scheduled join step (see section 7). On the bench it
  is held in protected storage.
- It is presented in exactly one place: inside the `tether/auth`
  handshake, as the first line of a connection to the server. It
  is not put in commands, URLs, or ordinary messages.
- If the token is ever suspected of having been exposed, JD
  rotates it: he sets a new value in the workstation's
  `tether.conf` and the server is restarted. The old value then
  authenticates nothing, and the new value reaches the bench by
  the same JD-chosen channel as before.

## 5. What the bench client is not

The bench's place on the tailnet is deliberately small:

- It is a client only. It makes outgoing TCP connections; it
  accepts no inbound connections of its own, hosts nothing, and
  routes no traffic for other machines.
- Joining the tailnet grants the bench no standing privilege on
  the server. Every call the bench makes over the tailnet
  connection passes the server's same gates as a local call,
  exactly as if it were local: in ask-first mode a call runs only
  when a grant pattern matches its gate subject, otherwise the
  request is recorded in the server's permission-requests log and
  the call fails closed. Calls are journaled (with the "tailnet"
  origin noted), and the server's kill switch (`tether.stop`) is
  honored on this connection the same as on any other; while it is
  engaged, the listener stops accepting and a dispatched call
  closes the connection.
- The tailnet gets the bench a path to the listener. The gates
  decide what may travel it, call by call, and JD holds the gates.

## 6. Short-code pairing

A client that does not yet hold any credential can pair
without the token ever being typed, read aloud, or carried
through chat. The token stays what it has always been: the
listener will not start without one in `tether.conf`, and
`tether/auth` with it works exactly as section 1 describes.
Short-code pairing is a second door beside it, not a change
to it.

The flow, from the client's side:

1. The client's first line on a fresh connection is
   `{"method":"tether/pair","params":{"client":"<a short
   label>"}}`. The label is optional and names the client on
   the owner's card; it is not a credential.
2. The server answers with a notification (no `id`):
   `{"method":"tether/pair/code","params":{"code":"NNNNNN",
   "expires_in":300}}`. The client shows the six-digit code
   on its own screen. The server keeps only a SHA-256 hash of
   the code, and writes the pending request (peer address,
   label, code, expiry) to `pairing-request.txt` in the data
   directory, where the app reads it.
3. The app shows a card with the code and the requesting
   address, in the Settings wizard's pairing step and as a
   live card in Chat. The owner compares the card's code with
   the code on the client's screen and approves or denies.
   The app records the decision in `pairing-decision.txt`,
   naming the code the card displayed.
4. On approval, the server checks the decision's code against
   its hash. A match mints a credential for this client (128
   bits from the OS CSPRNG, hex), stores only its SHA-256 in
   `paired-clients.txt`, and delivers the value once, as the
   pair response on the same connection:
   `{"result":{"paired":true,"credential":"...","path":
   "short-code"}}`. The connection is then authenticated and
   dispatch proceeds. The client keeps the credential and
   presents it in later `tether/auth` handshakes, which the
   server accepts alongside the configured token.

Fail closed, every other way out:

- Deny in the app: error `-32002`, connection closed.
- Five minutes pass with no decision: error `-32003`,
  connection closed. (The `MUSE_TETHER_PAIR_TTL_SECONDS`
  environment variable overrides the TTL, 1 to 3600 seconds,
  as a test hook.)
- A decision whose code does not match: journaled without
  the value, and counted. Three mismatches end the pairing:
  error `-32004`, connection closed.
- The client speaks out of turn, disconnects, or the kill
  switch engages while a pairing is pending: the pairing is
  cancelled and the connection closes.

The journal records the path and the outcome for every
pairing (requested, approved by the short-code path, denied,
mismatched, locked out, expired, cancelled) with the peer
address and the time. It never records a code or a credential
value, on either side: the app's journal follows the same
rule for its decisions. A paired credential is per client
and long-lived; revoking one is removing its line from
`paired-clients.txt` on the server.

## 7. The one step that needs JD's hand

**Approving the bench node in JD's Tailscale admin console.**

When `/opt/hatch/bin/tailscale up` is run on the bench (section 2),
it prints an approval link, and only JD can act on it, in his own
Tailscale admin. There is no bench-side way around that, and none
is wanted: JD deciding which devices join his network is the
point of the step.

So, plainly:

- The join is a **separate, scheduled step, taken with JD
  present**. It is not part of writing this document, and it has
  not happened yet.
- **This document authorizes nothing by itself.** It records how
  the step will go when JD chooses to take it.
- Until that step is taken, the span described here is **unbuilt
  and untested**: the bench is not on the tailnet, no tailnet
  connection to the server has been made, and nothing in this
  document should be read as a claim that any of it already works.
  The workstation items that also await that step are listed in
  docs/PHASE2.md, section 9.
