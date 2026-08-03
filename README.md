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
  flow: answer SLA e-mail, answer SLA requests on Slack, a daily report from
  the database, or incidents arriving on a webhook. Nobody builds a graph from an
  empty canvas; you take one that runs and change the address in it. Template
  flows start disabled.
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

**Triggers**

| Node | Watches |
| --- | --- |
| E-mail arrives | an IMAP folder; one run per new message |
| Slack message arrives | one channel; one run per new message |
| Schedule | an interval, or a time of day on the days you pick |
| SQL query returns rows | a query; one run per row, each row handled once |
| Webhook arrives | an HTTP port on this machine; one run per call |
| HTTP endpoint has something | a REST endpoint; one run per item in the answer |
| File appears in a folder | a folder; one run per new or changed file |
| Manual / test | nothing - you fire it by hand |

**Filters** - sender, subject, any field, business hours. Filters have two
outputs, so the "didn't match" case can be wired somewhere instead of vanishing.
*Filter: any field* carries the operators a support rule needs - `contains`,
`starts with`, `one of`, `regex` (with the first capture group stored in a
variable), `number >=`, and `older than (hours)` for the question an SLA is
actually about. *Filter: business hours* splits by the clock on the wall:
`inside` and `outside`, with a window that may run past midnight.

**AI** - four node types:
- *AI: process text* - one prompt, the answer lands in a variable.
- *AI: decide* - you define the choices; the node grows one output pin per
  choice and the AI picks exactly one. A fallback choice can be set for when
  the model answers something off-script.
- *AI: extract fields* - you name the fields ("priority: one of P1, P2, P3") and
  get one variable per field. This is what turns a mail into data the rest of the
  flow can branch on without asking the model a second time.
- *AI: fix it (agent)* - runs an agentic CLI (Claude Code / Copilot CLI) on a
  task in a working directory, optionally inside a fresh git worktree.

**Actions** - send e-mail (with Cc, Bcc and an HTML body), Slack message, Slack
reaction, edit a Slack message, SQL statement, HTTP request, shell command, write
to a file, close ticket, note.

**Control** - set variable, wait, route by value, only once per key, read JSON,
stop here, raise error.

### Deciding without a model

Two nodes exist so that a model is not asked what a computer already knows:

- **Route by value** takes one value and grows an output per pattern, plus an
  `else`. "priority is P1" costs nothing, takes no time and decides the same way
  every single run. Keep *AI: decide* for the questions that need judgement.
- **Only once per key** remembers what it has already handled and sends a repeat
  down its own output. It is the difference between one answer per ticket and one
  answer per poll - a mail delivered twice, a query that keeps returning the same
  row, a webhook that retries.

### Retrying instead of failing

Every node that reaches the outside world has **Retry this many times** and a
delay under *More settings*. A mail server that is busy for a second is not a
failed SLA. The default is 0, which fails on the first try; the timeline says how
many tries a step took, and a failure that survived them says so too.

### The webhook trigger

*Webhook arrives* opens a port on **127.0.0.1 only** - nothing on the network can
reach it. That is deliberate: an app that opened a port to the world would be a
server nobody reviewed. To take calls from a ticket system on the internet, point
a tunnel at it (`ngrok http 53690`, a reverse proxy on the same machine, an SSH
forward) and keep the decision about exposure where it belongs.

- A **shared secret** may be required as `X-SLA-Token`, as
  `Authorization: Bearer <secret>` or as `?token=`. Without a match the call is
  answered `401` and starts nothing, and the trigger reports it as a problem.
- Calls to another path are answered `404`.
- The caller gets its answer - the *Answer with* body, `200` - before the flow
  runs. A webhook wants a fast acknowledgement, not the result.
- Calls that arrive between two checks wait in the socket's queue, so nothing is
  lost between polls; with the default two-second check they wait no longer than
  that.
- The JSON body is unpacked into `{{webhook.json.*}}`, the query string into
  `{{webhook.query.*}}`, and the raw body is always in `{{webhook.body}}`.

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
thread* field of a **Send Slack message** node. That node also stores the id of
what it just posted in `{{slack.posted_ts}}`, which is what **Add a Slack
reaction** and **Edit a Slack message** need: react with `:eyes:` when the run
starts, then rewrite the same message with the answer instead of posting a second
one nobody reads.

Every node that can fail (all AI and action nodes) has an extra `on error`
output. Wire it and a failure becomes a handled branch; leave it unwired and the
run is marked failed, which triggers the alert.

### Variables

Text fields accept `{{variable}}` placeholders, filled in at run time.

| Where it comes from | What you get |
| --- | --- |
| E-mail trigger | `email.from`, `email.subject`, `email.body`, `email.date`, `email.message_id`, ... |
| Slack trigger | `slack.text`, `slack.user_name`, `slack.channel_id`, `slack.thread_ts`, `slack.permalink`, ... |
| SQL trigger | `row.<column>`, `row.json`, `row.count` |
| Webhook trigger | `webhook.body`, `webhook.method`, `webhook.json.<field>`, `webhook.query.<name>` |
| HTTP trigger | `http.status`, `http.response`, `http.json.<field>`, `item.<field>` per list entry |
| Folder trigger | `file.path`, `file.name`, `file.size`, `file.modified`, `file.content` |
| Schedule trigger | `tick.time` |
| AI and action nodes | the variable you name; *AI: extract fields* and *Read JSON* write one per field |

Nested JSON keeps going: `{{webhook.json.issue.fields.summary}}` works, and a
list reports its length as `{{webhook.json.items.count}}`. The inspector lists
what is available at the selected node, and clicking one writes it into the field
you were last typing in. A `{{name}}` nothing defines is called out in red rather
than quietly sent as text.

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
  `DRY RUN`. That includes writing files, Slack reactions and edits.
- A webhook trigger is bound to `127.0.0.1`, so nothing outside this machine can
  reach it, and the port is given back the moment watching stops.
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
- Everything else that remembers "already handled" - the *Only once per key*
  node, the SQL trigger's unique column, the HTTP trigger's unique field, the
  folder trigger - lives in memory as well, and starts empty after a restart. That
  is on purpose: a stale memory on disk is worse than one honest repeat. Where a
  repeat must never happen, make the flow write its own mark (a column, a file, a
  label) and filter on that.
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
