# SLA Buddy

[![Build and release](https://github.com/doctorspider42/sla-buddy/actions/workflows/release.yml/badge.svg)](https://github.com/doctorspider42/sla-buddy/actions/workflows/release.yml)

<img src="assets/sla-buddy-icon.png" alt="SLA Buddy" width="120">

Desktop app for automating SLA ticket handling. You draw a flow out of nodes,
point it at your mailbox, database, Slack and AI services, and then switch the
app into watch mode where it polls the triggers on its own and shows you every
run, every decision and every failure.

Written in C++17 with Dear ImGui (docking branch) + GLFW + imnodes. Windows is
the primary target; macOS and Linux build from the same sources.

## Screenshots

### Overview

![SLA health overview](docs/screenshots/overview.png)

### Workflow designer

![Visual workflow designer](docs/screenshots/workflows.png)

### Themes and updates

![Appearance and update settings](docs/screenshots/settings.png)

## Install a release

Open the [latest release](https://github.com/doctorspider42/sla-buddy/releases/latest)
and download the archive for your system. Every release also contains the raw
executable used by the built-in updater and `SHA256SUMS.txt`.

### Windows

1. Download `sla-buddy-windows-x64.zip`.
2. Extract the archive to a folder you can write to, for example
   `%LOCALAPPDATA%\Programs\SLA Buddy`.
3. Run `sla-buddy.exe`.

The release is not code-signed yet, so Windows SmartScreen may ask for
confirmation on the first launch.

### Linux

Download `sla-buddy-linux-x64.tar.gz`, then:

```bash
mkdir -p ~/.local/opt/sla-buddy
tar -xzf sla-buddy-linux-x64.tar.gz -C ~/.local/opt/sla-buddy
chmod +x ~/.local/opt/sla-buddy/sla-buddy
~/.local/opt/sla-buddy/sla-buddy
```

The release is built on Ubuntu 22.04. A desktop OpenGL/X11 or Wayland runtime
and `curl` must be available.

### macOS

Choose `sla-buddy-macos-arm64.tar.gz` for Apple Silicon or
`sla-buddy-macos-x64.tar.gz` for an Intel Mac:

```bash
mkdir -p "$HOME/Applications/SLA Buddy"
tar -xzf sla-buddy-macos-arm64.tar.gz -C "$HOME/Applications/SLA Buddy"
chmod +x "$HOME/Applications/SLA Buddy/sla-buddy"
"$HOME/Applications/SLA Buddy/sla-buddy"
```

The binary is currently unsigned. If macOS quarantines the downloaded archive,
approve it in **System Settings > Privacy & Security**, or remove quarantine
from that extracted folder with:

```bash
xattr -dr com.apple.quarantine "$HOME/Applications/SLA Buddy"
```

## The workspace

The sidebar keeps the four everyday areas visible: **Overview**, **Workflows**,
**Connections** and **Activity**. The selected project follows you between
them; starting or pausing monitoring is always the single primary action at the
bottom.

**Workflows** - projects, workflows, nodes. A project is the top-level
workspace for one client or contract and owns any number of workflows. Projects
can be started and paused independently, so several clients can run at the same
time while another project is being edited. The project picker stays visible
across the whole app. A workflow is a graph: triggers on the left, filters,
AI steps and actions to the right. Node problems ("no mailbox selected",
"nothing leads into this node") are shown on the node itself, so a flow tells
you whether it can run before you arm it.

**Overview** - the live stage. Its project scope supports one project, any
hand-picked combination, or all projects at once. Compact project cards show
which projects are running, paused, working or need attention and let each one
be started or paused without affecting the others. It opens with one verdict in letters you can
read from the other side of the room: *ALL GOOD*, *WORKING*, *NOT WATCHING*, an
amber *NOT CHECKING* when a trigger has gone quiet - silence is not the same as
health - or a pulsing red *SOMETHING IS BROKEN* with the newest failure spelled
out and a button that jumps straight to it. A problem raised by a trigger
disappears by itself once that trigger works again, so the red means "right
now", not "at some point tonight". Below that, every trigger shows what it
watches, a countdown
to the next check, what the last check found, and how many runs it started. Each
run gets a timeline: which filter passed, what the AI was asked, what it
answered, which branch was taken, what was actually sent. Failures raise a red
banner across the top and go out through the project's alert channel.

## Getting there without reading this file

- **First steps** - a strip under the page header lists what is still missing before
  anything can run (a mailbox, a service on every node, an alert channel, one
  test run, watching). Each step has a *Take me there* button, and the strip
  disappears on its own once the list is done.
- **Templates** - *More actions > New from template* drops in a working
  flow: answer SLA e-mail, answer SLA requests on Slack, or a daily report from
  the database. Nobody builds a graph from an empty canvas; you take one that
  runs and change the address in it. Template flows start disabled.
- **Undo** - `Ctrl+Z` undoes any edit, including a deleted node or flow, for as
  long as the app is open. Saving also keeps the last three versions of
  `config.json` next to it: *More actions > Restore a saved version*.
- **Personal themes** - *Settings* includes three presets plus a named custom
  theme with editable accent, background, panel and text colours. Interface
  scale, spacing density and corner rounding are saved with the workspace.
- **Updates** - the current version is shown next to the app name. By default
  SLA Buddy checks GitHub Releases at startup, but downloads and installation
  happen only after explicit clicks. Startup checks can be disabled in
  *Settings*. Every downloaded executable is verified against GitHub's SHA-256
  digest before installation.

## The example scenario

The app ships with this flow pre-built on first launch:

```
E-mail arrives → filter: sender → filter: subject → AI: process text
                                                          ↓
                                              AI: decide [3 outputs]
                    ┌─────────────────────────────┬───────────────────┐
              close the ticket                 fix it              mail me
                    ↓                             ↓                   ↓
             Close ticket                  AI: fix it (agent)   Send e-mail
                                            ↓ fixed  ↓ on error
                                        Slack        Send e-mail
```

## Nodes

**Triggers** - e-mail arrives (IMAP polling), Slack message arrives (channel
polling), schedule, SQL query returns rows, manual/test.

**Filters** - sender, subject, any field. Filters have two outputs (`match` /
`no match`), so the "didn't match" case can be wired somewhere instead of
vanishing.

**AI** - three node types:
- *AI: process text* - one prompt, the answer lands in a variable.
- *AI: decide* - you define the choices; the node grows one output pin per
  choice and the AI picks exactly one. A fallback choice can be set for when
  the model answers something off-script.
- *AI: fix it (agent)* - runs an agentic CLI (Claude Code / Copilot CLI) on a
  task in a working directory, optionally inside a fresh git worktree.

**Actions** - send e-mail, Slack message, SQL statement, HTTP request, shell
command, close ticket, note.

**Control** - set variable, wait, raise error.

### The Slack trigger

*Slack message arrives* polls one channel with `conversations.history` and
starts the flow for every new message. What it does on purpose:

- **It does not replay the backlog.** The first check only remembers where the
  channel is right now; messages written from then on start a flow.
- **Bots are ignored by default.** That switch is what stops a flow from
  answering its own posts. Turn it off and the node says so on the canvas.
- The channel may be `#name` or an id (`C0123...`). A name is resolved once and
  cached, so a check costs one API call.
- Thread replies are not seen - only messages posted in the channel itself.

Signing in asks for every scope this needs at once, so nothing has to be added
later. A bot pasted in by hand needs `channels:history` (and `groups:history`
for private channels) on top of `chat:write`. `users:read` is optional: without
it `{{slack.user_name}}` falls back to the user id.

The bot adds itself to a public channel the first time it posts to or reads one
(`conversations.join`, switched off with *Let the bot add itself to public
channels*). Private channels always need a real invitation - no permission lets
an app walk into one.

To answer in the same thread, put `{{slack.thread_ts}}` into the *Answer in
thread* field of a **Send Slack message** node.

Every node that can fail (all AI and action nodes) has an extra `on error`
output. Wire it and a failure becomes a handled branch; leave it unwired and the
run is marked failed, which triggers the alert.

### Variables

Text fields accept `{{variable}}` placeholders, filled in at run time. The
e-mail trigger provides `email.from`, `email.subject`, `email.body`,
`email.date`, `email.message_id`, ...; the Slack trigger provides `slack.text`,
`slack.user_name`, `slack.channel`, `slack.thread_ts`, `slack.permalink`, ...;
a SQL trigger provides `row.<column>`;
AI nodes write into the variable you name. The inspector lists what is available
at the selected node.

## Connections

| Service | How it talks | Needs |
| --- | --- | --- |
| E-mail | IMAP + SMTP via `curl` | host, user, app password |
| Slack | `chat.postMessage`, `conversations.history` over HTTPS | *Sign in to Slack*, or a bot token pasted by hand |
| SQL | the database's own CLI client | `sqlite3`, `psql`, `mysql` or `sqlcmd` on PATH |
| Claude CLI | `claude -p`, prompt on stdin | the `claude` command |
| Copilot CLI | `copilot -p "..."` | the `copilot` command |
| OpenAI API | `/chat/completions` over HTTPS | API key, any OpenAI-compatible base URL |

Each connection has a **Test this connection** button that reports a real
result ("IMAP ok - 3 unread in INBOX", "Slack rejected the call: not_in_channel
- invite the bot to the channel first"). It sits above the settings, because it
is the button that answers the only question that matters on that screen.

A mailbox starts with a **provider preset** - Gmail, Outlook / Microsoft 365,
iCloud, Yahoo - which fills in the hosts, the ports and the encryption and tells
you that an app password is needed rather than the account password. *Open the
app password page* takes you straight to the right page of your provider's
account settings, which is two levels deep under a name nobody remembers. The
preset never touches your address or your password. Everything the app can guess
for you lives under **Advanced settings**, which says how many of its fields you
have changed, so nothing hides silently.

### Signing in to Slack

A Slack connection has a **Sign in to Slack** button: it opens your browser, you
press *Allow*, and the bot token is filled in and tested for you. The
alternative - create an app on api.slack.com, tick the scopes, install it, copy
the token out of a web page, then invite the bot to the channel - is still there
for anyone who wants it, and the token field accepts a pasted `xoxb-` as before.

Slack sends the browser back to `http://localhost:53682/slack/callback`, where
SLA Buddy listens for those few seconds and nothing else. The listener is bound
to the loopback interface, so no other machine can reach it, and it is closed
again the moment the answer arrives. If the browser cannot get back for some
reason, the panel takes the address pasted out of the browser instead.

Wherever a channel is asked for - the trigger, the *Send Slack message* node,
the alert channel - **pick** lists what the workspace actually has, instead of
asking you to remember whether it was `#sla-alerts` or `#sla-alert`.

The button only appears in a build that carries a Slack app of its own:

```bash
cmake -S . -B build -DSLACK_CLIENT_ID=123.456 -DSLACK_CLIENT_SECRET=abc
```

Register that app once at api.slack.com, add
`http://localhost:53682/slack/callback` to its *Redirect URLs* and distribute
it. Without those two values the panel says so and asks for a pasted token; a
single workspace can also fill in its own client id and secret under *Advanced
settings* rather than rebuilding.

Secrets can be written as `env:MY_VARIABLE` to read them from the environment
instead of storing them in the config file. Signing in to Slack writes the token
it was handed into `config.json` like any other; replace it with
`env:SLACK_BOT_TOKEN` if it should live in the environment instead.

### Why curl and CLI clients

TLS, IMAP and SMTP are handled by the `curl` executable, and SQL by the database
vendor's own client. Both are present on Windows 10+, macOS and mainstream
Linux, which keeps the build free of per-platform TLS and driver dependencies -
and if a query works in your terminal, it works here.

## Git worktrees for the AI agent

The *AI: fix it* node has **Work in a git worktree** on by default. It keeps the
agent's edits away from your checkout:

- **Claude CLI** - the `-w` flag is passed through and the CLI manages the
  worktree itself. The flag is configurable on the connection.
- **any other CLI** - SLA Buddy runs `git worktree add -b sla-buddy/<label>-<id>`
  on the node's working directory and starts the agent in that directory.

The worktree and its branch are left in place after the run so you can review
the diff. Worktrees created by SLA Buddy live under the config directory.

## Safety

- **Dry run** (page header or Settings) runs everything - polling, filters, AI calls - but logs
  outbound actions instead of performing them. Timeline steps are marked
  `DRY RUN`.
- Starting the watch loop lists every node that reaches the outside world and
  asks for confirmation first.
- Alerts about repeated identical failures are rate-limited to one per five
  minutes per project.
- Flow execution is capped at 200 steps per run, so a cycle in the graph fails
  loudly instead of spinning.

## Build from source

Requires CMake 3.20+, a C++17 compiler and git. Dependencies (GLFW, Dear ImGui,
imnodes, nlohmann/json) are fetched automatically at configure time.

On Windows there is nothing to remember:

```bat
build.cmd
```

It configures on the first run and only compiles afterwards. `build.cmd run`
starts the app when it is done, `build.cmd debug` produces a build with a
console window that shows the log, and `build.cmd clean` throws the build
directory away first. If a compiler or CMake is missing it says which one and
where to get it, instead of failing with a wall of CMake output.

By hand, or on macOS and Linux:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build --output-on-failure -C Release
```

The binary is `build/sla-buddy` (`build/sla-buddy.exe` on Windows).

**Windows** - MSVC or MinGW. With MinGW the C++ runtime is linked statically, so
the executable runs without the MinGW DLLs. Release builds have no console
window; use a Debug build to see the log on stderr.

**Linux** - needs the X11/Wayland development packages GLFW builds against,
e.g. on Debian/Ubuntu:

```bash
sudo apt install build-essential cmake git ninja-build libgl1-mesa-dev xorg-dev \
  libwayland-dev libxkbcommon-dev wayland-protocols extra-cmake-modules
```

**macOS** - needs the Xcode command line tools. Cocoa, IOKit and OpenGL come
from the SDK.

## Releases, versions and changelog

`VERSION` contains the next baseline version. Every push to `main` runs
[Build and release](.github/workflows/release.yml):

1. choose the baseline version for the first release, or increment the patch
   number of the newest tag;
2. build and test Windows x64, Linux x64, macOS arm64 and macOS x64;
3. package archives and raw updater binaries;
4. publish `vMAJOR.MINOR.PATCH`, checksums and generated release notes.

To start a new minor or major series, change `VERSION` to a value higher than
the newest tag, for example `0.2.0` or `1.0.0`. Notable milestones are also
kept in [CHANGELOG.md](CHANGELOG.md).

## Configuration file

Everything is stored as JSON, editable by hand:

- Windows: `%APPDATA%\sla-buddy\config.json`
- macOS: `~/Library/Application Support/sla-buddy/config.json`
- Linux: `${XDG_CONFIG_HOME:-~/.config}/sla-buddy/config.json`

Next to it: `imgui.ini` (window layout), `config.json.1.bak` ... `.3.bak` (the
last three saved versions, offered under *More actions > Restore a saved
version*) and `runs.jsonl`, one line per finished run. *More actions > Open
configuration folder* opens the directory. Polling interval, run-history size,
behaviour and appearance are available under *Settings*; hand-edited JSON can
be picked up with *More actions > Reload from disk*.

## Notes and limits

- Finished runs are written to `runs.jsonl` and read back at startup, marked
  *earlier session*. Prompts, answers and mailbox bodies are **not** written to
  it - only the one-line summary of each step - so the file can be kept and read
  without leaking a customer's mail onto the disk. Runs still in progress when
  the app closes are never written.
- Handled e-mail UIDs are also tracked in memory. Leave *Mark as read after
  handling* on so a restart does not reprocess a mailbox.
- The Slack trigger's position in the channel is memory only too: after a
  restart it starts from "now" again, so messages written while the app was
  closed are not picked up.
- Closing the app while an AI agent is mid-run waits for that process to finish.
- HTML-only e-mail is converted to text by stripping tags - readable, not
  pretty.

## License

SLA Buddy is available under the [MIT License](LICENSE). Licenses and notices
for GLFW, Dear ImGui, imnodes and JSON for Modern C++ are collected in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
