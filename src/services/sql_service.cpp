#include "services/sql_service.h"

#include <json.hpp>

#include "core/log.h"
#include "core/paths.h"
#include "core/process.h"
#include "core/strutil.h"

using nlohmann::json;

namespace sb {
namespace {

std::string driverOf(const Connection& conn) { return toLower(conn.param("driver", "sqlite")); }

std::string defaultClient(const std::string& driver) {
    if (driver == "postgres") return "psql";
    if (driver == "mysql") return "mysql";
    if (driver == "mssql") return "sqlcmd";
    return "sqlite3";
}

// Every client is asked to print tab separated values with a header row.
constexpr const char* kSep = "\t";

std::vector<std::string> splitOnTabs(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : line) {
        if (c == '\t') {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    out.push_back(trim(cur));
    return out;
}

bool isSqlcmdRuler(const std::string& line) {
    if (line.empty()) return false;
    for (char c : line)
        if (c != '-' && c != '\t' && c != ' ') return false;
    return true;
}

void parseTabular(const std::string& text, SqlResult& out, const std::string& driver) {
    std::vector<std::string> lines = splitLines(text);
    bool headerTaken = false;
    for (const auto& rawLine : lines) {
        std::string line = rawLine;
        if (trim(line).empty()) continue;
        if (driver == "mssql") {
            if (isSqlcmdRuler(line)) continue;
            std::string t = trim(line);
            if (t.find("rows affected") != std::string::npos) continue;
            if (equalsCI(t, "Changed database context to")) continue;
        }
        if (driver == "postgres" && trim(line).find(" row") != std::string::npos &&
            trim(line).front() == '(') {
            continue;   // "(3 rows)" footer
        }
        std::vector<std::string> cells = splitOnTabs(line);
        if (!headerTaken) {
            out.columns = cells;
            headerTaken = true;
        } else {
            out.rows.push_back(cells);
        }
    }
}

} // namespace

std::map<std::string, std::string> SqlResult::rowMap(size_t index) const {
    std::map<std::string, std::string> out;
    if (index >= rows.size()) return out;
    const auto& row = rows[index];
    for (size_t i = 0; i < row.size(); ++i) {
        std::string name = i < columns.size() ? columns[i] : ("col" + std::to_string(i + 1));
        if (name.empty()) name = "col" + std::to_string(i + 1);
        out[name] = row[i];
    }
    return out;
}

std::string SqlResult::rowJson(size_t index) const {
    json j = json::object();
    for (const auto& [k, v] : rowMap(index)) j[k] = v;
    return j.dump();
}

std::string SqlService::clientExecutable(const Connection& conn) {
    std::string custom = trim(conn.param("client_path"));
    if (!custom.empty()) return custom;
    return defaultClient(driverOf(conn));
}

SqlResult SqlService::query(const Connection& conn, const std::string& sql, int timeoutMs) {
    SqlResult result;
    std::string driver = driverOf(conn);
    std::string exe = clientExecutable(conn);
    std::string statement = trim(sql);
    if (statement.empty()) {
        result.error = "the query is empty";
        return result;
    }
    if (timeoutMs <= 0) timeoutMs = conn.paramInt("timeout_seconds", 60) * 1000;

    std::string database = trim(conn.param("database"));
    std::string host = trim(conn.param("host", "localhost"));
    int port = conn.paramInt("port", 0);
    std::string user = resolveSecret(conn.param("user"));
    std::string password = resolveSecret(conn.param("password"));
    std::vector<std::string> extra = parseList(conn.param("extra_args"));

    std::vector<std::string> args;
    std::string stdinText;

    if (driver == "sqlite") {
        if (database.empty()) {
            result.error = "no database file configured";
            return result;
        }
        args = {"-header", "-separator", kSep, database};
        stdinText = statement + "\n";
    } else if (driver == "postgres") {
        // A connection URI keeps the password out of a separate env var, which
        // our process launcher does not manage.
        std::string uri = "postgresql://";
        if (!user.empty()) {
            uri += user;
            if (!password.empty()) uri += ":" + password;
            uri += "@";
        }
        uri += host.empty() ? "localhost" : host;
        if (port > 0) uri += ":" + std::to_string(port);
        if (!database.empty()) uri += "/" + database;
        args = {uri, "-A", "-F", kSep, "--pset", "footer=off", "-v", "ON_ERROR_STOP=1", "-c", statement};
    } else if (driver == "mysql") {
        args = {"-h", host.empty() ? "localhost" : host, "--batch", "--raw"};
        if (port > 0) { args.push_back("-P"); args.push_back(std::to_string(port)); }
        if (!user.empty()) { args.push_back("-u"); args.push_back(user); }
        if (!password.empty()) args.push_back("-p" + password);
        if (!database.empty()) { args.push_back("-D"); args.push_back(database); }
        args.push_back("-e");
        args.push_back(statement);
    } else if (driver == "mssql") {
        std::string server = host.empty() ? "localhost" : host;
        if (port > 0) server += "," + std::to_string(port);
        args = {"-S", server, "-s", kSep, "-W", "-h", "-1", "-Q", statement};
        // sqlcmd prints no header with -h -1, so ask for column names explicitly.
        args = {"-S", server, "-s", kSep, "-W", "-Q", statement};
        if (!user.empty()) { args.push_back("-U"); args.push_back(user); }
        if (!password.empty()) { args.push_back("-P"); args.push_back(password); }
        if (!database.empty()) { args.push_back("-d"); args.push_back(database); }
    } else {
        result.error = "unsupported driver '" + driver + "'";
        return result;
    }

    for (const auto& e : extra) args.push_back(e);

    ProcessResult proc = runProcess(exe, args, stdinText, timeoutMs);
    result.seconds = proc.seconds;
    result.raw = proc.out.empty() ? proc.err : proc.out;

    if (!proc.started) {
        result.error = "could not run '" + exe + "' - install the client or set its path in the connection";
        return result;
    }
    if (proc.timedOut) {
        result.error = "the query timed out after " + humanDuration(proc.seconds);
        return result;
    }
    if (proc.exitCode != 0) {
        result.error = "the database client reported an error: " +
                       truncate(trim(proc.err.empty() ? proc.out : proc.err), 500);
        return result;
    }
    // Some clients write notices to stderr while succeeding; keep them visible.
    if (!trim(proc.err).empty())
        SB_LOG_DEBUG("sql", "client notice: " + truncate(trim(proc.err), 200));

    parseTabular(proc.out, result, driver);
    result.ok = true;
    return result;
}

bool SqlService::test(const Connection& conn, std::string& message) {
    std::string driver = driverOf(conn);
    std::string probe = "SELECT 1";
    if (driver == "mssql") probe = "SELECT 1 AS one";
    SqlResult r = query(conn, probe, 20000);
    if (!r.ok) {
        message = r.error;
        return false;
    }
    message = "query ok via " + clientExecutable(conn) + " (" + humanDuration(r.seconds) + ")";
    return true;
}

} // namespace sb
