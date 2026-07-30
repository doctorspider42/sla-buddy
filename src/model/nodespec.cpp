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
        n.description = "Starts the flow on a fixed interval - useful for SLA sweeps over a database.";
        n.category = NodeCategory::Trigger;
        n.inputs = 0;
        n.outputs = {"tick"};
        n.params = {
            integer("interval_seconds", "Every (seconds)", 300),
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
                        {"contains", "not contains", "equals", "not equals", "glob", "regex",
                         "is empty", "is not empty", "number >", "number <"},
                        "contains"),
            tmpl("value", "Right side", ""),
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
            tmpl("to", "To", "", "Used when 'reply to sender' is off."),
            tmpl("subject", "Subject", "Re: {{email.subject}}"),
            multi("body", "Body", "Hi,\n\n{{ai.summary}}\n\n-- SLA Buddy"),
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

    return s;
}

ParamSpec password(std::string key, std::string label, std::string def = {}, std::string help = {}) {
    ParamSpec p = text(std::move(key), std::move(label), std::move(def), std::move(help));
    p.type = ParamType::Password;
    return p;
}

// Wraps a field the connection editor folds away: everything a first-time user
// would have to fill in stays out of here.
ParamSpec deep(ParamSpec p) {
    p.advanced = true;
    return p;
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
    if (spec.dynamicOutputs) n.choices = {"fix", "close", "escalate"};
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

std::vector<std::string> nodeProducedVariables(const FlowNode& node) {
    std::vector<std::string> vars;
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
    } else if (node.type == "control.set_var") {
        std::string name = node.param("name");
        if (!name.empty()) vars.push_back(name);
    } else {
        for (const char* key : {"output_var", "reason_var"}) {
            std::string v = node.param(key);
            if (!v.empty()) vars.push_back(v);
        }
    }
    return vars;
}

} // namespace sb
