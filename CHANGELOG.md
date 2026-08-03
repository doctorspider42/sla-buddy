# Changelog

Every push to `main` creates a numbered GitHub release. Detailed notes for each
version are generated from the commits and pull requests since the previous
release.

## [Unreleased]

Eleven new nodes and a round of work on the ones that were already there.

- new triggers: **webhook** (an HTTP port on this machine, secret-protected,
  answering the caller before the flow runs), **HTTP endpoint** (polls a REST
  endpoint, one run per item in the answer) and **folder** (one run per new or
  changed file);
- **Schedule** can fire at a time of day on the days you choose, not only every
  N seconds - and the health check knows that a Monday-only schedule is not
  broken on Wednesday;
- new control nodes: **Route by value** (branching without a model), **Only once
  per key** (no second answer to the same ticket), **Read JSON** and **Stop
  here** (end a branch without raising an alert);
- new **AI: extract fields**, which turns free text into one variable per named
  field;
- new actions: **Add a Slack reaction**, **Edit a Slack message** and **Write to
  a file**; *Send Slack message* now stores the id of what it posted;
- **retries** on every node that talks to the outside world, with the number of
  tries shown in the timeline;
- *Send e-mail* gained Cc, Bcc, several recipients and an HTML body; *HTTP
  request* gained accepted status codes and a certificate switch;
- *Filter: any field* gained `starts with`, `ends with`, `one of`, `none of`,
  `number >=`, `number <=`, `number ==`, `older than (hours)`, `newer than
  (hours)`, a case-sensitivity switch and a regex capture into a variable; a new
  **Filter: business hours** splits a flow by the clock;
- the SQL trigger can handle each value of a unique column once instead of
  restarting the same row on every check;
- the node inspector folds rarely-needed fields under *More settings*;
- fixed the handled-mail memory, which threw away the lowest UID instead of the
  oldest one when it filled up.

## [0.1.1] - 2026-07-30

- fixed the hidden Windows helper so an installed update reliably restarts the
  application after replacing its executable.

## [0.1.0] - 2026-07-30

Initial public release:

- visual workflow designer with templates and validation;
- SLA monitoring dashboard, run timelines and project alerts;
- e-mail, Slack, SQL and AI integrations;
- custom themes and compact/comfortable interface modes;
- automatic update checks with verified, on-demand installation;
- native builds for Windows, Linux and macOS.

[Unreleased]: https://github.com/doctorspider42/sla-buddy/compare/v0.1.1...HEAD
[0.1.1]: https://github.com/doctorspider42/sla-buddy/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/doctorspider42/sla-buddy/releases/tag/v0.1.0
