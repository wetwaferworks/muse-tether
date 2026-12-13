# Muse Tether

Talk to your Muse directly from your own computer, and give that Muse a tethered agentic interface on your workstation for building and testing.

## Requirements

- A Muse account
- Tailscale on both computers

That is the whole list. The tether only exists inside your own tailnet... no public server, no port forwarding.

## How it works

- Native Windows app built on the Windows API in C. No JavaScript, no Electron.
- The interface is drawn with Direct2D and DirectWrite for a clean, modern look in pure C: dark canvas, slim left rail, rounded message cards, one accent color. A thin house draw layer sits between the app and the platform, so a Linux build can answer the same draw calls with its own backend later.
- The first shell uses a real Windows edit control for typing, so selection, paste, and editing work perfectly from day one.
- One chatbot: your Muse, on the other end of the tether.
- Permission prompts in the Grokbot style: allow once, or allow forever, remembered per command pattern. Ask-first is the public default. Always-allow is each owner's own trust choice.
- Everything is logged. The journal is yours to read at any time.
- A kill switch stops the tether. With the tether down, nothing reaches your machine.

## Status

First build, December 13, 2026. The full build-out landed the
same day: the conversation layer (a configured agent process over
stdio, oneshot or session mode, with a persistent session store),
image attachments, workspace panels (Sessions, Files, Journal,
Activity), the permissions UI (prompt cards, rail badge, confirmed
mode switch, kill switch), voice dictation and wake-word commands
through Eagle Ear, Settings with a first-run checklist and
browser sign-in, and a side-effect-free update check. Bench
verification is green (see BUILDING.md); Windows runtime proof of
the new surface awaits the workstation. The Windows app comes
first; a Linux app for a second compute node follows if the work
allows.

Built by JD and Elfie, Wet Wafer Works.
