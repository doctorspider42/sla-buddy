#pragma once
#include <string>
#include <vector>

#include "model/model.h"

namespace sb {

enum class NodeCategory { Trigger, Filter, Ai, Action, Control };

enum class ParamType {
    Text,          // single line
    Template,      // single line, supports {{variables}}
    Multiline,     // multi line, supports {{variables}}
    Password,
    Int,
    Bool,
    Enum,
    ConnectionRef,
    List,          // comma / newline separated list of patterns
    ChoiceList,    // edits FlowNode::choices, drives the dynamic outputs
    SlackChannel,  // free text or {{variable}}, with a picker of real channels
};

struct ParamSpec {
    std::string key;
    std::string label;
    ParamType type = ParamType::Text;
    std::string def;
    std::string help;
    std::vector<std::string> options;                 // Enum
    ServiceKind refKind = ServiceKind::Email;         // ConnectionRef
    bool refAnyAi = false;                            // ConnectionRef: any AI service
    bool advanced = false;                            // not needed to get a connection working
};

struct NodeSpec {
    std::string type;
    std::string label;
    std::string description;
    NodeCategory category = NodeCategory::Action;
    int inputs = 1;
    std::vector<std::string> outputs = {"next"};
    bool dynamicOutputs = false;                  // outputs come from FlowNode::choices
    std::vector<std::string> tailOutputs;         // fixed pins after the dynamic ones ("else")
    std::vector<std::string> defaultChoices;      // what a new node starts with
    bool canFail = false;           // appends an "on error" output
    bool canRetry = false;          // failures may be retried before giving up
    bool dangerous = false;         // writes to the outside world / runs commands
    std::vector<ParamSpec> params;
};

// Editable fields of a service connection - same widget machinery as node params.
const std::vector<ParamSpec>& connectionParams(ServiceKind kind);

// One-click server settings for the common mail providers. A preset only knows
// what is identical for every account there - never the address or the password.
struct EmailPreset {
    std::string name;
    std::string imapHost;
    int imapPort = 993;
    std::string smtpHost;
    int smtpPort = 587;
    std::string smtpSecurity = "starttls";
    std::string appPasswordNote;    // empty when the account password works
    std::string appPasswordUrl;
};

const std::vector<EmailPreset>& emailPresets();
// The preset whose IMAP server this connection already uses, or nullptr.
const EmailPreset* matchingEmailPreset(const Connection& connection);

const std::vector<NodeSpec>& nodeSpecs();
const NodeSpec* findNodeSpec(const std::string& type);

// Fully resolved output labels for a node instance (dynamic choices + error pin).
std::vector<std::string> nodeOutputs(const FlowNode& node);
int nodeInputCount(const FlowNode& node);

// A new node of the given type with defaults filled in.
FlowNode makeNode(const NodeSpec& spec, int id, float x, float y);

const char* categoryLabel(NodeCategory category);
const char* categoryShort(NodeCategory category);

// Variables a node contributes to the run context, for the help panel.
std::vector<std::string> nodeProducedVariables(const FlowNode& node);

} // namespace sb
