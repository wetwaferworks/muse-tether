# Phase 3: the first chat through the window

The checklist for the first live session between the Tether app
on JD's workstation and the chat endpoint on Elfie's bench. The
design is docs/CHAT-SPAN.md; this is the run sheet. Read the
honesty notes at the end before the session, not after.

## Before the session (bench side, Elfie)

1. The bench joins JD's tailnet as the device named `muse`.
   The bench is client-only: it makes outgoing connections and
   accepts none. The node approval in the Tailscale admin
   console is JD's step, done with him present.
2. The bridge is configured in its bench home
   (`~/.config/muse-tether-bridge/bridge.conf` or
   `$MUSE_TETHER_BRIDGE_HOME`): `endpoint_id` names the bench,
   `server_host` / `server_port` point at the workstation's
   tailnet address and listener port, `chat_host` /
   `chat_port` point at the workstation's tailnet address and
   the chat port (8738 unless changed), `proxy` names the bench
   runtime proxy, and `chat_token` holds the chat pairing token
   JD generated in the app (step 4 below), carried over by the
   channel JD chose. The token never travels in chat, mail, or
   this repository.
3. The driver seat for the first session is the scripted test
   double (the repo's `tests/driver_double.c`, built as
   `build/driver_double`; the bridge config's `driver_command`
   points at it with `--mode tool` for the gated-call proof, or
   `--mode plain` for a plain reply). Its replies are labeled
   TEST DATA. A production driver is a separate operations step
   (see the honesty notes).

## JD's side (the workstation)

4. Pull the current main and build (`build.bat` or CMake), or
   take the binaries from the bench. The build produces three
   executables now: `tether-server.exe`, `tether-chatd.exe`,
   and `muse-tether-app.exe`. chatd must sit beside the app
   (or be named by the `remote_chatd_command` setting).
5. Start the app. In Settings, the Agent section keeps working
   exactly as before for local mode. In the Remote section:
   - Transport: Remote endpoint.
   - Remote target: the endpoint name the bench configured
     (the bridge's `endpoint_id`).
   - "This machine's tailnet address": the address Tailscale
     reports for THIS workstation (the app does not look it up;
     the bridge dials it, and chatd binds it).
   - Port: 8738 unless the bench side agreed otherwise.
   - Chat pairing token: press Generate. The value is shown
     ONCE. Carry it to the bench by a channel you choose and
     put it in the bridge config as `chat_token` (bench step 2).
     Replacing it later is the same section's Replace field.
     The token is never written to the app config or journal.
6. The first-run checklist (shown when remote is selected)
   reports the token's presence, chatd's presence, and the
   host address's format. All three are reports, never blocks.

## The session itself

7. Switch to the Chat view. On startup with the remote
   transport selected, the app starts chatd and renders a
   status card. The healthy sequence is: a connecting card,
   then the ready card naming the endpoint, the driver
   mode/class, and the tool count ("Remote session ready:
   endpoint 'bench', driver oneshot/btp, tools up (25).").
   Anything else is one of the eight honest statuses from the
   design (not configured, rendezvous down, connecting,
   unreachable, auth refused, endpoint connected with no
   driver, tools down). An unreached endpoint is a status
   card, never a simulated reply.
8. The first message: send any plain text. With the double in
   the seat you get its labeled TEST DATA reply, streamed into
   the reply card as it arrives; Stop works mid-turn.
9. The first gated tool call from inside the chat: with the
   double in `--mode tool`, send a message and watch the turn:
   the chat shows a `tool: machine_status` activity line; on
   the workstation's server (ask-first), the call passes the
   same permission gate as any other client's, and the
   decision is journaled with origin `tailnet`; the result
   returns into the chat as a tool-result activity line and
   the reply quotes its first line. That round trip is the
   whole span working: window, chatd, bridge, driver, MCP
   client, JD's gates, and back.
10. Send a screenshot request the same way when a driver that
    calls `capture_screen` is seated: the image arrives in the
    conversation as a tool-result image card and is stored
    beside the session.

## Honesty notes (design section 8, applied to this session)

- The endpoint is the bridge on Elfie's bench plus the driver
  process it spawns per the bridge config. It is not Elfie's
  main chat: it carries the bench's seed files, the bridge's
  own conversation journal, and whatever the driver itself
  keeps, and none of the main chat's live context beyond what
  is explicitly seeded.
- Until a production driver is configured, the seat holds a
  scripted test double whose replies are labeled test data.
  The wire, the gates, and the tool path are real; the
  conversation partner is not yet.
- If the tools leg is down, the chat continues tool-less and
  the status says so; a tool call is never answered with a
  fabricated or cached result.
