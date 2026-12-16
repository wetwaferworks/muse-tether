# Integration note: the task system

Status: landed on `crew/task-system` for JD's ruling. Nothing
here changes the permission model, the journal discipline, or
the chat-span doctrine; the task system is built out of the
parts those documents already define.

## What it is

A brief in plain words becomes a task with a short code
(`T-0001`). The brief, every follow-up, the answer, and any
files are saved together under that code, and follow-ups
attach to the same code for the life of the task. Agents use
it over the existing MCP surface; the app shows it in a Tasks
view. The shape is Muse4AI-inspired; the mechanics are this
repo's own (a journal-folded file store, the server's gates,
the chat-span driver contract).

## The five tools (server/tasks.c, spliced into tools/list)

| tool | gate subject | notes |
|---|---|---|
| task_create | `task_create`, or `task_dispatch <label>` when a driver label is given | returns the code; the dispatch gate is checked before anything is created, so a refused dispatch leaves no task |
| task_list | read-only, ungated (read_journal's precedent) | optional `state` filter |
| task_get | read-only, ungated | the thread plus the attachment list; journaled as fact + size because the thread is payload text |
| task_reply | `task_reply <code>` | follow-up by default; `kind: "answer"` records an answer; an optional attachment rides along |
| task_close | `task_close <code>` | a closed task takes no further events and stays readable |

States: open, working, answered, closed. One transition
table (`tether_tasks_transition`) decides every change;
writers never set state directly.

## Storage (the server data directory)

```
<data dir>/
  task-counter.txt        the allocation counter (one integer)
  tasks/
    T-0001/
      task.jsonl          one JSON event per line, UTC ts first:
                          created / message / state / attachment / note
      attachments/        files saved with the task, under
                          sanitized names (basename, [A-Za-z0-9._-])
```

State is folded from the event log on every read; nothing is
cached in memory, so persistence across restarts is by
construction. Code allocation takes the larger of the counter
file and the highest code on disk, plus one, so codes are
never reused even if the counter file is lost. Limits: an
attachment is at most 512 KiB of text per call; a recorded
driver answer is capped at 256 KiB (the cap lands as a note
on the task when it bites).

## Driver dispatch

`task_driver.<label>=<command line>` in tether.conf (parsed
in server/core.c beside `build.<name>`) names a driver. A
task_create carrying that label delivers the brief oneshot,
with the semantics app/agent.h already defines: the brief on
stdin, the driver's stdout is the answer, completion at exit.
Exit 0 appends the answer and moves the task to answered.
Spawn failure, timeout (120 seconds), or a nonzero exit
appends a note saying exactly what happened and returns the
task to open; the create call itself returns an error result
naming the code. An unconfigured label creates a plain work
item and says so. No driver configured anywhere: tasks are
plain tracked work items. Nothing is ever simulated.

The kill switch is honored at dispatch time: while
`tether.stop` exists in the data directory, dispatch is
skipped, a note lands on the task, and the task stays open.

## The app surface

Rail view 8, "Tasks" (Ctrl+8; appended in main.c's view
list, settings.h's MT_VIEW_TASKS, keys' VIEW_TASKS action,
and the normative shortcut table, each following the Browser
view's appendage precedent). panels.c's PANELS_VIEW_TASKS
shows the code list with states on the left and the selected
task's folded thread on the right. Reply is the one write
affordance: it arms the window's input box (the shell_exec
arming pattern), and Enter sends the text through
`tether_call("task_reply", ...)`, so the server's permission
gates apply to the app exactly as to any other caller. The
result card lands in Chat like every tool result, and the
result's arrival refreshes the panels. A closed task shows
its closed state and offers no Reply.

## Documented gaps

- Session-mode drivers are not dispatched by the server. A
  task is a oneshot by construction (brief in, answer out);
  a long-lived conversational driver stays the bridge's job
  under docs/CHAT-SPAN.md, and a task can name such a flow
  only as a plain work item.
- The `{prompt}` argv carriage from agent.h is not carried
  into the server dispatcher: the brief travels on stdin
  only, so a driver that takes its brief only as an argument
  cannot be a task driver.
- Follow-up replies do not re-dispatch. Dispatch happens at
  create; a task_reply is recorded on the thread for whoever
  reads it (a person, or an agent polling task_get). Wiring
  follow-ups back into a driver is a deliberate next step,
  not an oversight: it needs its own gate subject and its
  own ruling.
- Attachments are text carried in the call (512 KiB cap). A
  driver that produces files has nowhere to put them yet;
  files arrive through task_reply's attachment arguments.
- The Windows driver process path (CreateProcess + pipes)
  is cross-compiled by the build check but cannot execute on
  the Linux bench; its live proof awaits the workstation,
  the same standing caveat as the console driver layer.
