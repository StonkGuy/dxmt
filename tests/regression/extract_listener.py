"""Copies the Wine variant of winemetal's shared event listener out of winemetal_unix.c, so its test runs the real code."""
import sys

source, output = sys.argv[1:]
lines = open(source, encoding="utf-8").read().split("\n")
declared = next(i for i, line in enumerate(lines) if line.startswith("} *shared_event_listener_t;"))
start = max(i for i in range(declared) if lines[i].startswith("typedef struct"))
destroy = next(i for i, line in enumerate(lines) if line.startswith("_SharedEventListener_destroy("))
end = next(i for i in range(destroy, len(lines)) if lines[i] == "}")
with open(output, "w", encoding="utf-8") as f:
    f.write("\n".join(lines[start:end + 1]) + "\n")
