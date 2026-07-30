#pragma once
#include <map>
#include <string>
#include <vector>

#include "model/model.h"

namespace sb {

struct SqlResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> columns;
    std::vector<std::vector<std::string>> rows;
    std::string raw;              // whatever the client printed, for the log
    double seconds = 0.0;

    // Row as a column -> value map; missing columns are skipped.
    std::map<std::string, std::string> rowMap(size_t index) const;
    std::string rowJson(size_t index) const;
};

// Queries go through the database's own command line client (sqlite3, psql,
// mysql, sqlcmd). No client libraries have to be built or shipped, and the
// user can point at whichever binary they already trust.
class SqlService {
public:
    static SqlResult query(const Connection& conn, const std::string& sql, int timeoutMs = 0);
    static bool test(const Connection& conn, std::string& message);

    // Client executable that would be used, for error messages and the UI hint.
    static std::string clientExecutable(const Connection& conn);
};

} // namespace sb
