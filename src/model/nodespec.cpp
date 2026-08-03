#include "model/nodespec.h"

#include "core/strutil.h"

namespace sb {

namespace {

ParamSpec text(std::string key, std::string label, std::string def = {}, std::string help = {}) {
    ParamSpec p;
    p.key = std::move(key);
    p.label = std::move(label);
    p.type = ParamType::Text;
    p.def = std::move(def);
    p.help = std::move(help);
    return p;
}

ParamSpec tmpl(std::string key, std::string label, std::string def = {}, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::Template;
    return p;
}

ParamSpec multi(std::string key, std::string label, std::string def = {}, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::Multiline;
    return p;
}

ParamSpec integer(std::string key, std::string label, int def, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::to_string(def), std::move(help));
    p.type = ParamType::Int;
    return p;
}

ParamSpec boolean(std::string key, std::string label, bool def, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), def ? "true" : "false", std::move(help));
    p.type = ParamType::Bool;
    return p;
}

ParamSpec enumeration(std::string key, std::string label, std::vector<std::string> options,
                      std::string def, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::Enum;
    p.options = std::move(options);
    return p;
}

// Still a text field - the value may be a {{variable}} - with a button that
// lists what the workspace actually has, so nobody has to remember whether it
// was #sla-alerts or #sla-alert.
ParamSpec slackChannel(std::string key, std::string label, std::string def = {},
                       std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::SlackChannel;
    return p;
}

ParamSpec list(std::string key, std::string label, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), {}, std::move(help));
    p.type = ParamType::List;
    return p;
}

ParamSpec connRef(std::string key, std::string label, ServiceKind kind, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), {}, std::move(help));
    p.type = ParamType::ConnectionRef;
    p.refKind = kind;
    return p;
}

ParamSpec aiRef(std::string key = "connection", std::string label = "AI service") {
    ParamSpec p = text(std::move(key), std::move(label), {},
                       "Any configured AI service: OpenAI API, Claude CLI or Copilot CLI.");
    p.type = ParamType::ConnectionRef;
    p.refAnyAi = true;
    return p;
}

ParamSpec password(std::string key, std::string label, std::string def = {}, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::Password;
    return p;
}

// Wraps a field the editor folds away: everything needed to get the node or the
// connection working stays out of here.
ParamSpec deep(ParamSpec p) {
    p.advanced = true;
    return p;
}

ParamSpec choiceList() {
    ParamSpec p;
    p.key = "__choices";
    p.label = "Choices (one output per choice)";
    p.type = ParamType::ChoiceList;
    p.help = "The AI picks exactly one of these. Every choice becomes an output pin.";
    return p;
}

std::vector<NodeSpec> buildSpecs() {
    std::vector<NodeSpec> s;

    // ------------------------------------------------------------- triggers
    {
        NodeSpec n;
        n.type = "trigger.email";
        n.label = "E-mail arrives";
        n.description = "Polls an IMAP mailbox and starts the flow for every new message.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"message"};
        n.params = {
            connRef("connection", "Mailbox", ServiceKind::Email),
            text("folder", "Folder", "INBOX"),
            integer("poll_seconds", "Check every (seconds)", 60),
            boolean("unseen_only", "Only unread messages", true),
            boolean("mark_seen", "Mark as read after handling", true),
            integer("max_per_poll", "Max messages per check", 5,
                    "Protects against a flood after downtime."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.slack";
        n.label = "Slack message arrives";
        n.description = "Watches one Slack channel and starts the flow for every new message. "
                        "Replies inside a thread are not seen - only messages in the channel.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"message"};
        n.params = {
            connRef("connection", "Slack workspace", ServiceKind::Slack),
            slackChannel("channel", "Channel", "#sla",
                         "#channel-name or a channel id (C...). Empty = the connection's default "
                         "channel. Pick opens the list of channels this workspace has."),
            integer("poll_seconds", "Check every (seconds)", 60),
            boolean("ignore_bots", "Ignore messages from bots and apps", true,
                    "Leave this on: it is what stops the flow from reacting to its own answers."),
            integer("max_per_poll", "Max messages per check", 5,
                    "Protects against a flood after downtime."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.schedule";
        n.label = "Schedule";
        n.description = "Starts the flow on an interval, or at a time of day on the days you pick - "
                        "an SLA is written as 'every weekday at 08:30', not as 'every 86400 seconds'.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"tick"};
        n.params = {
            enumeration("mode", "When", {"every N seconds", "at a time of day"}, "every N seconds"),
            integer("interval_seconds", "Every (seconds)", 300),
            text("at_time", "At (HH:MM, local time)", "08:30"),
            text("days", "On these days", "Mon-Fri",
                 "Mon-Fri, weekends, Mon,Wed,Fri or all. Local time zone, so a report lands at the "
                 "hour the team reads it."),
            boolean("run_on_start", "Run immediately when watching starts", false),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.sql";
        n.label = "SQL query returns rows";
        n.description = "Runs a query on a schedule and starts the flow for each returned row.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"row"};
        n.params = {
            connRef("connection", "Database", ServiceKind::Sql),
            multi("query", "Query", "SELECT id, subject, body FROM tickets WHERE status = 'new'"),
            integer("poll_seconds", "Check every (seconds)", 120),
            integer("max_rows", "Max rows per check", 10),
            text("unique_column", "Handle each value of this column once", "id",
                 "The column that identifies a row - normally the primary key. A row whose value "
                 "was handled before is skipped, so a query that does not change what it selects "
                 "does not start the same flow every minute. Empty means every check handles every "
                 "row again."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.webhook";
        n.label = "Webhook arrives";
        n.description = "Listens on this machine for an HTTP call and starts the flow for it. "
                        "This is how Jira, Zendesk, GitHub or a monitoring system push an incident "
                        "in instead of being polled for it.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"call"};
        n.params = {
            integer("port", "Port", 53690),
            text("path", "Path", "/sla",
                 "Calls to any other path are answered with 404 and start nothing."),
            password("secret", "Shared secret", "",
                     "When set, a call must carry it as the X-SLA-Token header, as Authorization: "
                     "Bearer <secret>, or as ?token=<secret>. Anything else is answered with 401. "
                     "Tip: env:MY_VAR reads it from the environment."),
            integer("poll_seconds", "Accept calls every (seconds)", 2,
                    "Calls that arrive between two checks wait in the queue - they are not lost, "
                    "they are answered a moment later."),
            integer("max_per_poll", "Max calls per check", 10),
            text("reply", "Answer with", "{\"ok\":true}",
                 "The body sent back to the caller, before the flow has run. A webhook wants a fast "
                 "acknowledgement, not the result."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.http";
        n.label = "HTTP endpoint has something";
        n.description = "Polls a REST endpoint and starts the flow for what came back - one run per "
                        "item when the answer is a list. For ticket systems that have an API but no "
                        "webhook.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"response"};
        n.params = {
            enumeration("method", "Method", {"GET", "POST"}, "GET"),
            // Not a template: a trigger runs before there is a run to take
            // variables from.
            text("url", "URL", "https://"),
            multi("headers", "Headers (one per line)", "Accept: application/json"),
            multi("body", "Body", ""),
            integer("poll_seconds", "Check every (seconds)", 120),
            text("items_path", "Path to the list", "",
                 "A dotted path into the JSON answer, e.g. issues or data.tickets. Empty starts one "
                 "run per check with the whole answer instead."),
            text("unique_field", "Handle each value of this field once", "id",
                 "The field that identifies an item. An item that was handled before is skipped, so "
                 "the same open ticket does not start a flow every minute."),
            integer("max_items", "Max items per check", 10),
            boolean("only_when_changed", "Only when the answer changed", false,
                    "For endpoints without a list: nothing happens while the body stays the same."),
            integer("timeout_seconds", "Timeout (seconds)", 30),
            deep(boolean("insecure_tls", "Accept invalid certificates", false)),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.file";
        n.label = "File appears in a folder";
        n.description = "Watches a folder and starts the flow for every new or changed file - a "
                        "drop folder for reports, an export another system writes.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"file"};
        n.params = {
            text("directory", "Folder", ""),
            list("patterns", "Only these names",
                 "One per line, wildcards allowed: *.csv, report-*.json. Empty means every file."),
            enumeration("on", "React to", {"new files", "new and changed files"}, "new files"),
            integer("poll_seconds", "Check every (seconds)", 60),
            integer("max_per_poll", "Max files per check", 5),
            boolean("read_content", "Read the file into {{file.content}}", true),
            integer("max_bytes", "Read at most (bytes)", 262144,
                    "A file bigger than this still starts the flow; only its content is left out."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "trigger.manual";
        n.label = "Manual / test";
        n.description = "Fired by hand from the designer or the watch view. Great for dry runs.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"start"};
        n.params = {
            multi("sample_payload", "Sample variables (key=value per line)",
                  "email.from=customer@example.com\nemail.subject=[SLA] Login broken\n"
                  "email.body=Nobody can log in since the last deploy."),
        };
        s.push_back(n);
    }

    // -------------------------------------------------------------- filters
    {
        NodeSpec n;
        n.type = "filter.sender";
        n.label = "Filter: sender";
        n.description = "Passes only messages whose sender matches one of the patterns.";
        n.category = NodeCategory::Filter;
        n.outputs = {"match", "no match"};
        n.params = {
            list("patterns", "Sender patterns",
                 "One per line. Wildcards allowed: *@client.com. Plain text matches as 'contains'."),
            boolean("invert", "Invert (block these senders instead)", false),
            tmpl("field", "Field", "{{email.from}}", "Which variable to test."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "filter.subject";
        n.label = "Filter: subject";
        n.description = "Passes only messages whose subject matches one of the patterns.";
        n.category = NodeCategory::Filter;
        n.outputs = {"match", "no match"};
        n.params = {
            list("patterns", "Subject patterns", "One per line, e.g. [SLA]* or urgent"),
            boolean("invert", "Invert", false),
            tmpl("field", "Field", "{{email.subject}}"),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "filter.field";
        n.label = "Filter: any field";
        n.description = "Generic condition on any run variable.";
        n.category = NodeCategory::Filter;
        n.outputs = {"match", "no match"};
        n.params = {
            tmpl("field", "Left side", "{{email.body}}"),
            enumeration("operator", "Operator",
                        {"contains", "not contains", "equals", "not equals", "starts with",
                         "ends with", "glob", "regex", "one of", "none of", "is empty",
                         "is not empty", "number >", "number <", "number >=", "number <=",
                         "number ==", "older than (hours)", "newer than (hours)"},
                        "contains"),
            tmpl("value", "Right side", ""),
            deep(boolean("case_sensitive", "Case sensitive", false)),
            deep(text("capture_var", "Store the regex capture in", "",
                      "With the regex operator: the first group in brackets is stored under this "
                      "name, so a ticket number can be lifted straight out of a subject.")),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "filter.business_hours";
        n.label = "Filter: business hours";
        n.description = "Splits the flow by the clock on the wall: answer inside working hours, "
                        "escalate or park outside them. Both outputs are useful, so neither branch "
                        "is a dead end.";
        n.category = NodeCategory::Filter;
        n.outputs = {"inside", "outside"};
        n.params = {
            text("days", "Working days", "Mon-Fri", "Mon-Fri, weekends, Mon,Wed,Fri or all."),
            text("from", "From (HH:MM)", "09:00"),
            text("to", "To (HH:MM)", "17:00",
                 "An end before the start is a night shift: 22:00 to 06:00 runs past midnight."),
        };
        s.push_back(n);
    }

    // ------------------------------------------------------------------- AI
    {
        NodeSpec n;
        n.type = "ai.process";
        n.label = "AI: process text";
        n.description = "Sends a prompt to the AI service and stores the answer in a variable.";
        n.category = NodeCategory::Ai;
        n.outputs = {"next"};
        n.canFail = true;
        n.params = {
            aiRef(),
            multi("system", "System prompt",
                  "You are an SLA support assistant. Answer briefly and factually."),
            multi("prompt", "Prompt",
                  "Summarise the ticket and name the probable cause.\n\n"
                  "From: {{email.from}}\nSubject: {{email.subject}}\n\n{{email.body}}"),
            text("output_var", "Store answer in", "ai.summary"),
            text("model", "Model override", "", "Leave empty to use the connection default."),
            integer("timeout_seconds", "Timeout (seconds)", 120),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "ai.choice";
        n.label = "AI: decide";
        n.description = "The AI picks one of the defined choices; each choice is a separate output.";
        n.category = NodeCategory::Ai;
        n.dynamicOutputs = true;
        n.canFail = true;
        n.params = {
            aiRef(),
            multi("system", "System prompt",
                  "You triage SLA tickets. Choose exactly one option and answer with its name only."),
            multi("prompt", "Question",
                  "Ticket:\nFrom: {{email.from}}\nSubject: {{email.subject}}\n\n{{email.body}}\n\n"
                  "Analysis: {{ai.summary}}\n\nWhich action should be taken?"),
            choiceList(),
            text("output_var", "Store decision in", "ai.decision"),
            text("reason_var", "Store reasoning in", "ai.reason"),
            text("model", "Model override", ""),
            integer("timeout_seconds", "Timeout (seconds)", 120),
            text("default_choice", "Fallback choice", "",
                 "Used when the answer matches no choice. Empty means the run fails."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "ai.extract";
        n.label = "AI: extract fields";
        n.description = "Reads free text and fills one variable per field you name - ticket number, "
                        "customer, priority, deadline. This is what turns a mail into data the rest "
                        "of the flow can branch on without asking the model again.";
        n.category = NodeCategory::Ai;
        n.outputs = {"next"};
        n.canFail = true;
        n.canRetry = true;
        n.params = {
            aiRef(),
            list("fields", "Fields",
                 "One per line. 'name: what it means' gives the model a hint, e.g.\n"
                 "ticket_id: the ticket number, digits only\npriority: one of P1, P2, P3"),
            multi("text", "Text to read",
                  "From: {{email.from}}\nSubject: {{email.subject}}\n\n{{email.body}}"),
            text("prefix", "Store them under", "ticket",
                 "priority becomes {{ticket.priority}}."),
            boolean("require_all", "Fail when a field is missing", false,
                    "Off: a field the text does not mention is left empty, and the flow carries on."),
            deep(multi("system", "System prompt",
                       "You read support tickets and return data. Answer with JSON only.")),
            deep(text("model", "Model override", "")),
            deep(integer("timeout_seconds", "Timeout (seconds)", 120)),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "ai.agent";
        n.label = "AI: fix it (agent)";
        n.description = "Runs an agentic AI CLI (Claude Code / Copilot CLI) on a task in a working directory.";
        n.category = NodeCategory::Ai;
        n.outputs = {"fixed"};
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            aiRef("connection", "Agent CLI"),
            multi("task", "Task",
                  "Fix the problem described below in this repository, then summarise what you changed.\n\n"
                  "{{ai.summary}}\n\nOriginal report:\n{{email.body}}"),
            text("working_dir", "Working directory", "", "Where the agent is allowed to work."),
            boolean("allow_write", "Allow file changes", true,
                    "Off: the agent may only read and propose a patch."),
            boolean("use_worktree", "Work in a git worktree", true,
                    "Isolates the changes: `claude -w` when the CLI supports it, otherwise "
                    "SLA Buddy runs `git worktree add` on the working directory. Your checkout "
                    "is never touched, and the branch stays for review."),
            tmpl("worktree_label", "Worktree label", "{{email.subject}}",
                 "Used in the branch name, e.g. sla-buddy/login-broken-1a2b."),
            boolean("remote_control", "Open it as a session I can take over", false,
                    "Starts the CLI in a window of its own, with the remote control flags "
                    "from the connection, instead of running it to the end and reading its "
                    "answer. The flow moves straight on to the next node - use this when you "
                    "want to watch the agent work, or drive it from the Claude app while you "
                    "are away from this machine."),
            text("output_var", "Store result in", "ai.fix_result"),
            integer("timeout_seconds", "Timeout (seconds)", 900),
        };
        s.push_back(n);
    }

    // -------------------------------------------------------------- actions
    {
        NodeSpec n;
        n.type = "action.send_email";
        n.label = "Send e-mail";
        n.description = "Sends a message over SMTP, optionally as a reply to the trigger mail.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            connRef("connection", "Mailbox", ServiceKind::Email),
            boolean("reply_to_sender", "Reply to the trigger sender", true),
            tmpl("to", "To", "", "Used when 'reply to sender' is off. Several addresses, separated "
                                 "by commas, are allowed."),
            tmpl("subject", "Subject", "Re: {{email.subject}}"),
            multi("body", "Body", "Hi,\n\n{{ai.summary}}\n\n-- SLA Buddy"),
            deep(tmpl("cc", "Cc", "")),
            deep(tmpl("bcc", "Bcc", "", "Nobody on the message sees these addresses.")),
            deep(boolean("html", "The body is HTML", false)),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.slack";
        n.label = "Send Slack message";
        n.description = "Posts a message to a Slack channel or DM through the Web API.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            connRef("connection", "Slack workspace", ServiceKind::Slack),
            slackChannel("channel", "Channel", "",
                         "e.g. #sla-alerts or a user id, and {{variables}} work too. "
                         "Empty = connection default."),
            multi("message", "Message",
                  ":rotating_light: *{{email.subject}}*\nFrom: {{email.from}}\n\n{{ai.summary}}"),
            tmpl("thread_ts", "Answer in thread", "",
                 "Empty posts a new message in the channel. Put {{slack.thread_ts}} here to answer "
                 "inside the thread of the message that started this run."),
            deep(text("output_var", "Store the new message's id in", "slack.posted_ts",
                      "Hand this to 'Add a Slack reaction' or 'Edit a Slack message' to change what "
                      "was just posted instead of adding another message.")),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.slack_react";
        n.label = "Add a Slack reaction";
        n.description = "Puts an emoji on a message - the cheapest possible 'seen it, working on "
                        "it' in a busy channel. Needs the reactions:write permission.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.canRetry = true;
        n.dangerous = true;
        n.params = {
            connRef("connection", "Slack workspace", ServiceKind::Slack),
            slackChannel("channel", "Channel", "{{slack.channel_id}}"),
            tmpl("timestamp", "Message", "{{slack.ts}}",
                 "The id of the message to react to. {{slack.ts}} is the one that started this run."),
            text("emoji", "Emoji", "eyes", "The bare name, with or without colons."),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.slack_update";
        n.label = "Edit a Slack message";
        n.description = "Rewrites a message the bot posted earlier, so 'working on it' becomes the "
                        "answer instead of a second post nobody reads.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.canRetry = true;
        n.dangerous = true;
        n.params = {
            connRef("connection", "Slack workspace", ServiceKind::Slack),
            slackChannel("channel", "Channel", "{{slack.channel_id}}"),
            tmpl("timestamp", "Message", "{{slack.posted_ts}}",
                 "The id stored by an earlier 'Send Slack message' node."),
            multi("message", "New text", ":white_check_mark: {{ai.summary}}"),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.sql";
        n.label = "Run SQL statement";
        n.description = "Executes a statement - closing a ticket, writing an audit row, ...";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            connRef("connection", "Database", ServiceKind::Sql),
            multi("query", "Statement",
                  "UPDATE tickets SET status = 'closed' WHERE id = '{{ticket.id}}'"),
            text("output_var", "Store output in", "sql.result"),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.http";
        n.label = "HTTP request";
        n.description = "Calls a webhook or REST endpoint.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            enumeration("method", "Method", {"GET", "POST", "PUT", "PATCH", "DELETE"}, "POST"),
            tmpl("url", "URL", "https://"),
            multi("headers", "Headers (one per line)", "Content-Type: application/json"),
            multi("body", "Body", "{\n  \"text\": \"{{ai.summary}}\"\n}"),
            text("output_var", "Store response in", "http.response"),
            integer("timeout_seconds", "Timeout (seconds)", 30),
            deep(text("expect_status", "Accept only these status codes", "",
                      "e.g. 200,201,204. Empty accepts anything from 200 to 299, which is what an "
                      "API means by 'it worked'.")),
            deep(boolean("insecure_tls", "Accept invalid certificates", false)),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.command";
        n.label = "Run command";
        n.description = "Runs a shell command - restart a service, run a deploy script, ...";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            multi("command", "Command line", ""),
            text("working_dir", "Working directory", ""),
            text("output_var", "Store output in", "command.output"),
            integer("timeout_seconds", "Timeout (seconds)", 120),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.file";
        n.label = "Write to a file";
        n.description = "Appends a line to a file or writes one - an audit trail, a CSV somebody "
                        "opens in Excel, a handover note for the next shift.";
        n.category = NodeCategory::Action;
        n.canFail = true;
        n.dangerous = true;
        n.params = {
            tmpl("path", "File", "",
                 "The whole path. {{variables}} work here too, so one file per day is "
                 "sla-{{now}}.log - the folder has to exist."),
            enumeration("mode", "Write", {"append a line", "overwrite the file"}, "append a line"),
            multi("content", "Content",
                  "{{now}}\t{{email.from}}\t{{email.subject}}\t{{ai.decision}}"),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.resolve";
        n.label = "Close ticket";
        n.description = "Marks this run as resolved and records the reason in the timeline.";
        n.category = NodeCategory::Action;
        n.outputs = {"next"};
        n.params = {
            tmpl("note", "Resolution note", "Closed automatically: {{ai.decision}}"),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "action.note";
        n.label = "Note / log";
        n.description = "Writes a line into the run timeline. Handy while designing a flow.";
        n.category = NodeCategory::Action;
        n.params = {
            tmpl("message", "Message", "{{email.subject}}"),
        };
        s.push_back(n);
    }

    // -------------------------------------------------------------- control
    {
        NodeSpec n;
        n.type = "control.set_var";
        n.label = "Set variable";
        n.description = "Defines or rewrites a run variable.";
        n.category = NodeCategory::Control;
        n.params = {
            text("name", "Name", "ticket.id"),
            tmpl("value", "Value", ""),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.delay";
        n.label = "Wait";
        n.description = "Pauses this branch before continuing.";
        n.category = NodeCategory::Control;
        n.params = {integer("seconds", "Seconds", 30)};
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.fail";
        n.label = "Raise error";
        n.description = "Marks the run as failed with a message - triggers the project alert.";
        n.category = NodeCategory::Control;
        n.outputs = {};
        n.params = {tmpl("message", "Error message", "Unhandled SLA case: {{email.subject}}")};
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.route";
        n.label = "Route by value";
        n.description = "Sends the run down the branch that matches a value - no model involved, so "
                        "'priority is P1' costs nothing and always decides the same way. Use the AI "
                        "decision node only where judgement is actually needed.";
        n.category = NodeCategory::Control;
        n.dynamicOutputs = true;
        n.tailOutputs = {"else"};
        n.defaultChoices = {"P1", "P2"};
        n.params = {
            tmpl("field", "Value", "{{ticket.priority}}"),
            choiceList(),
            enumeration("match", "Compare with",
                        {"pattern (wildcards)", "exactly", "contains", "regex"},
                        "pattern (wildcards)"),
            deep(text("output_var", "Store the branch taken in", "route.match")),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.dedupe";
        n.label = "Only once per key";
        n.description = "Remembers what it has already seen and sends a repeat down its own output. "
                        "This is what stops two answers to the same ticket when a mail arrives twice "
                        "or a query keeps returning the same row.";
        n.category = NodeCategory::Control;
        n.outputs = {"first time", "seen before"};
        n.params = {
            tmpl("key", "Key", "{{email.from}}|{{email.subject}}",
                 "What makes two events the same event. Keep it as narrow as the question you are "
                 "asking - a ticket id alone is usually right."),
            integer("window_hours", "Forget after (hours)", 24,
                    "0 remembers for as long as the app is running. The memory is not written to "
                    "disk, so a restart starts fresh."),
            deep(integer("max_keys", "Remember at most", 5000)),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.parse_json";
        n.label = "Read JSON";
        n.description = "Picks values out of a JSON document into variables - the answer of an HTTP "
                        "node, a webhook body, whatever a model returned.";
        n.category = NodeCategory::Control;
        n.canFail = true;
        n.params = {
            multi("source", "JSON", "{{http.response}}"),
            list("fields", "Paths",
                 "One per line: status, issue.fields.summary, items[0].id. Empty takes every "
                 "top-level value."),
            text("prefix", "Store them under", "json",
                 "issue.fields.summary becomes {{json.issue.fields.summary}}."),
            boolean("require_all", "Fail when a path is missing", false),
        };
        s.push_back(n);
    }
    {
        NodeSpec n;
        n.type = "control.stop";
        n.label = "Stop here";
        n.description = "Ends this branch on purpose and says why in the timeline. Unlike 'Raise "
                        "error' this is not a failure, so it raises no alert - it is the honest way "
                        "to say 'nothing to do'.";
        n.category = NodeCategory::Control;
        n.outputs = {};
        n.params = {tmpl("message", "Why", "Nothing to do: {{email.subject}}")};
        s.push_back(n);
    }

    // Retrying is worth offering wherever a node talks to something that can be
    // briefly unavailable, and pointless where the same input fails the same way
    // every time. The fields live at the bottom of every such node rather than in
    // twenty copies above.
    for (auto& spec : s) {
        if (spec.canFail && spec.type != "ai.agent" && spec.type != "control.parse_json")
            spec.canRetry = true;
        if (!spec.canRetry) continue;
        spec.params.push_back(deep(integer("retries", "Retry this many times", 0,
                                           "A mail server or an API that is busy for a second is "
                                           "not a failed SLA. 0 fails on the first try, as before.")));
        spec.params.push_back(
            deep(integer("retry_delay_seconds", "Wait between tries (seconds)", 10)));
    }

    return s;
}

std::vector<ParamSpec> buildConnectionParams(ServiceKind kind) {
    const char* secretHelp = "Tip: write env:MY_VAR to read the value from an environment variable.";
    switch (kind) {
        case ServiceKind::Email:
            return {
                text("imap_host", "IMAP host", "imap.gmail.com"),
                deep(integer("imap_port", "IMAP port", 993)),
                text("imap_user", "IMAP user", ""),
                password("imap_password", "IMAP password / app password", "", secretHelp),
                deep(text("imap_folder", "Default folder", "INBOX")),
                text("smtp_host", "SMTP host", "smtp.gmail.com"),
                deep(integer("smtp_port", "SMTP port", 587)),
                deep(text("smtp_user", "SMTP user", "", "Empty = same as IMAP user.")),
                deep(password("smtp_password", "SMTP password", "",
                              "Empty = same as IMAP password.")),
                deep(enumeration("smtp_security", "SMTP security", {"starttls", "ssl", "none"},
                                 "starttls")),
                text("from_address", "From address", ""),
                deep(text("from_name", "From name", "SLA Buddy")),
                deep(boolean("insecure_tls", "Accept invalid certificates", false)),
            };
        case ServiceKind::Slack:
            return {
                password("bot_token", "Bot token (xoxb-...)", "",
                         "Filled in by 'Sign in to Slack'. It can still be pasted by hand, or "
                         "written as env:SLACK_BOT_TOKEN to read it from an environment variable "
                         "instead of storing it in the configuration file."),
                slackChannel("default_channel", "Default channel", "#sla-alerts"),
                deep(boolean("auto_join", "Let the bot add itself to public channels", true,
                             "Uses the channels:join permission that the login asks for, so a flow "
                             "can post to or watch a public channel without anybody inviting the "
                             "bot first. Private channels always need an invitation.")),
                deep(text("api_base", "API base", "https://slack.com/api")),
                // Only a workspace that would rather install a Slack app of its
                // own ever touches these.
                deep(text("oauth_client_id", "OAuth client id", "",
                          "Empty = the Slack app this copy of SLA Buddy was built with.")),
                deep(password("oauth_client_secret", "OAuth client secret", "", secretHelp)),
                deep(text("oauth_redirect", "OAuth redirect address",
                          "http://localhost:53682/slack/callback",
                          "Has to match a redirect URL registered on the Slack app, character for "
                          "character.")),
                deep(integer("oauth_local_port", "OAuth listening port", 0,
                             "0 = the port out of the redirect address. Set it only when the "
                             "redirect goes through a page of your own that forwards here.")),
            };
        case ServiceKind::Sql:
            return {
                enumeration("driver", "Driver", {"sqlite", "postgres", "mysql", "mssql"}, "sqlite",
                            "Queries run through the driver's command line client."),
                deep(text("client_path", "Client executable", "",
                          "Empty = sqlite3 / psql / mysql / sqlcmd from PATH.")),
                text("database", "Database / file path", "tickets.db"),
                deep(text("host", "Host", "localhost")),
                deep(integer("port", "Port", 0, "0 = driver default.")),
                text("user", "User", ""),
                password("password", "Password", "", secretHelp),
                deep(text("extra_args", "Extra client arguments", "")),
                deep(integer("timeout_seconds", "Query timeout (seconds)", 60)),
            };
        case ServiceKind::ClaudeCli:
            return {
                text("command", "Command", "claude", "The Claude Code CLI executable."),
                text("model", "Model", "", "Empty = CLI default."),
                deep(text("prompt_args", "Non-interactive flags", "-p",
                          "Flags used for plain prompt/decision nodes.")),
                deep(enumeration("prompt_input", "Send the prompt as", {"stdin", "argument"},
                                 "stdin",
                                 "The Claude CLI reads the prompt from stdin, which keeps "
                                 "multi-line prompts intact even when the command is a .cmd "
                                 "shim.")),
                deep(text("agent_args", "Agent flags", "--permission-mode acceptEdits",
                          "Extra flags used by 'AI: fix it' when file changes are allowed.")),
                deep(text("worktree_args", "Worktree flag", "-w",
                          "Added when a node asks for a git worktree. `claude -w` creates one "
                          "itself; clear this field to let SLA Buddy run `git worktree add` "
                          "instead.")),
                text("remote_args", "Remote control flags", "",
                     "Used when a node - or the button below - opens a session you can take "
                     "over from somewhere else. Run `claude --help` on this machine and put "
                     "the remote control flag of your version here; older CLIs have none. "
                     "Empty still opens the session in a window here, it is just not handed "
                     "to the app on your phone."),
                deep(integer("timeout_seconds", "Default timeout (seconds)", 300)),
            };
        case ServiceKind::CopilotCli:
            return {
                text("command", "Command", "copilot", "The GitHub Copilot CLI executable."),
                text("model", "Model", ""),
                deep(text("prompt_args", "Non-interactive flags", "-p")),
                deep(enumeration("prompt_input", "Send the prompt as", {"argument", "stdin"},
                                 "argument",
                                 "The Copilot CLI needs the prompt as the -p argument; it does "
                                 "not read stdin.")),
                deep(text("agent_args", "Agent flags", "--allow-all-tools")),
                deep(integer("timeout_seconds", "Default timeout (seconds)", 300)),
            };
        case ServiceKind::OpenAi:
            return {
                password("api_key", "API key", "",
                         "The key from your OpenAI account, starting with sk-. Tip: write "
                         "env:OPENAI_API_KEY to read it from an environment variable instead of "
                         "storing it in the configuration file."),
                deep(text("base_url", "Base URL", "https://api.openai.com/v1")),
                text("model", "Model", "gpt-4o-mini"),
                deep(text("temperature", "Temperature", "0.2")),
                deep(integer("max_tokens", "Max output tokens", 1024)),
                deep(integer("timeout_seconds", "Default timeout (seconds)", 120)),
            };
    }
    return {};
}

} // namespace

const std::vector<ParamSpec>& connectionParams(ServiceKind kind) {
    static const std::vector<ParamSpec> email = buildConnectionParams(ServiceKind::Email);
    static const std::vector<ParamSpec> slack = buildConnectionParams(ServiceKind::Slack);
    static const std::vector<ParamSpec> sql = buildConnectionParams(ServiceKind::Sql);
    static const std::vector<ParamSpec> claude = buildConnectionParams(ServiceKind::ClaudeCli);
    static const std::vector<ParamSpec> copilot = buildConnectionParams(ServiceKind::CopilotCli);
    static const std::vector<ParamSpec> openai = buildConnectionParams(ServiceKind::OpenAi);
    switch (kind) {
        case ServiceKind::Email:      return email;
        case ServiceKind::Slack:      return slack;
        case ServiceKind::Sql:        return sql;
        case ServiceKind::ClaudeCli:  return claude;
        case ServiceKind::CopilotCli: return copilot;
        case ServiceKind::OpenAi:     return openai;
    }
    return email;
}

const std::vector<EmailPreset>& emailPresets() {
    static const std::vector<EmailPreset> presets = {
        {"Gmail", "imap.gmail.com", 993, "smtp.gmail.com", 587, "starttls",
         "Gmail will reject your normal account password here. Turn on two-step verification, "
         "create a 16-character app password and paste that instead:",
         "https://myaccount.google.com/apppasswords"},
        {"Outlook / Microsoft 365", "outlook.office365.com", 993, "smtp.office365.com", 587,
         "starttls",
         "Outlook will reject your normal account password here. Create an app password in your "
         "account security settings and paste that instead:",
         "https://account.microsoft.com/security"},
        {"iCloud", "imap.mail.me.com", 993, "smtp.mail.me.com", 587, "starttls",
         "iCloud only accepts an app-specific password, never the Apple ID password:",
         "https://account.apple.com/account/manage"},
        {"Yahoo", "imap.mail.yahoo.com", 993, "smtp.mail.yahoo.com", 465, "ssl",
         "Yahoo only accepts an app password, never the account password:",
         "https://login.yahoo.com/account/security"},
    };
    return presets;
}

const EmailPreset* matchingEmailPreset(const Connection& connection) {
    std::string host = trim(connection.param("imap_host"));
    for (const auto& preset : emailPresets())
        if (equalsCI(host, preset.imapHost)) return &preset;
    return nullptr;
}

const std::vector<NodeSpec>& nodeSpecs() {
    static const std::vector<NodeSpec> specs = buildSpecs();
    return specs;
}

const NodeSpec* findNodeSpec(const std::string& type) {
    for (const auto& s : nodeSpecs())
        if (s.type == type) return &s;
    return nullptr;
}

std::vector<std::string> nodeOutputs(const FlowNode& node) {
    const NodeSpec* spec = findNodeSpec(node.type);
    if (!spec) return {"next"};
    std::vector<std::string> out;
    if (spec->dynamicOutputs) {
        for (const auto& c : node.choices)
            out.push_back(c.empty() ? "(unnamed)" : c);
        if (out.empty()) out.push_back("(no choices defined)");
    } else {
        out = spec->outputs;
    }
    for (const auto& tail : spec->tailOutputs) out.push_back(tail);
    if (spec->canFail) out.push_back("on error");
    return out;
}

int nodeInputCount(const FlowNode& node) {
    const NodeSpec* spec = findNodeSpec(node.type);
    return spec ? spec->inputs : 1;
}

FlowNode makeNode(const NodeSpec& spec, int id, float x, float y) {
    FlowNode n;
    n.id = id;
    n.type = spec.type;
    n.title = spec.label;
    n.x = x;
    n.y = y;
    for (const auto& p : spec.params) {
        if (p.type == ParamType::ChoiceList) continue;
        n.params[p.key] = p.def;
    }
    if (spec.dynamicOutputs)
        n.choices = spec.defaultChoices.empty() ? std::vector<std::string>{"fix", "close", "escalate"}
                                               : spec.defaultChoices;
    return n;
}

const char* categoryLabel(NodeCategory category) {
    switch (category) {
        case NodeCategory::Trigger: return "Triggers";
        case NodeCategory::Filter:  return "Filters";
        case NodeCategory::Ai:      return "AI";
        case NodeCategory::Action:  return "Actions";
        case NodeCategory::Control: return "Control";
    }
    return "Other";
}

const char* categoryShort(NodeCategory category) {
    switch (category) {
        case NodeCategory::Trigger: return "TRIGGER";
        case NodeCategory::Filter:  return "FILTER";
        case NodeCategory::Ai:      return "AI";
        case NodeCategory::Action:  return "ACTION";
        case NodeCategory::Control: return "CONTROL";
    }
    return "NODE";
}

// "priority: one of P1, P2" -> "priority". A field list is allowed to explain
// itself to the model without that explanation becoming part of the name.
static std::string fieldName(const std::string& entry) {
    std::string name = trim(entry);
    size_t colon = name.find(':');
    if (colon != std::string::npos) name = trim(name.substr(0, colon));
    return name;
}

std::vector<std::string> nodeProducedVariables(const FlowNode& node) {
    std::vector<std::string> vars;
    if (node.type == "ai.extract" || node.type == "control.parse_json") {
        std::string prefix = trim(node.param("prefix", node.type == "ai.extract" ? "ticket" : "json"));
        for (const auto& entry : parseList(node.param("fields"))) {
            std::string name = fieldName(entry);
            if (name.empty()) continue;
            vars.push_back(prefix.empty() ? name : prefix + "." + name);
        }
        if (vars.empty() && !prefix.empty()) vars.push_back(prefix + ".<field>");
        return vars;
    }
    if (node.type == "trigger.email") {
        vars = {"email.from", "email.from_name", "email.to", "email.subject", "email.body",
                "email.date", "email.message_id", "email.uid"};
    } else if (node.type == "trigger.slack") {
        vars = {"slack.text",     "slack.user",      "slack.user_name", "slack.channel",
                "slack.channel_id", "slack.ts",      "slack.thread_ts", "slack.permalink"};
    } else if (node.type == "trigger.sql") {
        vars = {"row.<column>", "row.json", "row.count"};
    } else if (node.type == "trigger.schedule") {
        vars = {"tick.time"};
    } else if (node.type == "trigger.webhook") {
        vars = {"webhook.method", "webhook.path", "webhook.body", "webhook.received",
                "webhook.json.<field>", "webhook.query.<name>"};
    } else if (node.type == "trigger.http") {
        vars = {"http.status", "http.response", "http.json.<field>"};
        if (!trim(node.param("items_path")).empty()) {
            vars.push_back("item.json");
            vars.push_back("item.<field>");
            vars.push_back("item.index");
        }
    } else if (node.type == "trigger.file") {
        vars = {"file.path", "file.name", "file.size", "file.modified"};
        if (node.paramBool("read_content", true)) vars.push_back("file.content");
    } else if (node.type == "control.dedupe") {
        vars = {"dedupe.key", "dedupe.first_seen"};
    } else if (node.type == "control.set_var") {
        std::string name = node.param("name");
        if (!name.empty()) vars.push_back(name);
    } else {
        for (const char* key : {"output_var", "reason_var", "capture_var"}) {
            std::string v = node.param(key);
            if (!v.empty()) vars.push_back(v);
        }
    }
    return vars;
}

} // namespace sb
