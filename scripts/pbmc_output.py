"""Read PBCSim's human summary and historical detailed logs without losing integers."""

import re

COUNT = re.compile(r"^(?:Number of solutions:[ \t]*|c s exact arb int )([0-9]+)(?: \(solved by PBSim\))?[ \t\r]*$", re.M)


def parse_count(output):
    statuses = re.findall(r"^(?:Status:\s*|s )(\S+)\s*$", output, re.M)
    if statuses and statuses[-1] not in ("SATISFIABLE", "UNSATISFIABLE"):
        return None
    mode = re.search(r"^(?:(?:\[INFO\] )?Counting mode:\s*|c s type )(\S+)\s*$", output, re.M)
    if mode and mode[1] != "mc":
        return None
    match = COUNT.search(output)
    return match[1] if match else None


def parse_stats(output):
    stats = dict(re.findall(r"^c o (.*?)\s+=\s+(.*?)\s*$", output, re.M))
    if "Select_variable count" in stats:
        stats["decisions"] = stats.pop("Select_variable count")
    aliases = {"Decisions": "decisions", "Select_variable count": "decisions", "Conflicts": "conflicts",
               "Cache lookups": "Cache lookup", "Cache hits": "Cache hit",
               "Simplification time (s)": "simplification time",
               "Run time (s)": "Real time", "CPU time (s)": "CPU time"}
    for key, value in re.findall(r"^(?:\[INFO\] )?([A-Za-z][A-Za-z0-9 ()/_-]*):\s*(.*?)\s*$", output, re.M):
        stats[aliases.get(key, key)] = value
    return stats
