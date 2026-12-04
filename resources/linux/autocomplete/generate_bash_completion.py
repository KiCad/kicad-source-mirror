import subprocess
import json
import re
import os
import sys

# --- Tree Generation Logic ---

KICAD_CLI = "kicad-cli"
ENV = os.environ.copy()
ENV["KICAD_RUN_FROM_BUILD_DIR"] = "1"

def get_help(args):
    cmd = [KICAD_CLI] + args + ["-h"]
    try:
        result = subprocess.run(cmd, capture_output=True, text=True, env=ENV)
        return result.stdout
    except OSError as e:
        sys.exit(f"Cannot run {KICAD_CLI}: {e}")

def parse_help(help_text):
    subcommands = {}
    # [flags, description] per declaration, so only flags declared together are aliases
    options = []

    lines = help_text.split('\n')
    section = None

    for line in lines:
        line = line.strip()
        if not line:
            continue

        if line.startswith("Subcommands:"):
            section = "subcommands"
            continue
        elif line.startswith("Optional arguments:") or line.startswith("Arguments:"):
            section = "options"
            continue

        if section == "subcommands":
            match = re.match(r'^([a-z0-9_-]+)\s+(.*)$', line)
            if match:
                subcommands[match.group(1)] = match.group(2).strip()

        if section == "options":
            # Wrapped description lines mention other flags but declare none
            if not line.startswith("-"):
                if options:
                    options[-1][1] = (options[-1][1] + " " + line).strip()

                continue

            parts = re.split(r'\s{2,}', line, maxsplit=1)
            flags_part = parts[0]
            description = parts[1] if len(parts) > 1 else ""

            flags = re.findall(r'(-[a-zA-Z0-9]|--[a-zA-Z0-9_-]+)', flags_part)
            options.append([flags, description])

    # argparse gives a flag declared twice (pcb render -h) to its last declaration
    owner = {flag: i for i, (flags, desc) in enumerate(options) for flag in flags}
    options = [[[flag for flag in flags if owner[flag] == i], desc] for i, (flags, desc) in enumerate(options)]

    return subcommands, [entry for entry in options if entry[0]]

def explore(path):
    sys.stderr.write(f"Exploring {' '.join(path)}\n")
    help_text = get_help(path)
    subs_map, opts_map = parse_help(help_text)

    tree = {
        "options": opts_map,
        "subcommands": {},
        "subcommand_descriptions": subs_map
    }

    for sub in subs_map.keys():
        tree["subcommands"][sub] = explore(path + [sub])

    return tree

# --- Bash Completion Generation Logic ---

def generate_bash_completion(tree):
    script = []
    script.append("# kicad-cli bash completion")
    script.append("")
    script.append("_kicad_cli_subcommands()")
    script.append("{")
    script.append("    case \"$1\" in")

    def visit_subs(node, path):
        subs = " ".join(sorted(node.get("subcommands", {}).keys()))

        if subs:
            script.append(f"        \"{' '.join(path)}\") echo \"{subs}\" ;;")

        for sub_name, sub_node in node.get("subcommands", {}).items():
            visit_subs(sub_node, path + [sub_name])

    visit_subs(tree, [])

    script.append("    esac")
    script.append("}")
    script.append("")
    script.append("_kicad_cli()")
    script.append("{")
    script.append("    local cur prev words cword")
    script.append("    if type _init_completion >/dev/null 2>&1; then")
    script.append("    _init_completion || return")
    script.append("    else")
    script.append("        COMPREPLY=()")
    script.append("        cur=\"${COMP_WORDS[COMP_CWORD]}\"")
    script.append("        prev=\"${COMP_WORDS[COMP_CWORD-1]}\"")
    script.append("        words=(\"${COMP_WORDS[@]}\")")
    script.append("        cword=$COMP_CWORD")
    script.append("    fi")
    script.append("")
    script.append("    local cmd_str=\"\"")
    script.append("")
    script.append("    # Stop at the first positional so a file name does not extend the command")
    script.append("    for ((i=1; i < cword; i++)); do")
    script.append("        if [[ \"${words[i]}\" == -* ]]; then")
    script.append("            continue")
    script.append("        fi")
    script.append("")
    script.append("        case \" $(_kicad_cli_subcommands \"$cmd_str\") \" in")
    script.append("            *\" ${words[i]} \"*) cmd_str=\"${cmd_str:+$cmd_str }${words[i]}\" ;;")
    script.append("            *) break ;;")
    script.append("        esac")
    script.append("    done")
    script.append("")
    script.append("    case \"$cmd_str\" in")

    # Helper to flatten options
    def get_opts(node):
        return " ".join(sorted(flag for flags, desc in node.get("options", []) for flag in flags))

    # Helper to get subcommands
    def get_subs(node):
        return " ".join(sorted(node.get("subcommands", {}).keys()))

    # Recursive function to generate cases
    def visit(node, path):
        path_str = " ".join(path)
        opts = get_opts(node)
        subs = get_subs(node)

        # Case for this path
        script.append(f"        \"{path_str}\")")
        if subs:
            script.append(f"            COMPREPLY=( $(compgen -W \"{subs} {opts}\" -- \"$cur\") )")
        else:
            script.append(f"            COMPREPLY=( $(compgen -W \"{opts}\" -- \"$cur\") )")
        script.append("            return 0")
        script.append("            ;;")

        for sub_name, sub_node in node.get("subcommands", {}).items():
            visit(sub_node, path + [sub_name])

    visit(tree, [])

    script.append("    esac")
    script.append("}")
    script.append("complete -F _kicad_cli kicad-cli")

    return "\n".join(script)

if __name__ == "__main__":
    tree = explore([])

    # An empty tree would silently replace the committed completions
    if not tree["subcommands"]:
        sys.exit(f"{KICAD_CLI} -h listed no commands")

    print(generate_bash_completion(tree))
